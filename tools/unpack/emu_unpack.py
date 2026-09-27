#!/usr/bin/env python3
"""
Emulation-based unpacker for the PECompact 2.x-wrapped PITFALL The Lost Expedition.exe.

Runs the packer stub in Unicorn with a minimal fake Win32 (SEH dispatch, LoadLibraryA,
GetProcAddress, VirtualAlloc/Free/Protect, GetModuleHandleA), stops at the first transfer
into the original .text (OEP), dumps the image and records every import the stub resolved
so rebuild_pe.py can reconstruct a clean import table.

Usage: emu_unpack.py <packed.exe> <out_dir>
"""
import json
import struct
import sys

import pefile
from unicorn import (UC_ARCH_X86, UC_HOOK_CODE, UC_HOOK_MEM_UNMAPPED, UC_MODE_32, Uc, UcError)
from unicorn.x86_const import *

PAGE = 0x1000
STACK_BASE, STACK_SIZE = 0x00100000, 0x00100000
TEB_BASE, PEB_BASE = 0x7FFD0000, 0x7FFDF000
API_BASE, API_SIZE = 0x7E000000, 0x00100000
HEAP_BASE, HEAP_SIZE = 0x20000000, 0x10000000
SEH_RET = API_BASE + API_SIZE - 0x10       # magic return address after an SEH handler
MOD_BASE = 0x70000000                        # fake module handles

def align(x, a=PAGE):
    return (x + a - 1) & ~(a - 1)

# stdcall arg counts for APIs the stub might call
ARGC = {
    "LoadLibraryA": 1, "GetProcAddress": 2, "VirtualAlloc": 4, "VirtualFree": 3,
    "VirtualProtect": 4, "GetModuleHandleA": 1, "GetModuleFileNameA": 3,
    "IsDebuggerPresent": 0, "GetCurrentProcess": 0, "FlushInstructionCache": 3,
    "GetVersion": 0, "GetTickCount": 0, "ExitProcess": 1, "MessageBoxA": 4,
    "CloseHandle": 1, "GetLastError": 0, "SetLastError": 1, "LoadLibraryExA": 3,
}


