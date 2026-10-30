"""Run the game's own code in unicorn over a memory snapshot of the running game (used to trace the
data formats: a fake stream answers the game's reads from a file and logs each read with its call
site; see trace_reads.py).

Snapshot: with the game running at its title screen (the class registry is built at start-up),
`python3 emu.py snapshot` copies its readable memory below 2 GB to $PTLE_SNAP (default ./snap).
The exe's .text/.rdata are put back from work/PITFALL_unpacked.exe (ptlefix patches them), every
import is a stub (unknown ones stop with their name), the heap allocators are a bump allocator.
"""
import pickle, struct, sys
from unicorn import *
from unicorn.x86_const import *

import os
SNAP = os.environ.get('PTLE_SNAP', 'snap').rstrip('/') + '/'
EXE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'work', 'PITFALL_unpacked.exe')
STUB_BASE = 0xA0000000      # fake stream vtable + return trap
HEAP_BASE = 0xA8000000      # bump allocator
STACK = 0xA1000000


class Emu:
    def __init__(self, quiet=True, trace=False):
        self.uc = Uc(UC_ARCH_X86, UC_MODE_32)
        regs = pickle.load(open(SNAP + 'regs.pkl', 'rb'))
        for a, b, perm, name in regs:
            if a < 0x400000 and not name:
                pass
            self.uc.mem_map(a, b - a, UC_PROT_ALL)
            self.uc.mem_write(a, open(SNAP + '%08x.bin' % a, 'rb').read())
        self.uc.mem_map(STUB_BASE, 0x10000)
        self.uc.mem_map(HEAP_BASE, 0x8000000)
        self.uc.mem_map(STACK, 0x100000)
        self._gdt(0xA2000000)
        self.heap = HEAP_BASE
        # fake stream vtable: 8 slots, each a distinct stub address
        self.vt = STUB_BASE + 0x100
        for i in range(8):
            self.uc.mem_write(self.vt + 4 * i, struct.pack('<I', STUB_BASE + 0x200 + 0x10 * i))
            self.uc.mem_write(STUB_BASE + 0x200 + 0x10 * i, b'\xc3')
        self.stream = STUB_BASE + 0x40
        self.uc.mem_write(self.stream, struct.pack('<II', self.vt, 0))
        self.ret_trap = STUB_BASE + 0x800
        self.uc.mem_write(self.ret_trap, b'\xf4')
        self.stubs = {}  # address -> python handler(emu) returning (retval, stack bytes to pop)
        self.reads = []
        self.calls = {}
        self.data, self.pos = b'', 0
        self.quiet = quiet
        # the snapshot has ptlefix's patches in the code: put the original .text/.rdata back
        import pefile
        pe = pefile.PE(EXE, fast_load=True)
        for sec in pe.sections:
            if sec.Name.rstrip(b'\0') in (b'.text', b'.rdata'):
                self.uc.mem_write(0x400000 + sec.VirtualAddress, sec.get_data())
        for a, fn in {0x6F9200: self._new, 0x617040: self._pool, 0x8245CB: self._free}.items():
            self.stub(a, fn)
        self._stub_imports()
        self.uc.hook_add(UC_HOOK_CODE, self._code, begin=STUB_BASE, end=STUB_BASE + 0x8000)
        self.uc.hook_add(UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED, self._unmapped)
        self.uc.hook_add(UC_HOOK_MEM_FETCH_UNMAPPED, self._fetch)
        self.blocks = []
        self.first = []
        if trace:
            self.uc.hook_add(UC_HOOK_BLOCK, self._block)

    def _gdt(self, teb):
        # flat code/data segments + an FS segment at the fake TEB (fs:[0] is the SEH chain)
        uc = self.uc
        gdt = 0xA3000000
        uc.mem_map(gdt, 0x1000)
        uc.mem_map(teb, 0x1000)
        uc.mem_write(teb, struct.pack('<I', 0xFFFFFFFF))
        def desc(base, limit, access, flags=0xC):
            return struct.pack('<Q', (limit & 0xFFFF) | (base & 0xFFFFFF) << 16 | access << 40 |
                               ((limit >> 16) & 0xF) << 48 | flags << 52 | (base >> 24) << 56)
        ents = [b'\0' * 8, desc(0, 0xFFFFF, 0x9B), desc(0, 0xFFFFF, 0x93), desc(teb, 0xFFF, 0x93, 0x4),
                desc(0, 0xFFFFF, 0x93)]
        uc.mem_write(gdt, b''.join(ents))
        uc.reg_write(UC_X86_REG_GDTR, (0, gdt, len(ents) * 8 - 1, 0))
        uc.reg_write(UC_X86_REG_CS, 1 << 3)
        uc.reg_write(UC_X86_REG_SS, 4 << 3)
        uc.reg_write(UC_X86_REG_DS, 2 << 3)
        uc.reg_write(UC_X86_REG_ES, 2 << 3)
        uc.reg_write(UC_X86_REG_FS, 3 << 3)

    # ---- helpers
    def u32(self, a): return struct.unpack('<I', self.uc.mem_read(a, 4))[0]
    def arg(self, i): return self.u32(self.uc.reg_read(UC_X86_REG_ESP) + 4 + 4 * i)

    def alloc(self, n):
        a = (self.heap + 15) & ~15
        self.heap = a + max(n, 4)
        self.uc.mem_write(a, b'\0' * max(n, 4))
        return a

    def stub(self, addr, fn):
        """Replace a game function: fn(emu) -> (eax, bytes of arguments the callee pops)."""
        i = len(self.stubs)
        s = STUB_BASE + 0x2000 + 0x10 * i
        self.stubs[s] = fn
        self.uc.mem_write(s, b'\xc3')
        # jmp s at the function's address
        self.uc.mem_write(addr, b'\x68' + struct.pack('<I', s) + b'\xc3')  # push s; ret

    API = {'WaitForSingleObjectEx': (3, 0), 'WaitForSingleObject': (2, 0), 'ReleaseMutex': (1, 1),
           'EnterCriticalSection': (1, 0), 'LeaveCriticalSection': (1, 0), 'GetTickCount': (0, 1000),
           'QueryPerformanceCounter': (1, 1), 'QueryPerformanceFrequency': (1, 1), 'InterlockedIncrement': (1, 1),
           'InterlockedDecrement': (1, 0), 'TlsGetValue': (1, 0), 'SetEvent': (1, 1), 'ResetEvent': (1, 1),
           'Sleep': (1, 0), 'GetLastError': (0, 0), 'SetLastError': (1, 0), 'OutputDebugStringA': (1, 0),
           'GetCurrentThreadId': (0, 1), 'timeGetTime': (0, 1000), 'ReleaseSemaphore': (3, 1),
           'InterlockedExchange': (2, 0), 'CreateFileA': (7, 0xFFFFFFFF), 'GetFileAttributesA': (1, 0xFFFFFFFF), 'FindFirstFileA': (2, 0xFFFFFFFF), 'InterlockedCompareExchange': (3, 0), 'GetCurrentThread': (0, 1)}

    def _stub_imports(self):
        import pefile
        pe = pefile.PE(EXE)
        for imp in pe.DIRECTORY_ENTRY_IMPORT:
            for f in imp.imports:
                name = f.name.decode() if f.name else 'ord%d' % f.ordinal
                i = len(self.stubs)
                s = STUB_BASE + 0x2000 + 0x10 * i
                self.uc.mem_write(s, b'\xc3')
                def h(e, name=name):
                    if name == 'HeapAlloc':
                        return e.alloc(e.arg(2)), 12
                    if name == 'HeapReAlloc':
                        return e.alloc(e.arg(3)), 16
                    if name in ('HeapFree', 'GetProcessHeap', 'HeapSize'):
                        return (0x100 if name == 'HeapSize' else 1), {'HeapFree': 12, 'GetProcessHeap': 0, 'HeapSize': 12}[name]
                    if name not in Emu.API:
                        esp = e.uc.reg_read(UC_X86_REG_ESP)
                        st = [e.u32(esp + 4 * k) for k in range(200)]
                        ex = []
                        for b in e.blocks:
                            if 0x401000 <= b < 0x869000 and (not ex or ex[-1] != b): ex.append(b)
                        raise RuntimeError('API %s called from %#x; recent exe blocks %s' % (name, st[0], ' '.join('%x' % v for v in ex[-80:])))
                    n, rv = Emu.API[name]
                    return rv, 4 * n
                self.stubs[s] = h
                self.uc.mem_write(f.address, struct.pack('<I', s))

    def _new(self, e): return self.alloc(self.arg(0)), 0
    def _pool(self, e): return self.alloc(self.arg(0)), 8
    def _free(self, e): return 0, 0

    def _ret(self, eax, pop):
        uc = self.uc
        esp = uc.reg_read(UC_X86_REG_ESP)
        ret = self.u32(esp)
        uc.reg_write(UC_X86_REG_EAX, eax & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_ESP, esp + 4 + pop)
        uc.reg_write(UC_X86_REG_EIP, ret)

    def _code(self, uc, addr, size, ud):
        if addr in self.stubs:
            eax, pop = self.stubs[addr](self)
            self._ret(eax, pop)
            return
        slot = (addr - (STUB_BASE + 0x200)) // 0x10
        if STUB_BASE + 0x200 <= addr < STUB_BASE + 0x280:
            esp = uc.reg_read(UC_X86_REG_ESP)
            caller = self.u32(esp)
            if slot == 1:    # tell
                self._ret(self.pos, 0)
            elif slot == 2:  # read(dst, n)
                dst, n = self.arg(0), self.arg(1)
                chunk = self.data[self.pos:self.pos + n]
                if len(chunk) < n:
                    raise EOFError('read past end at %#x (n=%d, caller %#x)' % (self.pos, n, caller))
                if dst:
                    uc.mem_write(dst, chunk)
                self.reads.append((self.pos, n, caller))
                self.pos += n
                self._ret(1, 8)
            elif slot == 0:  # skip/seek? log it
                self._ret(0, 0)
            else:
                raise RuntimeError('stream slot %d called from %#x' % (slot, caller))

    def _block(self, uc, addr, size, ud):
        self.blocks.append(addr)
        if len(self.blocks) > 4096:
            del self.blocks[:2048]
        if self.first is not None and len(self.first) < 400000 and 0x401000 <= addr < 0x869000:
            self.first.append(addr)

    def _fetch(self, uc, access, addr, size, value, ud):
        esp = uc.reg_read(UC_X86_REG_ESP)
        ex = [b for b in self.blocks if 0x401000 <= b < 0x95B000]
        print('  FETCH unmapped %#x; [esp]=%#x; recent blocks %s; last exe blocks %s' % (addr, self.u32(esp), ' '.join('%x' % b for b in self.blocks[-12:]), ' '.join('%x' % b for b in ex[-6:])))
        return False

    def _unmapped(self, uc, access, addr, size, value, ud):
        page = addr & ~0xFFF
        if not self.quiet:
            print('  unmapped %s %#x (eip %#x) -> zero page' % ('write' if access == UC_MEM_WRITE_UNMAPPED else 'read', addr, uc.reg_read(UC_X86_REG_EIP)))
        try:
            uc.mem_map(page, 0x1000)
        except UcError:
            return False
        return True

    def call(self, fn, this=0, args=(), maxcount=50_000_000):
        uc = self.uc
        esp = STACK + 0xF0000
        for a in reversed(args):
            esp -= 4; uc.mem_write(esp, struct.pack('<I', a & 0xFFFFFFFF))
        esp -= 4; uc.mem_write(esp, struct.pack('<I', self.ret_trap))
        uc.reg_write(UC_X86_REG_ESP, esp)
        uc.reg_write(UC_X86_REG_EBP, esp)
        uc.reg_write(UC_X86_REG_ECX, this)
        try:
            uc.emu_start(fn, self.ret_trap, count=maxcount)
        except UcError as ex:
            raise RuntimeError('%s at eip %#x' % (ex, uc.reg_read(UC_X86_REG_EIP)))
        return uc.reg_read(UC_X86_REG_EAX)


def snapshot(out=None):
    """copy the running game's memory (Linux /proc, the game under Wine)"""
    import subprocess
    out = (out or SNAP).rstrip('/') + '/'
    os.makedirs(out, exist_ok=True)
    pid = subprocess.run(['pgrep', '-x', 'PITFALL The Los'], capture_output=True, text=True).stdout.split()[0]
    regs = []
    mem = open('/proc/%s/mem' % pid, 'rb')
    for line in open('/proc/%s/maps' % pid):
        f = line.split()
        a, b = (int(x, 16) for x in f[0].split('-'))
        name = f[5] if len(f) > 5 else ''
        if 'r' not in f[1] or b > 0x80000000 or name.endswith('.nls'):
            continue
        try:
            mem.seek(a)
            d = mem.read(b - a)
        except OSError:
            continue
        open(out + '%08x.bin' % a, 'wb').write(d)
        regs.append((a, b, f[1], name))
    pickle.dump(regs, open(out + 'regs.pkl', 'wb'))
    print(len(regs), 'regions')


if __name__ == '__main__' and len(sys.argv) > 1 and sys.argv[1] == 'snapshot':
    snapshot(sys.argv[2] if len(sys.argv) > 2 else None)
