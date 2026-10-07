#!/usr/bin/env python3
"""
Audio restoration pipeline: game audio -> WAV -> restoration model -> files the game loads.

    python audio.py extract Game/data work [--music] [--voices] [--sfx extracted/Samples]
    python audio.py restore work --cmd "audiosr -i {in} -s {out}"     # any folder-to-folder tool
    python audio.py restore work --builtin                             # 48 kHz resample, no AI
    python audio.py install work Game/mods/data

What is in the data (see docs/how-it-works.md, section 15):
  music   data/Dee/<hash>.dee   Bink audio, 44 kHz stereo, ~250 kb/s (lowpassed at ~16 kHz)
  voices  data/Geb/<name>.geb   WAV, 16-bit PCM, 16 kHz mono (nothing above 8 kHz)
  sfx     samples.arc  .smp     Xbox ADPCM (format tag 0x69), 16 kHz mono

install writes:
  voices -> <mods>/Geb/<name>.geb  (48 kHz 16-bit PCM WAV; the game reads the rate from the file)
  music  -> work/music_out/<hash>.wav, to encode to Bink yourself (RAD Video Tools, "Bink it!",
            audio only, highest quality) and copy as <mods>/Dee/<hash>.dee
  sfx    -> work/sfx_out/<name>.wav (the game's sample format is not replaceable yet)

extract needs ffmpeg on PATH for the music (it decodes Bink audio). Needs: pip install numpy
"""
import argparse
import shlex
import shutil
import struct
import subprocess
import sys
import wave
from pathlib import Path

import numpy as np

# ------------------------------------------------------------------ Xbox ADPCM (IMA variant)
STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
         118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
         1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
         6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
         32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


def decode_xbox_adpcm(data, channels):
    """36 bytes per channel per block: int16 sample, uint8 step index, pad, then 32 bytes of nibbles
    (low nibble first, interleaved per 4 bytes between channels). 64 samples per block: the header
    sample, then 63 decoded nibbles (the 64th nibble is padding)."""
    block = 36 * channels
    out = [[] for _ in range(channels)]
    for b in range(len(data) // block):
        blk = data[b * block:(b + 1) * block]
        pred, idx = [], []
        for c in range(channels):
            s, i = struct.unpack_from("<hB", blk, c * 4)
            pred.append(s)
            idx.append(min(i, 88))
            out[c].append(s)
        nib = [[] for _ in range(channels)]
        body = blk[4 * channels:]
        for k in range(0, len(body), 4 * channels):  # 4-byte words alternate between channels
            for c in range(channels):
                for byte in body[k + 4 * c:k + 4 * c + 4]:
                    nib[c].append(byte & 0xF)
                    nib[c].append(byte >> 4)
        for c in range(channels):
            p, i = pred[c], idx[c]
            for n in nib[c][:63]:
                step = STEPS[i]
                diff = step >> 3
                if n & 1:
                    diff += step >> 2
                if n & 2:
                    diff += step >> 1
                if n & 4:
                    diff += step
                p = p - diff if n & 8 else p + diff
                p = max(-32768, min(32767, p))
                i = max(0, min(88, i + INDEX[n & 7]))
                out[c].append(p)
    return np.array(out, dtype=np.int16).T


def read_smp(path):
    """.smp: u32 data size, u32 ?, WAVEFORMATEX (+ samples per block), data at the end of the file."""
    raw = path.read_bytes()
    size = struct.unpack_from("<I", raw, 0)[0]
    tag, ch, rate = struct.unpack_from("<HHI", raw, 8)
    data = raw[len(raw) - size:]
    if tag == 0x69:
        return rate, decode_xbox_adpcm(data, ch)
    if tag == 1:
        return rate, np.frombuffer(data, "<i2").reshape(-1, ch)
    raise ValueError(f"format tag {tag:#x}")


def write_wav(path, rate, pcm):
    pcm = np.asarray(pcm, dtype=np.int16)
    if pcm.ndim == 1:
        pcm = pcm[:, None]
    with wave.open(str(path), "wb") as w:
        w.setnchannels(pcm.shape[1])
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm.tobytes())


def read_wav(path):
    with wave.open(str(path), "rb") as w:
        if w.getsampwidth() != 2:
            raise ValueError("only 16-bit WAV")
        pcm = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, w.getnchannels())
        return w.getframerate(), pcm


