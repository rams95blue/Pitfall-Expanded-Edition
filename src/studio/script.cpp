#include "script.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

#include "script_funcs.h"

namespace studio {
namespace {

uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

const char* TypeName(char c) {
    switch (c) {
        case ' ': return "void";
        case 'i': return "int";
        case 'f': return "float";
        case 'v': return "vector";
        case 'm': return "matrix";
        case 's': return "string";
        case 'r': return "resource";
        case 'p': return "instance";
        case 'o': return "sound";
        case 'e': return "script";
        case 'a': return "animation";
        case 'h': return "shader";
        case 'w': return "model";
        case 't': return "particletype";
        case 'b': return "bool";
        case 'c': return "char";
        default: return nullptr;
    }
}
char TypeChar(const std::string& n) {
    static const char kAll[] = " ifvmsrpoeahwtbc";
    for (const char* c = kAll; *c; ++c)
        if (n == TypeName(*c)) return *c;
    return n.empty() ? '?' : n[0];
}

const ScriptFunc* Func(uint32_t id) {
    static std::map<uint32_t, const ScriptFunc*> m;
    if (m.empty())
        for (unsigned i = 0; i < kScriptFuncCount; ++i) m[kScriptFuncs[i].id] = &kScriptFuncs[i];
    auto it = m.find(id);
    return it == m.end() ? nullptr : it->second;
}

// a command list at `at` (u32 n, n commands) that fits and whose opcodes make sense
bool Plausible(const Bytes& d, size_t at) {
    if (at + 4 > d.size()) return false;
    const uint32_t n = U32(&d[at]);
    if (n == 0 || n > 200000 || at + 4 + static_cast<size_t>(n) * 4 > d.size()) return false;
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t op = U32(&d[at + 4 + k * 4]) & 0xF;
        if (op == 3 || op == 10) {  // two words: the second is opcode 4 / 11
            if (k + 1 >= n || (U32(&d[at + 8 + k * 4]) & 0xF) != (op == 3 ? 4u : 11u)) return false;
            ++k;
        } else if (op == 4 || op == 11 || op > 12) {
            return false;
        }
    }
    return true;
}

// where the command count is: right after the name
bool Locate(const Bytes& d, const std::string& name, size_t& countAt) {
    if (name.empty()) return false;
    for (size_t i = 0; i + name.size() + 5 <= d.size(); ++i) {
        bool eq = true;
        for (size_t k = 0; k < name.size() && eq; ++k) eq = std::tolower(d[i + k]) == std::tolower(static_cast<unsigned char>(name[k]));
        if (eq && d[i + name.size()] == 0 && Plausible(d, i + name.size() + 1)) {
            countAt = i + name.size() + 1;
            return true;
        }
    }
    return false;
}

}  // namespace

std::string FuncSignature(uint32_t id) {
    const ScriptFunc* f = Func(id);
    if (!f) return "";
    std::string s = TypeName(f->ret) ? TypeName(f->ret) : std::string(1, f->ret);
    s += std::string(" ") + f->name + "(";
    bool first = true;
    for (const char* p = f->params; *p; ++p) {
        if (*p == '0') continue;
        if (!first) s += ", ";
        first = false;
        const char* t = TypeName(*p);
        s += t ? t : std::string(1, *p);
    }
    return s + ")";
}

std::vector<uint32_t> FindFuncs(const std::string& prefix, size_t max) {
    std::vector<uint32_t> out;
    for (unsigned i = 0; i < kScriptFuncCount && out.size() < max; ++i) {
        const char* n = kScriptFuncs[i].name;
        bool eq = true;
        for (size_t k = 0; k < prefix.size() && eq; ++k) eq = n[k] && std::tolower(n[k]) == std::tolower(static_cast<unsigned char>(prefix[k]));
        if (eq) out.push_back(kScriptFuncs[i].id);
    }
    return out;
}

std::string ScriptName(const Bytes& d) {
    // the identifier (lower case, digits, _) right before a plausible command list
    for (size_t i = 0; i < d.size(); ++i) {
        if (i && (std::isalnum(d[i - 1]) || d[i - 1] == '_')) continue;
        size_t j = i;
        while (j < d.size() && (std::islower(d[j]) || std::isdigit(d[j]) || d[j] == '_')) ++j;
        if (j - i >= 2 && j < d.size() && d[j] == 0 && Plausible(d, j + 1)) return std::string(reinterpret_cast<const char*>(&d[i]), j - i);
        if (j > i) i = j;
    }
    return "";
}

