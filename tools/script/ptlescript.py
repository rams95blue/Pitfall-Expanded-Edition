"""PTLE script tools: the native function API and a bytecode disassembler.

The game's level/cinematic logic is compiled script (Scripts/*.bin in scripts.arc, ERScript). The VM
(e_scriptcontext.cpp; Xbox debug handlers 0x45E230..0x45EE50, table at .data 0x71500C) runs 32-bit
commands: low 4 bits = opcode, upper 28 bits = operand.

    1  PUSH n        push a copy of stack[top - n]          (read a local/argument)
    2  DECL c        push a new value of type c ('i' int, 'f' float, 'v' vector, 'r' instance,
                     'o' object, 's' string, ...)
    3  LIT  t,v      literal of type t (operand >> 16); the next word (opcode 4) holds the high half
                     of the 32-bit value: value = (next >> 4) << 16 | (operand & 0xFFFF)
    5  POP n         drop n values
    6  TEST n        condition flag = truth of stack[top - n]
    7  JMP c,t       c (operand >> 20): 0 = jump if false, 1 = jump if true, 2 = always; t = command index
    8  CALL id       native function: table = id >> 20, index = id & 0xFFFFF (see `funcs`)
    9  LINE n        debug: current source line / label (string table index)
   10  TRACE         debug print of a value (next word, opcode 11)
    0  END           end of the script / return (handled by the run loop)
   12  BREAK n       debugger breakpoint
Native functions live in 11 tables registered with the script engine (PC: engine object 0x91F918,
tables +0x404, counts +0x484); each record is {name, parameter type string, return type char, fn}.

Usage:
    ptlescript.py funcs [exe]                 list every native function (table:index name(sig) -> ret @addr)
    ptlescript.py disasm file.bin [name]      disassemble one compiled script (name = resource name)
    ptlescript.py asm in.txt orig.bin out.bin [name]
                                              assemble edited text back into a copy of orig.bin
"""
import struct, sys, os

TABLES = [(0x8FBB10, 182), (0x8FC9A8, 15), (0x8FCAA8, 40), (0x8FC728, 39), (0x8FCD38, 43), (0x8FCFF8, 15),
          (0x8EEDE0, 400), (0x8F06F0, 103), (0x8F0FD0, 97), (0x8F0D70, 37), (0x8F15F0, 72)]
TYPE_NAMES = {' ': 'void', 'i': 'int', 'f': 'float', 'v': 'vector', 'r': 'ref', 'o': 'object', 'p': 'pointer',
              's': 'string', 'm': 'matrix', 'a': 'animation', 'w': 'shader', 'e': 'sound', 'h': 'script',
              't': 'particletype', 'b': 'bool', 'c': 'char', 'x': 'model'}


class Exe:
    def __init__(self, path):
        self.d = open(path, 'rb').read()
        d = self.d
        pe = struct.unpack_from('<I', d, 0x3c)[0]
        n = struct.unpack_from('<H', d, pe + 6)[0]
        opt = struct.unpack_from('<H', d, pe + 20)[0]
        self.secs = []
        for i in range(n):
            o = pe + 24 + opt + i * 40
            vs, va, rs, ra = struct.unpack_from('<IIII', d, o + 8)
            self.secs.append((0x400000 + va, vs, ra, rs))

    def off(self, a):
        for va, vs, ra, rs in self.secs:
            if va <= a < va + rs:
                return ra + a - va
        return None

    def u32(self, a):
        return struct.unpack_from('<I', self.d, self.off(a))[0]

    def cstr(self, a):
        o = self.off(a)
        if o is None:
            return '?'
        return self.d[o:self.d.find(b'\0', o)].decode('latin1')


def load_funcs(exe_path):
    exe = Exe(exe_path)
    funcs = {}
    for t, (base, count) in enumerate(TABLES):
        for i in range(count):
            a = base + i * 16
            name, sig, ret, fn = exe.u32(a), exe.u32(a + 4), exe.u32(a + 8), exe.u32(a + 12)
            funcs[(t << 20) | i] = (exe.cstr(name), exe.cstr(sig) if sig else '', chr(ret) if 32 <= ret < 127 else '?', fn)
    return funcs


