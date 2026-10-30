// The game's compiled scripts (Scripts section; ERScript): a disassembler and an assembler, so the
// level editor can show and change a level's logic. C++ twin of tools/script/ptlescript.py.
//
// A script file: a header, the script's name, u32 n, n 32-bit commands, then tables (entry points,
// strings). Commands: low 4 bits = opcode, upper 28 = operand (see ptlescript.py). The text format:
//     L0012:  0012  LIT    int 5
//                   CALL   6:12  void SetFoo(int)        ("CALL SetFoo" works too)
// Labels are symbolic, so code can be added; the entry table after the commands holds command
// indices, so new code goes at the end (jump to it).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace studio {

using Bytes = std::vector<uint8_t>;

// the script's name (resource names are lower case: the first identifier after the header)
std::string ScriptName(const Bytes& file);
bool Disassemble(const Bytes& file, std::string& text, std::string& err);
// assembles `text` into a copy of `orig` (its header and tables kept)
bool Assemble(const std::string& text, const Bytes& orig, Bytes& out, std::string& err);
// a native function's signature ("void SetFoo(int)"), or "" for an unknown id
std::string FuncSignature(uint32_t id);
// ids of the native functions whose name starts with `prefix` (for the editor's completion list)
std::vector<uint32_t> FindFuncs(const std::string& prefix, size_t max = 40);

}  // namespace studio
