#!/usr/bin/env python3
"""Export the game's textures and shaders (materials) to PNG, for viewing and for map editors.

Texture resource (Textures section):
    "TXFL", char name[], u8 format, u8 bits per pixel, u16 width, u16 height, u8 x6, u8 flags,
    u8 x9, then the top mip level only:
        0x8E  DXT1 (4 bpp)
        0x8D  8-bit palettized: width*height indices in Morton (Z) order (the Xbox's swizzle), then
              the 256 x RGBA palette
        0x8C  32-bit, Morton order
Shader resource (Shaders section): char name[], then fields; the first texture's hash is at
name end + 43, a second (detail/blend) texture at name end + 66 when present.

usage:
  textures.py dataset <dataset.bin | Game dir> <out dir>   every texture as <name>.png
  textures.py editor  <dataset.bin | Game dir> <out dir>   one PNG per shader, named like the shader
                                                     (spaces -> _), for TrenchBroom / J.A.C.K.:
                                                     these are the texture names tools/mapc knows
A Game folder means the test map's (gym's) dataset, read from Game/data.
"""
import io, os, struct, sys
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'level'))
from PIL import Image
from dataset import Dataset


def morton(w, h):
    """source index of each pixel, row by row, for a Morton-ordered (swizzled) power-of-two image"""
    ys, xs = np.mgrid[0:h, 0:w]
    m = np.zeros((h, w), np.int64)
    bit = 0
    for i in range(16):  # interleave x and y bits while both have them, then the rest of the longer side
        if (1 << i) < w:
            m |= ((xs >> i) & 1) << bit; bit += 1
        if (1 << i) < h:
            m |= ((ys >> i) & 1) << bit; bit += 1
    return m.ravel()


def decode(d):
    """-> (name, PIL image)"""
    if d[:4] != b'TXFL':
        raise ValueError('not a texture')
    e = d.index(b'\0', 4)
    name = d[4:e].decode('latin1')
    fmt, bpp, w, h = struct.unpack_from('<BBHH', d, e + 1)
    p = e + 1 + 20
    if fmt == 0x8E:
        # wrap it in a DDS header and let PIL decode DXT1
        size = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 8
        dds = bytearray(b'DDS ' + struct.pack('<7I', 124, 0x1007, h, w, size, 0, 1) + bytes(44) +
                        struct.pack('<2I4s5I', 32, 4, b'DXT1', 0, 0, 0, 0, 0) + struct.pack('<5I', 0x1000, 0, 0, 0, 0))
        img = Image.open(io.BytesIO(bytes(dds) + d[p:p + size]))
        img.load()
        return name, img.convert('RGBA')
    if fmt == 0x8D:
        idx = np.frombuffer(d, np.uint8, w * h, p)[morton(w, h)]
        pal = np.frombuffer(d, np.uint8, 1024, p + w * h).reshape(256, 4)
        return name, Image.fromarray(pal[idx].reshape(h, w, 4), 'RGBA')
    if fmt == 0x8C:
        px = np.frombuffer(d, np.uint8, w * h * 4, p).reshape(-1, 4)[morton(w, h)]
        return name, Image.fromarray(px[:, [2, 1, 0, 3]].reshape(h, w, 4).copy(), 'RGBA')
    raise ValueError('texture format 0x%02x' % fmt)


def shader_textures(d):
    e = d.index(b'\0')
    out = []
    for off in (43, 66):
        if e + off + 4 <= len(d):
            out.append(struct.unpack_from('<I', d, e + off)[0])
    return d[:e].decode('latin1'), out


def safe(n):
    return ''.join(c if c.isalnum() or c in '_-' else '_' for c in n)


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 1
    src = sys.argv[2]
    if os.path.isdir(src):  # a Game folder: the gym's dataset from the archives
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'arc'))
        import extract, zlib
        ds = Dataset(extract.read_resource(os.path.join(src, 'data'), 'Datasets', zlib.crc32(b'GYM') & 0xFFFFFFFF))
    else:
        ds = Dataset(open(src, 'rb').read())
    out = sys.argv[3]
    os.makedirs(out, exist_ok=True)
    tex = {}
    for h, d, x in ds.section('Textures') or []:
        try:
            tex[h] = decode(d)
        except Exception as e:
            print('texture %08x: %s' % (h, e))
    if sys.argv[1] == 'dataset':
        for h, (name, img) in tex.items():
            img.save(os.path.join(out, safe(name) + '.png'))
        print(len(tex), 'textures')
    elif sys.argv[1] == 'editor':
        n = 0
        for h, d, x in ds.section('Shaders') or []:
            name, ts = shader_textures(d)
            t = next((tex[t] for t in ts if t in tex), None)
            if not t:
                continue
            t[1].save(os.path.join(out, name.replace(' ', '_') + '.png'))
            n += 1
        print(n, 'shaders')
    return 0


if __name__ == '__main__':
    sys.exit(main())