def fmt_func(fid, f):
    name, sig, ret, fn = f
    params = ', '.join(TYPE_NAMES.get(c, c) for c in sig if c != '0')
    return f'{TYPE_NAMES.get(ret, ret)} {name}({params})'


def disasm(path, name, funcs):
    d = open(path, 'rb').read()
    if name is None:  # resource names are lower-case; take the first printable identifier
        import re
        m = re.search(rb'([a-z0-9_]{2,})\0', d[0x30:])
        name = m.group(1).decode()
    i = d.find(name.encode() + b'\0')
    if i < 0:
        i = d.lower().find(name.lower().encode() + b'\0')
    if i < 0:
        raise SystemExit(f'{path}: name {name!r} not found')
    p = i + len(name) + 1
    n = struct.unpack_from('<I', d, p)[0]
    p += 4
    cmds = struct.unpack_from(f'<{n}I', d, p)
    out = [f'; {os.path.basename(path)}  script "{name}"  {n} commands']
    targets = {c >> 4 & 0xFFFFF for c in cmds if c & 0xF == 7}
    k = 0
    while k < n:
        c = cmds[k]
        at = k
        op, arg = c & 0xF, c >> 4
        lab = f'L{at:04d}:' if at in targets else ''
        if op == 1:
            s = f'PUSH   {arg}'
        elif op == 2:
            ch = chr(arg) if 32 <= arg < 127 else '?'
            s = f"DECL   {TYPE_NAMES.get(ch, ch)}"
        elif op == 3:
            t = chr(arg >> 16) if 32 <= arg >> 16 < 127 else '?'
            hi = (cmds[k + 1] >> 4) if k + 1 < n else 0
            v = (hi << 16) | (arg & 0xFFFF)
            if t == 'f':
                val = '%.9g' % struct.unpack('<f', struct.pack('<I', v & 0xFFFFFFFF))[0]
            elif t == 'i':
                iv = struct.unpack('<i', struct.pack('<I', v & 0xFFFFFFFF))[0]
                val = str(iv) if -100000 < iv < 100000 else f'{v:#010x}'
            else:
                val = f'{v:#010x}'
            s = f'LIT    {TYPE_NAMES.get(t, t)} {val}'
            k += 1
        elif op == 5:
            s = f'POP    {arg}'
        elif op == 6:
            s = f'TEST   {arg}'
        elif op == 7:
            cond = {0: 'JZ ', 1: 'JNZ', 2: 'JMP'}.get(arg >> 20, f'J?{arg >> 20}')
            s = f'{cond}    L{arg & 0xFFFFF:04d}'
        elif op == 8:
            f = funcs.get(arg)
            s = f'CALL   {arg >> 20}:{arg & 0xFFFFF}  ' + (fmt_func(arg, f) if f else '?')
        elif op == 9:
            s = f'LINE   {arg}'
        elif op == 10:
            nxt = cmds[k + 1] if k + 1 < n else 0
            s = f'TRACE  {arg}, {nxt >> 4}'
            k += 1
        elif op == 12:
            s = f'BREAK  {arg}'
        elif op == 0:
            s = 'END' if arg == 0 else f'END    {arg}'
        else:
            s = f'?op{op} {arg:#x}'
        out.append(f'{lab:7s} {at:04d}  {s}')
        k += 1
    return '\n'.join(out)


REV_TYPES = {v: k for k, v in TYPE_NAMES.items()}


