import pefile, struct, sys
pe = pefile.PE(sys.argv[1]); out = sys.argv[2]
icons = {}; group = None
for t in pe.DIRECTORY_ENTRY_RESOURCE.entries:
    for e in t.directory.entries:
        for l in e.directory.entries:
            data = pe.get_data(l.data.struct.OffsetToData, l.data.struct.Size)
            if t.struct.Id == 3: icons[e.struct.Id] = data
            if t.struct.Id == 14: group = data
_, typ, cnt = struct.unpack_from('<HHH', group, 0)
hdr = struct.pack('<HHH', 0, typ, cnt); off = 6 + 16 * cnt; body = b''
for i in range(cnt):
    w, h, cc, r, pl, bc, sz, iid = struct.unpack_from('<BBBBHHIH', group, 6 + 14 * i)
    b = icons[iid]; hdr += struct.pack('<BBBBHHII', w, h, cc, r, pl, bc, len(b), off + len(body)); body += b
open(out, 'wb').write(hdr + body)
