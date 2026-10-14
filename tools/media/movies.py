#!/usr/bin/env python3
"""Export and replace the game's movies and music (needs ffmpeg on PATH; it decodes Bink).

The game's movies are Bink 1 files in Game\\data\\Smo (*.smo, 640x480, 29.97 fps, 44.1 kHz stereo):
001 (Aspyr), 001b (Activision), 001c (NVIDIA), 002 (Edge of Reality), 003 / 004 (story). The music
is Bink audio in Game\\data\\Dee\\<hash>.dee (a 4x4 dummy video at 15 fps and 44 kHz stereo audio).

ptlefix plays replacements from Game\\mods\\movies\\<name>.<ext> and Game\\mods\\music\\<hash>.<ext>:
  - Bink files (.bik, .smo, .dee) at any resolution go to the game's own Bink;
  - movies .mp4 .m4v .mov .wmv .avi .webm .mkv and music .mp3 .m4a .aac .wma .wav .flac go through
    Windows' Media Foundation (H.264/AAC in .mp4 works on every Windows 7+ install; VP9/WebM and
    FLAC need Windows 10).
Delete a file to get the original back.

usage:
  movies.py list   <Game dir>
  movies.py export <Game dir> <out dir> [--frames]   every movie as .mp4 (H.264 + AAC, same size)
                                                     and every music track as .flac; --frames also
                                                     writes each movie as PNG frames + .wav (for
                                                     upscaling, then `encode`)
  movies.py encode <frames dir> <out.mp4> [--fps 29.97] [--audio file.wav] [--crf 16]
                                                     PNG frames (+ audio) -> .mp4 for mods\\movies
  movies.py install <file> <Game dir>                copy a replacement into place (by its name)
"""
import argparse, glob, os, shutil, subprocess, sys

MOVIE_EXT = ('.mp4', '.m4v', '.mov', '.wmv', '.avi', '.webm', '.mkv', '.bik', '.smo')
MUSIC_EXT = ('.mp3', '.m4a', '.aac', '.wma', '.wav', '.flac', '.dee', '.bik')


def data_dir(game):
    for d in ('data', 'Data'):
        if os.path.isdir(os.path.join(game, d)):
            return os.path.join(game, d)
    raise SystemExit('no data folder in %s' % game)


def sub(dirpath, name):
    for d in os.listdir(dirpath):
        if d.lower() == name.lower() or d.lower().startswith(name.lower() + '.'):
            p = os.path.join(dirpath, d)
            if os.path.isdir(p):
                return p
    return None


def ffprobe(path):
    r = subprocess.run(['ffprobe', '-v', 'error', '-show_entries', 'format=duration:stream=codec_type,width,height,r_frame_rate',
                        '-of', 'default=nw=1', path], capture_output=True, text=True)
    return r.stdout.replace('\n', ' ').strip()


def ff(*args):
    cmd = ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y'] + list(args)
    r = subprocess.run(cmd)
    if r.returncode:
        raise SystemExit('ffmpeg failed: %s' % ' '.join(cmd))


def files(game):
    d = data_dir(game)
    smo = sub(d, 'smo')
    dee = sub(d, 'dee')  # retail: Data\Dee (the no-CD copy may name it Dee.testoff)
    movies = sorted(glob.glob(os.path.join(smo, '*.smo'))) if smo else []
    music = sorted(glob.glob(os.path.join(dee, '*.dee'))) if dee else []
    return movies, music


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('cmd', choices=['list', 'export', 'encode', 'install'])
    ap.add_argument('args', nargs='*')
    ap.add_argument('--frames', action='store_true')
    ap.add_argument('--fps', default='30000/1001')
    ap.add_argument('--audio')
    ap.add_argument('--crf', default='16')
    a = ap.parse_args()
    if a.cmd == 'list':
        movies, music = files(a.args[0])
        for p in movies + music:
            print('%-14s %s' % (os.path.basename(p), ffprobe(p)))
    elif a.cmd == 'export':
        game, out = a.args[0], a.args[1]
        movies, music = files(game)
        os.makedirs(os.path.join(out, 'movies'), exist_ok=True)
        os.makedirs(os.path.join(out, 'music'), exist_ok=True)
        for p in movies:
            name = os.path.splitext(os.path.basename(p))[0]
            dst = os.path.join(out, 'movies', name + '.mp4')
            ff('-i', p, '-c:v', 'libx264', '-crf', '14', '-preset', 'slow', '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '256k', dst)
            print(dst)
            if a.frames:
                fd = os.path.join(out, 'movies', name + '_frames')
                os.makedirs(fd, exist_ok=True)
                ff('-i', p, os.path.join(fd, '%05d.png'))
                ff('-i', p, '-vn', '-c:a', 'pcm_s16le', os.path.join(out, 'movies', name + '.wav'))
                print(fd)
        for p in music:
            name = os.path.splitext(os.path.basename(p))[0]
            dst = os.path.join(out, 'music', name + '.flac')
            ff('-i', p, '-vn', '-c:a', 'flac', dst)
            print(dst)
    elif a.cmd == 'encode':
        frames, dst = a.args[0], a.args[1]
        args = ['-framerate', a.fps, '-i', os.path.join(frames, '%05d.png')]
        if a.audio:
            args += ['-i', a.audio]
        args += ['-c:v', 'libx264', '-crf', a.crf, '-preset', 'slow', '-pix_fmt', 'yuv420p', '-movflags', '+faststart']
        if a.audio:
            args += ['-c:a', 'aac', '-b:a', '256k', '-shortest']
        ff(*(args + [dst]))
        print(dst, ffprobe(dst))
    elif a.cmd == 'install':
        src, game = a.args[0], a.args[1]
        ext = os.path.splitext(src)[1].lower()
        base = os.path.basename(src)
        is_music = len(os.path.splitext(base)[0]) == 8 and all(c in '0123456789abcdefABCDEF' for c in os.path.splitext(base)[0])
        folder = os.path.join(game, 'mods', 'music' if is_music else 'movies')
        if ext not in (MUSIC_EXT if is_music else MOVIE_EXT):
            raise SystemExit('%s files are not played (%s)' % (ext, ', '.join(MUSIC_EXT if is_music else MOVIE_EXT)))
        os.makedirs(folder, exist_ok=True)
        shutil.copy2(src, os.path.join(folder, base))
        print('->', os.path.join(folder, base))


if __name__ == '__main__':
    main()