def assemble(text, original_path, name=None):
    """Assemble disasm-format text back into commands and splice them into a copy of the original
    script file (header and the trailing tables are kept). Labels are symbolic, so code can be
    inserted; note that the script's entry/event table (after the commands) holds command indices,
    so insertions before an entry point shift it -- append new code at the end and jump to it."""
    import re
    lines = []
    for raw in text.splitlines():
        line = raw.split(';', 1)[0].rstrip()
        if not line.strip():
            continue
        m = re.match(r'\s*(L\w+):\s*(.*)', line)
        label = None
        if m:
            label, line = m.group(1), m.group(2)
        line = re.sub(r'^\s*\d{4}\s+', '', line.strip())  # drop the command number column
        lines.append((label, line.strip()))
    # pass 1: positions
    pos, labels = 0, {}
    for label, ins in lines:
        if label:
            labels[label] = pos
        if not ins:
            continue
        mn = ins.split()[0]
        pos += 2 if mn in ('LIT', 'TRACE') else 1
    words = []
    for label, ins in lines:
        if not ins:
            continue
        parts = ins.split(None, 1)
        mn, rest = parts[0], (parts[1] if len(parts) > 1 else '')
        if mn == 'END':
            words.append((int(rest) if rest else 0) << 4)
        elif mn == 'PUSH':
            words.append(int(rest) << 4 | 1)
        elif mn == 'DECL':
            t = REV_TYPES.get(rest.strip(), rest.strip())
            words.append(ord(t[0]) << 4 | 2)
        elif mn == 'LIT':
            tname, val = rest.split(None, 1)
            t = REV_TYPES.get(tname, tname)[0]
            val = val.strip()
            if t == 'f':
                v = struct.unpack('<I', struct.pack('<f', float(val)))[0]
            else:
                v = int(val, 0) & 0xFFFFFFFF
            words.append(((ord(t) << 16) | (v & 0xFFFF)) << 4 | 3)
            words.append((v >> 16) << 4 | 4)
        elif mn == 'POP':
            words.append(int(rest) << 4 | 5)
        elif mn == 'TEST':
            words.append(int(rest) << 4 | 6)
        elif mn in ('JZ', 'JNZ', 'JMP'):
            cond = {'JZ': 0, 'JNZ': 1, 'JMP': 2}[mn]
            tgt = rest.split()[0]
            t = labels[tgt] if tgt in labels else int(tgt.lstrip('L'))
            words.append(((cond << 20) | t) << 4 | 7)
        elif mn == 'CALL':
            ti = rest.split()[0]
            a, b = ti.split(':')
            words.append(((int(a) << 20) | int(b)) << 4 | 8)
        elif mn == 'LINE':
            words.append(int(rest) << 4 | 9)
        elif mn == 'TRACE':
            a, b = [int(x) for x in rest.split(',')]
            words.append(a << 4 | 10)
            words.append(b << 4 | 11)
        elif mn == 'BREAK':
            words.append(int(rest) << 4 | 12)
        else:
            raise SystemExit(f'unknown instruction: {ins}')
    d = open(original_path, 'rb').read()
    if name is None:
        m = re.search(rb'([a-z0-9_]{2,})\0', d[0x30:])
        name = m.group(1).decode()
    i = d.lower().find(name.lower().encode() + b'\0')
    p = i + len(name) + 1
    n = struct.unpack_from('<I', d, p)[0]
    head, tail = d[:p], d[p + 4 + n * 4:]
    return head + struct.pack(f'<I{len(words)}I', len(words), *words) + tail


if __name__ == '__main__':
    here = os.path.dirname(os.path.abspath(__file__))
    exe = os.path.join(here, '..', '..', 'work', 'PITFALL_unpacked.exe')
    if len(sys.argv) >= 2 and sys.argv[1] == 'funcs':
        funcs = load_funcs(sys.argv[2] if len(sys.argv) > 2 else exe)
        for fid in sorted(funcs):
            print(f'{fid >> 20:2d}:{fid & 0xFFFFF:<4d} {funcs[fid][3]:#010x}  {fmt_func(fid, funcs[fid])}')
    elif len(sys.argv) >= 5 and sys.argv[1] == 'asm':
        data = assemble(open(sys.argv[2]).read(), sys.argv[3], sys.argv[5] if len(sys.argv) > 5 else None)
        open(sys.argv[4], 'wb').write(data)
        print(f'wrote {sys.argv[4]} ({len(data)} bytes)')
    elif len(sys.argv) >= 3 and sys.argv[1] == 'disasm':
        print(disasm(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None, load_funcs(exe)))
    else:
        print(__doc__)
