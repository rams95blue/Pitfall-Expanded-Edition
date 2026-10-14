"""Trace a level file's object graph with the game's own Read functions (emu.py): prints, per class,
the sequence of reads (size, call site) each object made, and writes objs.json. The class table
(classreg.json: CRC, name, factory, vtable, Read) comes from the running game's registry at 0x9410D8.

usage: trace_reads.py <level.bin> [start offset, hex]
"""
import sys, json, struct, collections
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu import Emu
cls={c['crc']:c for c in json.load(open(os.environ.get('PTLE_CLASSES', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'classreg.json'))))}
data=open(sys.argv[1],'rb').read()
start=int(sys.argv[2],16) if len(sys.argv)>2 else 4
e=Emu(quiet=True)
for a,pop in {0x621120:12, 0x6de510:0, 0x6ddd90:0, 0x658750:0, 0x701130:4}.items():
    e.stub(a, lambda em, pop=pop: (0, pop))
e.data=data; e.pos=start
out=e.alloc(4)
e.call(0x6EB1E0, 0, (e.stream, out))
# class list from the group headers
p=start; N=struct.unpack_from('<I',data,p)[0]; p+=4; classes=[]
while len(classes)<N:
    c,v,k=struct.unpack_from('<IHI',data,p); p+=10; classes+= [cls[c]['name']]*k
pads=[i for i,r in enumerate(e.reads) if r[2]==0x6eb037]
objs=[]; prev=None
first=next(i for i,r in enumerate(e.reads) if r[0]>=p)
s=first
for k,pi in enumerate(pads):
    rs=e.reads[s:pi]; objs.append((classes[k], e.reads[s][0] if rs else e.reads[pi][0], e.reads[pi][0], rs)); s=pi+1
print('objects',len(objs),'N',N,'graph end',hex(e.pos))
json.dump([(c,o,end,[(a,n,cl) for a,n,cl in rs]) for c,o,end,rs in objs],open('objs.json','w'))
seen=collections.OrderedDict()
for c,o,end,rs in objs:
    key=(c,tuple((n,hex(cl)) for a,n,cl in rs))
    seen.setdefault(key,[]).append(o)
for (c,sig),offs in seen.items():
    print(c,len(offs),'x', end-o if False else '', 'first at',hex(offs[0]),list(sig)[:60])