class Emu:
    def __init__(self, path):
        self.pe = pefile.PE(path)
        oh = self.pe.OPTIONAL_HEADER
        self.base, self.size = oh.ImageBase, oh.SizeOfImage
        text = self.pe.sections[0]
        self.text_lo = self.base + text.VirtualAddress
        self.text_hi = self.text_lo + text.Misc_VirtualSize
        self.entry = self.base + oh.AddressOfEntryPoint
        self.uc = Uc(UC_ARCH_X86, UC_MODE_32)
        self.apis = {}          # addr -> (dll, name)
        self.api_by_name = {}   # (dll,name) -> addr
        self.next_api = API_BASE
        self.mods = {}          # handle -> dll name
        self.heap_next = HEAP_BASE
        self.left_text = False
        self.oep = None
        self.log = []
        self.insn_count = 0

    # ---------- memory setup ----------
    def setup(self):
        uc = self.uc
        uc.mem_map(self.base, align(self.size))
        uc.mem_write(self.base, self.pe.get_memory_mapped_image()[: self.size])
        uc.mem_map(STACK_BASE, STACK_SIZE)
        uc.mem_map(TEB_BASE, 0x2000)
        uc.mem_map(PEB_BASE, PAGE)
        uc.mem_map(API_BASE, API_SIZE)
        uc.mem_write(API_BASE, b"\xC3" * API_SIZE)
        uc.mem_map(HEAP_BASE, HEAP_SIZE)
        uc.mem_map(MOD_BASE, 0x100000)  # fake module headers region (readable zeros)
        # TEB
        esp = STACK_BASE + STACK_SIZE - 0x100
        teb = struct.pack("<IIII", 0xFFFFFFFF, STACK_BASE + STACK_SIZE, STACK_BASE, 0)
        uc.mem_write(TEB_BASE, teb)
        uc.mem_write(TEB_BASE + 0x18, struct.pack("<I", TEB_BASE))
        uc.mem_write(TEB_BASE + 0x30, struct.pack("<I", PEB_BASE))
        uc.mem_write(PEB_BASE + 0x08, struct.pack("<I", self.base))  # ImageBaseAddress
        uc.mem_write(PEB_BASE + 0x02, b"\x00")                         # BeingDebugged
        self._setup_fs()
        # kernel32 IAT of the packed file -> fake APIs
        for d in self.pe.DIRECTORY_ENTRY_IMPORT:
            for imp in d.imports:
                a = self._api_addr(d.dll.decode().lower(), imp.name.decode())
                uc.mem_write(imp.address, struct.pack("<I", a))
        # initial stack: return to ExitProcess-ish magic, like BaseProcessStart
        uc.mem_write(esp, struct.pack("<I", self._api_addr("kernel32.dll", "ExitThread")))
        uc.reg_write(UC_X86_REG_ESP, esp)
        uc.reg_write(UC_X86_REG_EBP, 0)
        uc.reg_write(UC_X86_REG_EAX, self.entry)
        uc.reg_write(UC_X86_REG_EBX, PEB_BASE)
        uc.hook_add(UC_HOOK_CODE, self._on_code)
        uc.hook_add(UC_HOOK_MEM_UNMAPPED, self._on_fault)

    def _setup_fs(self):
        # Flat GDT with an FS descriptor pointing at the TEB.
        uc = self.uc
        gdt_base = 0x3000_0000
        uc.mem_map(gdt_base, PAGE)

        def desc(base, limit, access, flags=0xC):
            return struct.pack("<Q", (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (access << 40)
                               | (((limit >> 16) & 0xF) << 48) | (flags << 52) | (((base >> 24) & 0xFF) << 56))
        gdt = b"\0" * 8
        gdt += desc(0, 0xFFFFF, 0x9A)          # 1 code
        gdt += desc(0, 0xFFFFF, 0x92)          # 2 data
        gdt += desc(TEB_BASE, 0xFFF, 0x92, 4)  # 3 fs (byte granular)
        gdt += desc(0, 0xFFFFF, 0x96)          # 4 stack (ring0 data for SS)
        uc.mem_write(gdt_base, gdt)
        uc.reg_write(UC_X86_REG_GDTR, (0, gdt_base, len(gdt) - 1, 0))
        uc.reg_write(UC_X86_REG_CS, 1 << 3)
        uc.reg_write(UC_X86_REG_DS, 2 << 3)
        uc.reg_write(UC_X86_REG_ES, 2 << 3)
        uc.reg_write(UC_X86_REG_SS, 4 << 3)
        uc.reg_write(UC_X86_REG_FS, 3 << 3)

    def _api_addr(self, dll, name):
        key = (dll.lower(), name)
        if key not in self.api_by_name:
            a = self.next_api
            self.next_api += 0x10
            self.api_by_name[key] = a
            self.apis[a] = key
        return self.api_by_name[key]

    # ---------- helpers ----------
    def r32(self, a):
        return struct.unpack("<I", self.uc.mem_read(a, 4))[0]

    def w32(self, a, v):
        self.uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))

    def cstr(self, a):
        out = b""
        while True:
            c = bytes(self.uc.mem_read(a, 1))
            if c == b"\0":
                return out.decode("latin1")
            out += c
            a += 1

    def alloc(self, size):
        a = self.heap_next
        self.heap_next = align(self.heap_next + max(size, 1), 0x10000)
        return a

    # ---------- SEH ----------
    CTX_SIZE = 0x2CC

    def _on_fault(self, uc, access, address, size, value, user):
        eip = uc.reg_read(UC_X86_REG_EIP)
        self.log.append(f"fault access={access} addr={address:#x} eip={eip:#x} -> SEH")
        self._fault = (eip, address)
        return False

    def _raise(self, code, eip, fault_addr):
        uc = self.uc
        esp = uc.reg_read(UC_X86_REG_ESP)
        frame = self.r32(TEB_BASE)               # fs:[0]
        handler = self.r32(frame + 4)
        # CONTEXT (x86) with CONTEXT_FULL
        regs = {n: uc.reg_read(r) for n, r in [
            ("edi", UC_X86_REG_EDI), ("esi", UC_X86_REG_ESI), ("ebx", UC_X86_REG_EBX),
            ("edx", UC_X86_REG_EDX), ("ecx", UC_X86_REG_ECX), ("eax", UC_X86_REG_EAX),
            ("ebp", UC_X86_REG_EBP), ("esp", UC_X86_REG_ESP), ("eflags", UC_X86_REG_EFLAGS)]}
        sp = (esp - 0x400) & ~0xF
        ctx = sp - self.CTX_SIZE
        rec = ctx - 0x50
        uc.mem_write(ctx, b"\0" * self.CTX_SIZE)
        self.w32(ctx + 0x00, 0x10007)
        for off, n in [(0x9C, "edi"), (0xA0, "esi"), (0xA4, "ebx"), (0xA8, "edx"),
                       (0xAC, "ecx"), (0xB0, "eax"), (0xB4, "ebp"), (0xC0, "eflags"), (0xC4, "esp")]:
            self.w32(ctx + off, regs[n])
        self.w32(ctx + 0xB8, eip)
        self.w32(ctx + 0xBC, 0x08)
        uc.mem_write(rec, b"\0" * 0x50)
        self.w32(rec + 0, code)
        self.w32(rec + 0x0C, eip)
        self.w32(rec + 0x10, 2)
        self.w32(rec + 0x14, 1)
        self.w32(rec + 0x18, fault_addr)
        # call handler(rec, frame, ctx, dispatcher)
        stk = rec - 0x20
        for i, v in enumerate([SEH_RET, rec, frame, ctx, 0]):
            self.w32(stk + 4 * i, v)
        self._pending_ctx = ctx
        uc.reg_write(UC_X86_REG_ESP, stk)
        uc.reg_write(UC_X86_REG_EIP, handler)

    def _seh_return(self):
        uc = self.uc
        ctx = self._pending_ctx
        disp = uc.reg_read(UC_X86_REG_EAX)
        if disp != 0:
            raise RuntimeError(f"SEH handler returned {disp}, not ContinueExecution")
        for off, r in [(0x9C, UC_X86_REG_EDI), (0xA0, UC_X86_REG_ESI), (0xA4, UC_X86_REG_EBX),
                       (0xA8, UC_X86_REG_EDX), (0xAC, UC_X86_REG_ECX), (0xB0, UC_X86_REG_EAX),
                       (0xB4, UC_X86_REG_EBP), (0xC0, UC_X86_REG_EFLAGS), (0xC4, UC_X86_REG_ESP)]:
            uc.reg_write(r, self.r32(ctx + off))
        eip = self.r32(ctx + 0xB8)
        self.log.append(f"SEH continue at {eip:#x}")
        self.left_text = False  # resuming at the faulting insn is not the OEP
        uc.reg_write(UC_X86_REG_EIP, eip)

    # ---------- code hook ----------
    def _on_code(self, uc, address, size, user):
        self.insn_count += 1
        if address == SEH_RET:
            self._seh_return()
            return
        if API_BASE <= address < API_BASE + API_SIZE:
            self._do_api(address)
            return
        in_text = self.text_lo <= address < self.text_hi
        if not in_text:
            self.left_text = True
        elif self.left_text and self.oep is None:
            self.oep = address
            self.log.append(f"OEP candidate {address:#x} after {self.insn_count} insns")
            uc.emu_stop()

    def _do_api(self, address):
        uc = self.uc
        dll, name = self.apis[address]
        esp = uc.reg_read(UC_X86_REG_ESP)
        ret = self.r32(esp)
        args = [self.r32(esp + 4 + 4 * i) for i in range(6)]
        eax = 0
        if name in ("LoadLibraryA", "GetModuleHandleA", "LoadLibraryExA"):
            if args[0] == 0:
                eax = self.base
            else:
                n = self.cstr(args[0]).lower()
                if not n.endswith(".dll") and "." not in n:
                    n += ".dll"
                h = next((h for h, m in self.mods.items() if m == n), None)
                if h is None:
                    h = MOD_BASE + 0x10000 * (len(self.mods) + 1)
                    self.mods[h] = n
                eax = h
            self.log.append(f"{name}({self.cstr(args[0]) if args[0] else 'NULL'}) -> {eax:#x}")
        elif name == "GetProcAddress":
            mod = self.mods.get(args[0], "kernel32.dll" if args[0] not in self.mods else None)
            if args[1] < 0x10000:
                fn = f"#{args[1]}"
            else:
                fn = self.cstr(args[1])
            eax = self._api_addr(mod, fn)
        elif name == "VirtualAlloc":
            eax = args[0] if args[0] else self.alloc(args[1])
            if args[0] and not (self.base <= args[0] < self.base + self.size):
                uc.mem_map(args[0] & ~0xFFF, align(args[1]))
            self.log.append(f"VirtualAlloc({args[0]:#x},{args[1]:#x}) -> {eax:#x}")
        elif name in ("VirtualFree", "VirtualProtect", "FlushInstructionCache", "CloseHandle"):
            if name == "VirtualProtect" and args[3]:
                self.w32(args[3], 0x40)
            eax = 1
        elif name == "GetModuleFileNameA":
            s = b"C:\\Games\\PITFALL\\Game\\PITFALL The Lost Expedition.exe\0"
            uc.mem_write(args[1], s[: args[2]])
            eax = len(s) - 1
        elif name in ("IsDebuggerPresent", "GetLastError", "SetLastError"):
            eax = 0
        elif name == "GetVersion":
            eax = 0x0A280105  # XP SP2-ish
        elif name == "GetCurrentProcess":
            eax = 0xFFFFFFFF
        elif name == "GetTickCount":
            eax = 0x12345678
        else:
            raise RuntimeError(f"unhandled API {dll}!{name} called from {ret:#x} args={[hex(a) for a in args]}")
        argc = ARGC.get(name, 0)
        uc.reg_write(UC_X86_REG_EAX, eax)
        uc.reg_write(UC_X86_REG_ESP, esp + 4 + 4 * argc)
        uc.reg_write(UC_X86_REG_EIP, ret)

    def run(self):
        start = self.entry
        self._fault = None
        while True:
            try:
                self.uc.emu_start(start, 0xFFFFFFFF, count=2_000_000_000)
                return
            except UcError as e:
                eip = self.uc.reg_read(UC_X86_REG_EIP)
                if self._fault is None:
                    raise RuntimeError(f"emulation error {e} at {eip:#x}") from e
                feip, faddr = self._fault
                self._fault = None
                self._raise(0xC0000005, feip, faddr)
                start = self.uc.reg_read(UC_X86_REG_EIP)


def main():
    src, out = sys.argv[1], sys.argv[2]
    emu = Emu(src)
    emu.setup()
    emu.run()
    for line in emu.log[-40:]:
        print(line)
    if emu.oep is None:
        sys.exit("no OEP reached")
    img = bytes(emu.uc.mem_read(emu.base, emu.size))
    open(f"{out}/image.bin", "wb").write(img)
    meta = {
        "image_base": emu.base, "size_of_image": emu.size, "oep": emu.oep,
        "apis": {str(a): [d, n] for a, (d, n) in emu.apis.items()},
        "instructions": emu.insn_count,
    }
    json.dump(meta, open(f"{out}/unpack_meta.json", "w"), indent=1)
    print(f"OEP={emu.oep:#x}, resolved APIs={len(emu.apis)}, insns={emu.insn_count}")


if __name__ == "__main__":
    main()
