#!/usr/bin/env python3
"""PTLE level files (Levels section; also embedded in each level's dataset).

The file ends with the game instances, read by ERLevel::ReadGameInstances (0x625C20):
    u32 total
    groups until `total` instances were read:
        char  className[]  (NUL-terminated, e.g. "EIGamePlatform")
        u16   version      (must match the class's, or the group is skipped)
        u32   count
        u32   size         (bytes of the records that follow)
        count records: u32 nameHash, then the class's own serialised fields
        u32   0x900DBEEF   (end marker)
What comes before (world BSP, static models, cameras, lights) is kept byte for byte.

Record layouts seen so far (offsets after the hash):
    characters (EIScorps, EIShaman, EIWallTucoTuco, ...): char name[] then vec3 position
    EIGamePlatform: vec3 position
    EIAreaBox: bounding box

usage: levelfile.py dump <level.bin>
"""
import struct, sys, zlib

END = 0x900DBEEF


def crc(name):
    return zlib.crc32(name.upper().encode('latin1')) & 0xFFFFFFFF


class Group:
    def __init__(self, cls, version, count, data):
        self.cls, self.version, self.count, self.data = cls, version, count, data  # data: the records

    @property
    def records(self):
        return [self.data]


class Level:
    def __init__(self, blob):
        self.blob = blob
        self.start = self._find()
        if self.start is None and len(blob) > 68 and blob[-4:] == b'\0\0\0\0':
            self.start = len(blob) - 4  # no game instances (a new map): a zero total ends the file
        if self.start is None:
            raise ValueError('game instance section not found')
        self.head = blob[:self.start]
        self.groups = []
        p = self.start
        total = struct.unpack_from('<I', blob, p)[0]
        p += 4
        left = total
        while left > 0:
            e = blob.index(b'\0', p)
            cls = blob[p:e].decode('latin1')
            ver, cnt, size = struct.unpack_from('<HII', blob, e + 1)
            data = blob[e + 11:e + 11 + size]
            p = e + 11 + size
            assert struct.unpack_from('<I', blob, p)[0] == END, (cls, hex(p))
            p += 4
            self.groups.append(Group(cls, ver, cnt, data))
            left -= cnt
        self.tail = blob[p:]

    def _find(self):
        b = self.blob
        i = len(b)
        # scan candidates "EI...\0" whose header parses into a chain that ends at EOF
        for st in range(4, len(b) - 16):
            if b[st:st + 2] != b'EI':
                continue
            p = st - 4
            try:
                total = struct.unpack_from('<I', b, p)[0]
                if not 0 < total < 100000:
                    continue
                q, left = p + 4, total
                while left > 0:
                    e = b.index(b'\0', q, q + 64)
                    name = b[q:e]
                    if not name.startswith(b'EI') or not name.isalnum():
                        raise ValueError
                    ver, cnt, size = struct.unpack_from('<HII', b, e + 1)
                    q = e + 11 + size
                    if struct.unpack_from('<I', b, q)[0] != END:
                        raise ValueError
                    q += 4
                    left -= cnt
                    if cnt <= 0:
                        raise ValueError
                return p
            except (ValueError, struct.error):
                continue
        return None

    def build(self):
        out = [self.head, struct.pack('<I', sum(g.count for g in self.groups if g.count))]
        for g in self.groups:
            if g.count:
                out.append(g.cls.encode('latin1') + b'\0' + struct.pack('<HII', g.version, g.count, len(g.data)) + g.data +
                           struct.pack('<I', END))
        return b''.join(out) + self.tail


def main():
    lv = Level(open(sys.argv[2], 'rb').read())
    print('instances at %#x, tail %d bytes' % (lv.start, len(lv.tail)))
    for g in lv.groups:
        print('  %-24s v%-3d %4d  %6d bytes' % (g.cls, g.version, g.count, len(g.data)))


if __name__ == '__main__':
    main()