bool Disassemble(const Bytes& d, std::string& text, std::string& err) {
    const std::string name = ScriptName(d);
    size_t at = 0;
    if (!Locate(d, name, at)) {
        err = "not a script (no name / command list)";
        return false;
    }
    const uint32_t n = U32(&d[at]);
    std::vector<uint32_t> c(n);
    for (uint32_t i = 0; i < n; ++i) c[i] = U32(&d[at + 4 + i * 4]);
    std::set<uint32_t> targets;
    for (uint32_t w : c)
        if ((w & 0xF) == 7) targets.insert(w >> 4 & 0xFFFFF);
    std::ostringstream o;
    char b[256];
    o << "; script \"" << name << "\"  " << n << " commands\n";
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t w = c[k], op = w & 0xF, arg = w >> 4;
        char lab[16] = "";
        if (targets.count(k)) std::snprintf(lab, sizeof(lab), "L%04u:", static_cast<unsigned>(k));
        std::string s;
        if (op == 1) std::snprintf(b, sizeof(b), "PUSH   %u", arg), s = b;
        else if (op == 2) {
            const char t = static_cast<char>(arg);
            s = std::string("DECL   ") + (TypeName(t) ? TypeName(t) : std::string(1, t));
        } else if (op == 3) {
            const char t = static_cast<char>(arg >> 16);
            const uint32_t hi = k + 1 < n ? c[k + 1] >> 4 : 0;
            const uint32_t v = (hi << 16) | (arg & 0xFFFF);
            if (t == 'f') {
                float f;
                std::memcpy(&f, &v, 4);
                std::snprintf(b, sizeof(b), "LIT    float %.9g", f);
            } else if (t == 'i' && static_cast<int32_t>(v) > -100000 && static_cast<int32_t>(v) < 100000) {
                std::snprintf(b, sizeof(b), "LIT    int %d", static_cast<int32_t>(v));
            } else {
                std::snprintf(b, sizeof(b), "LIT    %s 0x%08x", TypeName(t) ? TypeName(t) : "?", v);
            }
            s = b;
            ++k;
        } else if (op == 5) std::snprintf(b, sizeof(b), "POP    %u", arg), s = b;
        else if (op == 6) std::snprintf(b, sizeof(b), "TEST   %u", arg), s = b;
        else if (op == 7) {
            const unsigned cond = arg >> 20;
            std::snprintf(b, sizeof(b), "%s    L%04u", cond == 0 ? "JZ " : cond == 1 ? "JNZ" : cond == 2 ? "JMP" : "J? ", arg & 0xFFFFF);
            s = b;
        } else if (op == 8) {
            std::snprintf(b, sizeof(b), "CALL   %u:%u  ", arg >> 20, arg & 0xFFFFF);
            s = b + FuncSignature(arg);
        } else if (op == 9) std::snprintf(b, sizeof(b), "LINE   %u", arg), s = b;
        else if (op == 10) {
            std::snprintf(b, sizeof(b), "TRACE  %u, %u", arg, k + 1 < n ? c[k + 1] >> 4 : 0);
            s = b;
            ++k;
        } else if (op == 12) std::snprintf(b, sizeof(b), "BREAK  %u", arg), s = b;
        else if (op == 0) s = arg ? "END    " + std::to_string(arg) : "END";
        else std::snprintf(b, sizeof(b), "?op%u 0x%x", op, arg), s = b;
        std::snprintf(b, sizeof(b), "%-7s %04u  ", lab, static_cast<unsigned>(op == 3 || op == 10 ? k - 1 : k));
        o << b << s << "\n";
    }
    text = o.str();
    return true;
}