def resample(pcm, src, dst):
    """Band-limited (windowed-sinc) resampling; no new detail, just a clean 48 kHz file."""
    if src == dst:
        return pcm
    try:
        from scipy.signal import resample_poly
        from math import gcd
        g = gcd(src, dst)
        y = resample_poly(pcm.astype(np.float64), dst // g, src // g, axis=0)
    except ImportError:
        n = int(round(len(pcm) * dst / src))
        x = np.arange(n) * (src / dst)
        y = np.stack([np.interp(x, np.arange(len(pcm)), pcm[:, c]) for c in range(pcm.shape[1])], 1)
    return np.clip(np.round(y), -32768, 32767).astype(np.int16)


# ------------------------------------------------------------------ steps
def extract(args):
    data, work = Path(args.data), Path(args.work)
    every = not (args.music or args.voices or args.sfx)
    if args.music or every:
        out = work / "music"
        out.mkdir(parents=True, exist_ok=True)
        if not shutil.which("ffmpeg"):
            print("ffmpeg not found: skipping music (Bink audio)")
        else:
            for f in sorted((data / "Dee").glob("*.dee")):
                subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", str(f), "-map", "0:a", "-c:a", "pcm_s16le",
                                str(out / f"{f.stem}.wav")], check=False)
            print(f"music: {len(list(out.glob('*.wav')))} tracks")
    if args.voices or every:
        out = work / "voices"
        out.mkdir(parents=True, exist_ok=True)
        n = 0
        for f in sorted((data / "Geb").glob("*.geb")):
            shutil.copyfile(f, out / f"{f.stem}.wav")  # already plain WAV
            n += 1
        print(f"voices: {n} files")
    if args.sfx:
        out = work / "sfx"
        out.mkdir(parents=True, exist_ok=True)
        n = 0
        for f in sorted(Path(args.sfx).glob("*.smp")):
            try:
                rate, pcm = read_smp(f)
            except Exception as e:  # noqa: BLE001
                print(f"skip {f.name}: {e}")
                continue
            write_wav(out / f"{f.stem}.wav", rate, pcm)
            n += 1
        print(f"sfx: {n} samples")


def restore(args):
    work = Path(args.work)
    for kind in ("voices", "music", "sfx"):
        src, dst = work / kind, work / f"{kind}_restored"
        if not src.exists():
            continue
        dst.mkdir(exist_ok=True)
        if args.builtin:
            for f in sorted(src.glob("*.wav")):
                rate, pcm = read_wav(f)
                write_wav(dst / f.name, args.rate, resample(pcm, rate, args.rate))
        else:
            cmd = args.cmd.replace("{in}", shlex.quote(str(src))).replace("{out}", shlex.quote(str(dst)))
            print(f"running: {cmd}")
            subprocess.check_call(cmd, shell=True)
        print(f"{kind}: {len(list(dst.glob('*.wav')))} restored")


def install(args):
    work, mods = Path(args.work), Path(args.mods)
    src = work / "voices_restored"
    if src.exists():
        out = mods / "Geb"
        out.mkdir(parents=True, exist_ok=True)
        n = 0
        for f in sorted(src.rglob("*.wav")):
            rate, pcm = read_wav(f)  # normalise to 16-bit PCM WAV (some tools write float)
            if pcm.shape[1] > 1:
                pcm = pcm.mean(axis=1, keepdims=True).astype(np.int16)  # the voices are mono
            write_wav(out / f"{f.stem}.geb", rate, pcm)
            n += 1
        print(f"voices: {n} files -> {out}")
    for kind in ("music", "sfx"):
        src = work / f"{kind}_restored"
        if src.exists():
            dst = work / f"{kind}_out"
            dst.mkdir(exist_ok=True)
            for f in src.rglob("*.wav"):
                shutil.copyfile(f, dst / f.name)
            note = ("encode each to Bink (RAD Video Tools) and copy as <mods>/Dee/<hash>.dee"
                    if kind == "music" else "not loadable by the game yet")
            print(f"{kind}: WAVs in {dst} ({note})")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="step", required=True)
    a = sub.add_parser("extract")
    a.add_argument("data", help="Game/data")
    a.add_argument("work")
    a.add_argument("--music", action="store_true")
    a.add_argument("--voices", action="store_true")
    a.add_argument("--sfx", metavar="DIR", help="folder of .smp files (tools/arc/extract.py output, Samples)")
    a.set_defaults(fn=extract)
    a = sub.add_parser("restore")
    a.add_argument("work")
    g = a.add_mutually_exclusive_group(required=True)
    g.add_argument("--cmd", help="restoration command; {in} and {out} are folders of WAVs")
    g.add_argument("--builtin", action="store_true", help="resample to --rate only (no AI)")
    a.add_argument("--rate", type=int, default=48000)
    a.set_defaults(fn=restore)
    a = sub.add_parser("install")
    a.add_argument("work")
    a.add_argument("mods", help="Game/mods/data")
    a.set_defaults(fn=install)
    args = p.parse_args()
    args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
