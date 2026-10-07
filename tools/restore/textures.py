#!/usr/bin/env python3
"""
Texture restoration pipeline: ptlefix texture dumps -> AI upscaler -> replacement PNGs.

    1. In ptlefix.ini set [Textures] Dump=1 and play; textures land in Game/textures/dump/.
    2. python textures.py prepare  Game/textures/dump  work
    3. python textures.py upscale  work --scale 4 --cmd "realesrgan-ncnn-vulkan -i {in} -o {out} -s 4 -n realesrgan-x4plus"
       (any command that upscales every PNG in folder {in} into folder {out} with the same names;
        --builtin does a plain Lanczos resize instead, to test the pipeline without a model)
    4. python textures.py install  work  Game/textures/replace  [--final-scale 2] [--max-size 2048]
    5. [Textures] Replace=1 (default). PNGs are compressed to DXT when the game loads them.

Why the extra steps around the upscaler:
  * Tiling textures (ground, walls, bark) repeat across a surface. An upscaler sees the image edge
    as a border and treats both sides differently, which shows up as seams. prepare pads every
    image with wrapped copies of its own opposite edges, and install crops the padding off again.
  * Models are trained on RGB photos. Alpha (cut-outs for leaves, hair, fences) is upscaled as a
    separate grey image and merged back; if the original alpha was only 0/255 (alpha test), the
    result is thresholded so cut-out edges stay crisp.
  * Upscaling 4x and then resizing down to 2x (--final-scale 2) usually looks cleaner than a 2x
    model and keeps memory reasonable; the game is a 32-bit program.

Needs: pip install pillow numpy
"""
import argparse
import json
import re
import shlex
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

NAME = re.compile(r"^([0-9A-Fa-f]{8})_(\d+)x(\d+)_([A-Za-z0-9]+)\.dds$")


# ------------------------------------------------------------------ DDS decoding
def decode_dds(path):
    """RGBA uint8 array of the top level. DXT via Pillow, uncompressed formats via the bit masks."""
    raw = path.read_bytes()
    if raw[:4] != b"DDS ":
        raise ValueError("not a DDS file")
    h = struct.unpack_from("<7I", raw, 4)
    height, width = h[2], h[3]
    pf_flags, fourcc, bits, rmask, gmask, bmask, amask = struct.unpack_from("<I4s5I", raw, 4 + 76)
    if pf_flags & 0x4:  # FOURCC: DXT1/3/5 -> Pillow
        with Image.open(path) as im:
            return np.asarray(im.convert("RGBA")).copy()
    bpp = bits // 8
    data = np.frombuffer(raw, dtype=np.uint8, offset=128, count=width * height * bpp)
    if bpp == 4:
        px = data.view("<u4")
    elif bpp == 2:
        px = data.view("<u2").astype(np.uint32)
    else:
        px = data.astype(np.uint32)
    px = px.reshape(height, width)

    def channel(mask, default):
        if not mask:
            return np.full(px.shape, default, np.uint8)
        shift = (mask & -mask).bit_length() - 1
        maxv = mask >> shift
        return (((px & mask) >> shift).astype(np.float64) * (255.0 / maxv)).round().astype(np.uint8)

    if pf_flags & 0x20000:  # luminance (L8, A8L8)
        lum = channel(rmask, 255)
        r = g = b = lum
    elif pf_flags & 0x40:  # RGB
        r, g, b = channel(rmask, 0), channel(gmask, 0), channel(bmask, 0)
    else:  # alpha only (A8)
        r = g = b = np.full(px.shape, 255, np.uint8)
    a = channel(amask, 255) if (pf_flags & 0x1 or pf_flags & 0x2) else np.full(px.shape, 255, np.uint8)
    return np.dstack([r, g, b, a])


