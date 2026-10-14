#include "laa.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace laa {
namespace {

std::string g_exe;

bool ReadAll(const char* path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const DWORD size = GetFileSize(h, nullptr);
    out.resize(size);
    DWORD got = 0;
    const bool ok = size != INVALID_FILE_SIZE && ReadFile(h, out.data(), size, &got, nullptr) && got == size;
    CloseHandle(h);
    return ok;
}

// offset of the COFF characteristics and of the optional header's CheckSum, 0 if not a PE file
bool Offsets(const std::vector<uint8_t>& d, size_t* chr, size_t* sum) {
    if (d.size() < 0x40 || d[0] != 'M' || d[1] != 'Z') return false;
    uint32_t pe;
    std::memcpy(&pe, &d[0x3C], 4);
    if (pe + 0x60 > d.size() || std::memcmp(&d[pe], "PE\0\0", 4)) return false;
    *chr = pe + 4 + 18;   // IMAGE_FILE_HEADER.Characteristics
    *sum = pe + 24 + 64;  // IMAGE_OPTIONAL_HEADER32.CheckSum
    return true;
}

uint32_t PeChecksum(const std::vector<uint8_t>& d, size_t sumOff) {
    uint64_t s = 0;
    for (size_t i = 0; i + 1 < d.size(); i += 2) {
        if (i == sumOff || i == sumOff + 2) continue;
        s += static_cast<uint32_t>(d[i] | d[i + 1] << 8);
        s = (s & 0xFFFF) + (s >> 16);
    }
    if (d.size() & 1) {
        s += d.back();
        s = (s & 0xFFFF) + (s >> 16);
    }
    s = (s & 0xFFFF) + (s >> 16);
    return static_cast<uint32_t>(s) + static_cast<uint32_t>(d.size());
}

void Err(char* err, int n, const char* what, DWORD code) {
    if (!err || n <= 0) return;
    if (code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION)
        std::snprintf(err, static_cast<size_t>(n), "%s: access denied (a protected folder such as Program Files? run the launcher as administrator)", what);
    else
        std::snprintf(err, static_cast<size_t>(n), "%s (error %lu)", what, static_cast<unsigned long>(code));
}

bool SameFile(const char* a, const char* b) {
    char fa[MAX_PATH], fb[MAX_PATH];
    if (!GetFullPathNameA(a, MAX_PATH, fa, nullptr) || !GetFullPathNameA(b, MAX_PATH, fb, nullptr)) return false;
    return lstrcmpiA(fa, fb) == 0;
}

}  // namespace

const char* GameExe() {
    if (g_exe.empty()) {
        char p[MAX_PATH];
        GetModuleFileNameA(nullptr, p, MAX_PATH);
        g_exe = p;
    }
    return g_exe.c_str();
}

void SetGameExe(const char* path) { g_exe = path ? path : ""; }

int FileFlag(const char* exe) {
    std::vector<uint8_t> d;
    size_t chr, sum;
    if (!ReadAll(exe, d) || !Offsets(d, &chr, &sum)) return -1;
    return (d[chr] & IMAGE_FILE_LARGE_ADDRESS_AWARE) ? 1 : 0;
}

bool Active() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
}

bool Set(const char* exe, bool on, char* err, int errLen) {
    std::vector<uint8_t> d;
    size_t chr, sum;
    if (!ReadAll(exe, d)) {
        Err(err, errLen, "can't read the game exe", GetLastError());
        return false;
    }
    if (!Offsets(d, &chr, &sum)) {
        Err(err, errLen, "the game exe is not a PE file", 0);
        return false;
    }
    const bool cur = (d[chr] & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
    if (cur == on) return true;
    const std::string bak = std::string(exe) + ".bak";
    if (GetFileAttributesA(bak.c_str()) == INVALID_FILE_ATTRIBUTES) CopyFileA(exe, bak.c_str(), TRUE);
    if (on) d[chr] |= IMAGE_FILE_LARGE_ADDRESS_AWARE;
    else d[chr] &= static_cast<uint8_t>(~IMAGE_FILE_LARGE_ADDRESS_AWARE);
    const uint32_t cs = PeChecksum(d, sum);
    std::memcpy(&d[sum], &cs, 4);

    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    if (SameFile(self, exe)) {  // the running game: move it aside, write the new file in its place
        const std::string old = std::string(exe) + ".old";
        DeleteFileA(old.c_str());
        // still there: .old is the running image (changed twice in one session), and the file at
        // `exe` is our earlier copy, which can be written in place
        if (GetFileAttributesA(old.c_str()) == INVALID_FILE_ATTRIBUTES && !MoveFileExA(exe, old.c_str(), 0)) {
            Err(err, errLen, "can't rename the running game exe", GetLastError());
            return false;
        }
    }
    HANDLE h = CreateFileA(exe, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        const std::string old = std::string(exe) + ".old";
        if (GetFileAttributesA(old.c_str()) != INVALID_FILE_ATTRIBUTES && GetFileAttributesA(exe) == INVALID_FILE_ATTRIBUTES)
            MoveFileExA(old.c_str(), exe, 0);  // put the original back
        Err(err, errLen, "can't write the game exe", e);
        return false;
    }
    DWORD put = 0;
    const bool ok = WriteFile(h, d.data(), static_cast<DWORD>(d.size()), &put, nullptr) && put == d.size();
    const DWORD e = GetLastError();
    CloseHandle(h);
    if (!ok) {
        Err(err, errLen, "writing the game exe failed", e);
        return false;
    }
    return true;
}

void Cleanup(const char* exe) {
    const std::string old = std::string(exe) + ".old";
    if (GetFileAttributesA(old.c_str()) != INVALID_FILE_ATTRIBUTES) DeleteFileA(old.c_str());
}

}  // namespace laa