bool Assemble(const std::string& text, const Bytes& orig, Bytes& out, std::string& err) {
    struct Line {
        std::string label, mn, rest;
        int no;
    };
    std::vector<Line> lines;
    std::istringstream in(text);
    std::string raw;
    int no = 0;
    auto trim = [](std::string s) {
        size_t a = s.find_first_not_of(" \t\r"), z = s.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : s.substr(a, z - a + 1);
    };
    while (std::getline(in, raw)) {
        ++no;
        std::string l = raw.substr(0, raw.find(';'));
        l = trim(l);
        if (l.empty()) continue;
        Line ln;
        ln.no = no;
        if (l[0] == 'L') {
            const size_t c = l.find(':');
            if (c != std::string::npos && c > 1 && l.find_first_of(" \t") > c) {
                ln.label = l.substr(0, c);
                l = trim(l.substr(c + 1));
            }
        }
        // the command number column
        size_t d = 0;
        while (d < l.size() && std::isdigit(static_cast<unsigned char>(l[d]))) ++d;
        if (d == 4 && (d == l.size() || l[d] == ' ' || l[d] == '\t')) l = trim(l.substr(d));
        const size_t sp = l.find_first_of(" \t");
        ln.mn = l.substr(0, sp);
        ln.rest = sp == std::string::npos ? "" : trim(l.substr(sp));
        lines.push_back(ln);
    }
    std::map<std::string, uint32_t> labels;
    uint32_t pos = 0;
    for (const Line& l : lines) {
        if (!l.label.empty()) labels[l.label] = pos;
        if (!l.mn.empty()) pos += (l.mn == "LIT" || l.mn == "TRACE") ? 2 : 1;
    }
    std::vector<uint32_t> w;
    auto num = [](const std::string& s) { return static_cast<uint32_t>(std::strtoul(s.c_str(), nullptr, 0)); };
    for (const Line& l : lines) {
        const std::string& m = l.mn;
        auto bad = [&](const char* why) {
            err = "line " + std::to_string(l.no) + ": " + why;
            return false;
        };
        if (m.empty()) continue;
        if (m == "END") w.push_back(num(l.rest) << 4);
        else if (m == "PUSH") w.push_back(num(l.rest) << 4 | 1);
        else if (m == "DECL") w.push_back(static_cast<uint32_t>(static_cast<unsigned char>(TypeChar(l.rest))) << 4 | 2);
        else if (m == "LIT") {
            const size_t sp = l.rest.find_first_of(" \t");
            if (sp == std::string::npos) return bad("LIT needs a type and a value");
            const char t = TypeChar(l.rest.substr(0, sp));
            const std::string val = trim(l.rest.substr(sp));
            uint32_t v;
            if (t == 'f') {
                const float f = std::strtof(val.c_str(), nullptr);
                std::memcpy(&v, &f, 4);
            } else {
                v = static_cast<uint32_t>(std::strtoll(val.c_str(), nullptr, 0));
            }
            w.push_back(((static_cast<uint32_t>(static_cast<unsigned char>(t)) << 16) | (v & 0xFFFF)) << 4 | 3);
            w.push_back((v >> 16) << 4 | 4);
        } else if (m == "POP") w.push_back(num(l.rest) << 4 | 5);
        else if (m == "TEST") w.push_back(num(l.rest) << 4 | 6);
        else if (m == "JZ" || m == "JNZ" || m == "JMP") {
            const uint32_t cond = m == "JZ" ? 0 : m == "JNZ" ? 1 : 2;
            const std::string tg = l.rest.substr(0, l.rest.find_first_of(" \t"));
            uint32_t t;
            if (labels.count(tg)) t = labels[tg];
            else if (tg.size() > 1 && tg[0] == 'L' && std::isdigit(static_cast<unsigned char>(tg[1]))) t = static_cast<uint32_t>(std::strtoul(tg.c_str() + 1, nullptr, 10));
            else return bad("unknown label");
            w.push_back(((cond << 20) | t) << 4 | 7);
        } else if (m == "CALL") {
            const std::string f = l.rest.substr(0, l.rest.find_first_of(" \t("));
            const size_t c = f.find(':');
            uint32_t id = 0;
            if (c != std::string::npos && std::isdigit(static_cast<unsigned char>(f[0]))) {
                id = (num(f.substr(0, c)) << 20) | num(f.substr(c + 1));
            } else {
                int found = 0;
                for (unsigned i = 0; i < kScriptFuncCount; ++i)
                    if (f == kScriptFuncs[i].name) id = kScriptFuncs[i].id, ++found;
                if (!found) return bad("unknown function (write it as table:index, or a known name)");
                if (found > 1) return bad("that name has several versions: write it as table:index");
            }
            w.push_back(id << 4 | 8);
        } else if (m == "LINE") w.push_back(num(l.rest) << 4 | 9);
        else if (m == "TRACE") {
            const size_t c = l.rest.find(',');
            w.push_back(num(l.rest) << 4 | 10);
            w.push_back((c == std::string::npos ? 0 : num(l.rest.substr(c + 1))) << 4 | 11);
        } else if (m == "BREAK") w.push_back(num(l.rest) << 4 | 12);
        else return bad(("unknown instruction " + m).c_str());
    }
    const std::string name = ScriptName(orig);
    size_t at = 0;
    if (!Locate(orig, name, at)) {
        err = "the original is not a script";
        return false;
    }
    const uint32_t n = U32(&orig[at]);
    out.assign(orig.begin(), orig.begin() + static_cast<long>(at));
    const uint32_t cnt = static_cast<uint32_t>(w.size());
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(cnt >> (8 * i)));
    for (uint32_t x : w)
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(x >> (8 * i)));
    out.insert(out.end(), orig.begin() + static_cast<long>(at + 4 + static_cast<size_t>(n) * 4), orig.end());
    return true;
}

}  // namespace studio