# ------------------------------------------------------------------ steps
def prepare(args):
    src, work = Path(args.dump), Path(args.work)
    (work / "rgb").mkdir(parents=True, exist_ok=True)
    (work / "alpha").mkdir(parents=True, exist_ok=True)
    manifest = {}
    skipped = 0
    for f in sorted(src.glob("*.dds")):
        m = NAME.match(f.name)
        if not m:
            continue
        w, h = int(m.group(2)), int(m.group(3))
        if min(w, h) < args.min_size:
            skipped += 1
            continue
        try:
            rgba = decode_dds(f)
        except Exception as e:  # noqa: BLE001 - report and keep going
            print(f"skip {f.name}: {e}")
            continue
        alpha = rgba[..., 3]
        has_alpha = bool((alpha < 255).any())
        binary = has_alpha and bool(np.isin(alpha, (0, 255)).all())
        pad = 0 if args.pad == 0 else max(4, min(w, h) // 8)
        mode = "wrap" if args.pad_mode == "wrap" else "reflect"
        if pad:
            rgba = np.pad(rgba, ((pad, pad), (pad, pad), (0, 0)), mode=mode)
        stem = f.stem
        Image.fromarray(rgba[..., :3], "RGB").save(work / "rgb" / f"{stem}.png")
        if has_alpha:
            Image.fromarray(rgba[..., 3], "L").convert("RGB").save(work / "alpha" / f"{stem}.png")
        manifest[stem] = {"hash": m.group(1).upper(), "w": w, "h": h, "format": m.group(4), "pad": pad,
                          "alpha": has_alpha, "binary_alpha": binary}
    (work / "manifest.json").write_text(json.dumps(manifest, indent=1))
    print(f"prepared {len(manifest)} textures in {work} ({skipped} smaller than {args.min_size}px skipped)")


def upscale(args):
    work = Path(args.work)
    for kind in ("rgb", "alpha"):
        src, dst = work / kind, work / f"up_{kind}"
        if not src.exists() or not any(src.iterdir()):
            continue
        dst.mkdir(exist_ok=True)
        if args.builtin:
            for f in sorted(src.glob("*.png")):
                with Image.open(f) as im:
                    im.resize((im.width * args.scale, im.height * args.scale), Image.LANCZOS).save(dst / f.name)
        else:
            cmd = args.cmd.replace("{in}", shlex.quote(str(src))).replace("{out}", shlex.quote(str(dst)))
            print(f"running: {cmd}")
            subprocess.check_call(cmd, shell=True)
    meta = json.loads((work / "manifest.json").read_text())
    for v in meta.values():
        v["scale"] = args.scale
    (work / "manifest.json").write_text(json.dumps(meta, indent=1))
    print(f"upscaled x{args.scale} into {work}/up_rgb, up_alpha")


def install(args):
    work, out = Path(args.work), Path(args.replace)
    out.mkdir(parents=True, exist_ok=True)
    meta = json.loads((work / "manifest.json").read_text())
    n = 0
    for stem, m in meta.items():
        up = work / "up_rgb" / f"{stem}.png"
        if not up.exists():
            continue
        s = m.get("scale", 1)
        with Image.open(up) as im:
            rgb = np.asarray(im.convert("RGB"))
        alpha = None
        if m["alpha"]:
            ua = work / "up_alpha" / f"{stem}.png"
            if ua.exists():
                with Image.open(ua) as im:
                    alpha = np.asarray(im.convert("L"))
        # crop the wrapped padding (scaled), whatever exact size the upscaler produced
        def crop(a):
            p = m["pad"] * a.shape[1] // (m["w"] + 2 * m["pad"])
            q = m["pad"] * a.shape[0] // (m["h"] + 2 * m["pad"])
            return a[q:a.shape[0] - q, p:a.shape[1] - p]

        rgb = crop(rgb)
        target_scale = args.final_scale or s
        tw, th = m["w"] * target_scale, m["h"] * target_scale
        while max(tw, th) > args.max_size and min(tw, th) > 4:
            tw, th = tw // 2, th // 2
        img = Image.fromarray(np.ascontiguousarray(rgb), "RGB").resize((tw, th), Image.LANCZOS)
        if alpha is not None:
            a = Image.fromarray(np.ascontiguousarray(crop(alpha)), "L").resize((tw, th), Image.LANCZOS)
            if m["binary_alpha"]:
                a = a.point(lambda v: 255 if v >= 128 else 0)
            img.putalpha(a)
        img.save(out / f"{m['hash']}_{tw}x{th}.png", optimize=False)
        n += 1
    print(f"installed {n} replacement(s) into {out}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd_name", required=True)
    a = sub.add_parser("prepare")
    a.add_argument("dump")
    a.add_argument("work")
    a.add_argument("--min-size", type=int, default=16, help="skip textures smaller than this (default 16)")
    a.add_argument("--pad", type=int, default=1, help="0 = no edge padding")
    a.add_argument("--pad-mode", choices=("wrap", "reflect"), default="wrap")
    a.set_defaults(fn=prepare)
    a = sub.add_parser("upscale")
    a.add_argument("work")
    a.add_argument("--scale", type=int, default=4)
    g = a.add_mutually_exclusive_group(required=True)
    g.add_argument("--cmd", help="upscaler command; {in} and {out} are folders")
    g.add_argument("--builtin", action="store_true", help="Lanczos resize (no AI), for testing")
    a.set_defaults(fn=upscale)
    a = sub.add_parser("install")
    a.add_argument("work")
    a.add_argument("replace")
    a.add_argument("--final-scale", type=int, default=0, help="resize to this multiple of the original (default: keep)")
    a.add_argument("--max-size", type=int, default=2048)
    a.set_defaults(fn=install)
    args = p.parse_args()
    if getattr(args, "cmd", None) is None and args.cmd_name == "upscale" and not args.builtin:
        sys.exit("--cmd or --builtin is required")
    args.fn(args)


if __name__ == "__main__":
    main()
