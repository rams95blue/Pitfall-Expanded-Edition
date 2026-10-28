// Launcher > Installer: makes an installer of the game as it is kept here, for safekeeping or another
// PC. A wizard: what goes in (the game, its upscaled voices and sound effects, the files beside
// it; logs, dumps, exports and backups left out), the other versions archived with it (the Wii disc,
// the Xbox prototype), the look (title, the game's own banner and icon or a picture of one's own),
// and where to write it. The result is a folder:
//     Setup.exe          PTLE Setup.exe (installer/main.cpp) with the game's icon
//     payload\setup.ini  title, version, components (installer/main.cpp reads it)
//     payload\game.zip   the game (Game\ and the files beside it, the manual), Zstandard
//     payload\audio.zip  the upscaled voices and sound effects (the mods' sounds\ and data\Geb\)
//     payload\archive.zip  the other versions, stored as they are
//     payload\banner.png
// The archives are zip64 (any size), entries Zstandard-compressed (method 93: 7-Zip and WinZip read
// them too) unless already compressed (stored).
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../../third_party/zstd/zstd.h"
#include "../ui/menu.h"

namespace builder {
namespace {

std::string g_game;  // Game folder, trailing backslash
std::string g_root;  // the folder above it when the install has files there (Start.exe), else empty

// ---------------------------------------------------------------- what goes where
enum Kind { kGame, kAudio, kRoot, kExport, kDebug, kBackup, kProto, kCount };
const char* kKindName[kCount] = {"The game (Game folder)", "Upscaled voices and sound effects", "Files beside the Game folder (Start.exe, ReadMe)",
                                 "Exports (Game\\export)", "Logs, debug dumps and caches", "Backup copies (*.back, *.bak)",
                                 "Imported Xbox prototype levels (mods\\ports\\proto)"};
const char* kKindHelp[kCount] = {
    "Everything the game and the Expanded Edition need: the exe, data, ptlefix, the launcher, textures, mods and mod packs.",
    "The upscaled sounds imported into mods (mods\\sounds, mods\\data\\Geb and the same in each mod pack). An installer component of its own: "
    "it can be left out at install time.",
    "The original launcher (Start.exe: the PTLE launcher takes its banner and icon from it), ReadMe.txt and the publishers' links. Not needed "
    "to play.",
    "What the launcher's Export writes (music, sounds, textures, models): made again any time from the game.",
    "ptlefix logs and traces, frame / reflection / shadow dumps (*.bmp), mixdump.wav, crash dumps, the dev command file, and the texture "
    "cache (textures\\cache: made again by the game when it needs it).",
    "Copies kept by hand or by tools before a change (*.back, *.bak, *.old). Not used by the game.",
    "The 70 prototype levels (about 330 MB): the launcher imports them again from the Xbox prototype if that is archived.",
};
bool g_take[kCount] = {true, true, true, false, false, false, true};

struct File {
    std::string rel;  // relative to the install root ("Game\\data\\levels.arc", "Start.exe")
    std::string src;
    uint64_t size;
    FILETIME time;
    Kind kind;
};
std::vector<File> g_files;
uint64_t g_kindSize[kCount] = {};
size_t g_kindCount[kCount] = {};

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool Ends(const std::string& s, const char* e) {
    const size_t n = std::strlen(e);
    return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}
bool Exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool Starts(const std::string& s, const char* p) { return s.compare(0, std::strlen(p), p) == 0; }

Kind Classify(const std::string& relGame) {  // a path under Game\ (lower case)
    const std::string r = Lower(relGame);
    const std::string file = r.substr(r.find_last_of('\\') + 1);
    if (Starts(r, "export\\")) return kExport;
    if (Ends(file, ".back") || Ends(file, ".bak") || Ends(file, ".old") || r.find(".back\\") != std::string::npos) return kBackup;
    if (r.find('\\') == std::string::npos) {  // the Game folder itself
        if ((Starts(file, "ptlefix_") && (Ends(file, ".bmp") || Ends(file, ".log") || Ends(file, ".txt") || Ends(file, ".csv"))) ||
            (Starts(file, "ptlefix") && Ends(file, ".log")) || file == "mixdump.wav" || Ends(file, ".dmp") || file == "dump.req")
            return kDebug;
    }
    if (Starts(r, "textures\\cache\\")) return kDebug;
    if (Starts(r, "mods\\ports\\proto\\")) return kProto;
    // upscaled audio: mods\sounds, mods\data\Geb, and the same inside mod packs (mods\packs\<pack>\...)
    std::string m = r;
    if (Starts(m, "mods\\packs\\")) {
        const size_t s = m.find('\\', 11);
        m = s == std::string::npos ? "" : "mods\\" + m.substr(s + 1);
    }
    if (Starts(m, "mods\\sounds\\") || Starts(m, "mods\\data\\geb\\")) return kAudio;
    return kGame;
}

// the Game folder's files, archived as Game\<sub> whatever the folder is called here
void Walk(const std::string& game, const std::string& sub, std::vector<File>& out) {
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA((game + sub + "*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        const std::string n = fd.cFileName;
        if (n == "." || n == "..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            Walk(game, sub + n + "\\", out);
            continue;
        }
        File x;
        x.rel = "Game\\" + sub + n;
        x.src = game + sub + n;
        x.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        x.time = fd.ftLastWriteTime;
        x.kind = Classify(sub + n);
        out.push_back(x);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

// ---------------------------------------------------------------- state
char g_wii[MAX_PATH] = "", g_xbox[MAX_PATH] = "", g_picture[MAX_PATH] = "", g_out[MAX_PATH] = "";
char g_title[128] = "PITFALL: The Lost Expedition - Expanded Edition", g_dirDefault[MAX_PATH] = "C:\\Games\\Pitfall The Lost Expedition";
int g_art = 0;  // 0 the game's own banner, 1 a picture
int g_step = 0;
std::atomic<int> g_running{0};
std::atomic<bool> g_cancel{false}, g_scanned{false};
CRITICAL_SECTION g_cs;
std::string g_status, g_current;
std::atomic<uint64_t> g_done{0}, g_total{0};
std::string g_result;  // the folder written

void Status(const std::string& s) {
    EnterCriticalSection(&g_cs);
    g_status = s;
    LeaveCriticalSection(&g_cs);
}
std::string Size(uint64_t b) {
    char s[32];
    if (b >= (1ull << 30)) std::snprintf(s, sizeof(s), "%.2f GB", b / 1073741824.0);
    else if (b >= (1ull << 20)) std::snprintf(s, sizeof(s), "%.0f MB", b / 1048576.0);
    else std::snprintf(s, sizeof(s), "%.0f KB", b / 1024.0);
    return s;
}

DWORD WINAPI ScanWorker(void*) {
    std::vector<File> files;
    Status("Looking through the game folder...");
    Walk(g_game, "", files);
    if (!g_root.empty()) {  // the files beside the Game folder (not folders: other things may live there)
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA((g_root + "*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                const std::string n = fd.cFileName, l = Lower(n);
                File x;
                x.rel = n, x.src = g_root + n;
                x.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                x.time = fd.ftLastWriteTime;
                // the launcher copy beside the game is the same as Game\'s; backups as backups
                x.kind = l == "ptle launcher.exe" ? kBackup : (Ends(l, ".back") || Ends(l, ".bak")) ? kBackup : kRoot;
                files.push_back(x);
            } while (FindNextFileA(f, &fd));
            FindClose(f);
        }
    }
    EnterCriticalSection(&g_cs);
    g_files = std::move(files);
    std::fill(std::begin(g_kindSize), std::end(g_kindSize), 0);
    std::fill(std::begin(g_kindCount), std::end(g_kindCount), 0);
    for (const File& x : g_files) g_kindSize[x.kind] += x.size, ++g_kindCount[x.kind];
    LeaveCriticalSection(&g_cs);
    Status("");
    g_scanned = true;
    g_running = 0;
    return 0;
}

// ---------------------------------------------------------------- zip64 writer
uint32_t g_crcTable[256];
void CrcInit() {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crcTable[i] = c;
    }
}
uint32_t Crc(uint32_t c, const uint8_t* p, size_t n) {
    c = ~c;
    while (n--) c = g_crcTable[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}

struct Zip {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t pos = 0;
    struct Ent {
        std::string name;
        uint64_t off, usize, csize;
        uint32_t crc;
        uint16_t method, time, date;
    };
    std::vector<Ent> ents;
    std::vector<uint8_t> buf;
    bool Open(const std::string& path) {
        h = CreateFileA(path.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        pos = 0;
        return h != INVALID_HANDLE_VALUE;
    }
    bool Put(const void* p, size_t n) {
        DWORD w = 0;
        if (!WriteFile(h, p, static_cast<DWORD>(n), &w, nullptr) || w != n) return false;
        pos += n;
        return true;
    }
    template <class T>
    void Le(std::vector<uint8_t>& o, T v) {
        for (size_t k = 0; k < sizeof(T); ++k) o.push_back(static_cast<uint8_t>(static_cast<uint64_t>(v) >> (8 * k)));
    }
    std::vector<uint8_t> Local(const Ent& e) {
        std::vector<uint8_t> o;
        Le<uint32_t>(o, 0x04034B50), Le<uint16_t>(o, 45), Le<uint16_t>(o, 0), Le<uint16_t>(o, e.method), Le<uint16_t>(o, e.time),
            Le<uint16_t>(o, e.date), Le<uint32_t>(o, e.crc), Le<uint32_t>(o, 0xFFFFFFFF), Le<uint32_t>(o, 0xFFFFFFFF),
            Le<uint16_t>(o, static_cast<uint16_t>(e.name.size())), Le<uint16_t>(o, 20);
        o.insert(o.end(), e.name.begin(), e.name.end());
        Le<uint16_t>(o, 1), Le<uint16_t>(o, 16), Le<uint64_t>(o, e.usize), Le<uint64_t>(o, e.csize);
        return o;
    }
    // one file: stored, or Zstandard at `level`; `progress` counts the bytes read
    bool Add(const File& f, const std::string& name, bool compress, int level, std::string& err) {
        HANDLE in = CreateFileA(f.src.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (in == INVALID_HANDLE_VALUE) {
            err = "can't read " + f.src;
            return false;
        }
        Ent e;
        e.name = name;
        for (char& c : e.name) c = c == '\\' ? '/' : c;
        e.off = pos, e.usize = f.size, e.csize = 0, e.crc = 0, e.method = compress ? 93 : 0;
        FILETIME lt;
        WORD d = 0, t = 0;
        FileTimeToLocalFileTime(&f.time, &lt);
        FileTimeToDosDateTime(&lt, &d, &t);
        e.date = d, e.time = t;
        std::vector<uint8_t> head = Local(e);
        if (!Put(head.data(), head.size())) {
            CloseHandle(in);
            err = "can't write the archive (disk full?)";
            return false;
        }
        std::vector<uint8_t> ib(1 << 20), ob(ZSTD_CStreamOutSize());
        ZSTD_CCtx* z = compress ? ZSTD_createCCtx() : nullptr;
        if (z) ZSTD_CCtx_setParameter(z, ZSTD_c_compressionLevel, level);
        bool ok = true;
        uint64_t read = 0;
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(in, ib.data(), static_cast<DWORD>(ib.size()), &got, nullptr)) {
                ok = false, err = "can't read " + f.src;
                break;
            }
            read += got;
            g_done += got;
            e.crc = Crc(e.crc, ib.data(), got);
            const bool last = got == 0;
            if (!z) {
                if (got && !Put(ib.data(), got)) ok = false, err = "can't write the archive (disk full?)";
                e.csize += got;
            } else {
                ZSTD_inBuffer zi = {ib.data(), got, 0};
                for (;;) {
                    ZSTD_outBuffer zo = {ob.data(), ob.size(), 0};
                    const size_t r = ZSTD_compressStream2(z, &zo, &zi, last ? ZSTD_e_end : ZSTD_e_continue);
                    if (ZSTD_isError(r)) {
                        ok = false, err = std::string("compression: ") + ZSTD_getErrorName(r);
                        break;
                    }
                    if (zo.pos && !Put(ob.data(), zo.pos)) {
                        ok = false, err = "can't write the archive (disk full?)";
                        break;
                    }
                    e.csize += zo.pos;
                    if (last ? r == 0 : zi.pos == zi.size) break;
                }
            }
            if (!ok || last || g_cancel) break;
        }
        if (z) ZSTD_freeCCtx(z);
        CloseHandle(in);
        if (g_cancel) ok = false, err = "cancelled";
        if (!ok) return false;
        e.usize = read;
        // the sizes and CRC into the local header (written with placeholders)
        head = Local(e);
        LARGE_INTEGER at, back;
        at.QuadPart = static_cast<LONGLONG>(e.off);
        back.QuadPart = static_cast<LONGLONG>(pos);
        DWORD w = 0;
        if (!SetFilePointerEx(h, at, nullptr, FILE_BEGIN) || !WriteFile(h, head.data(), static_cast<DWORD>(head.size()), &w, nullptr) ||
            !SetFilePointerEx(h, back, nullptr, FILE_BEGIN)) {
            err = "can't write the archive";
            return false;
        }
        ents.push_back(e);
        return true;
    }
    bool Close() {
        std::vector<uint8_t> cd;
        for (const Ent& e : ents) {
            Le<uint32_t>(cd, 0x02014B50), Le<uint16_t>(cd, 45), Le<uint16_t>(cd, 45), Le<uint16_t>(cd, 0), Le<uint16_t>(cd, e.method),
                Le<uint16_t>(cd, e.time), Le<uint16_t>(cd, e.date), Le<uint32_t>(cd, e.crc), Le<uint32_t>(cd, 0xFFFFFFFF), Le<uint32_t>(cd, 0xFFFFFFFF),
                Le<uint16_t>(cd, static_cast<uint16_t>(e.name.size())), Le<uint16_t>(cd, 28), Le<uint16_t>(cd, 0), Le<uint16_t>(cd, 0),
                Le<uint16_t>(cd, 0), Le<uint32_t>(cd, 0), Le<uint32_t>(cd, 0xFFFFFFFF);
            cd.insert(cd.end(), e.name.begin(), e.name.end());
            Le<uint16_t>(cd, 1), Le<uint16_t>(cd, 24), Le<uint64_t>(cd, e.usize), Le<uint64_t>(cd, e.csize), Le<uint64_t>(cd, e.off);
        }
        const uint64_t cdOff = pos;
        bool ok = Put(cd.data(), cd.size());
        std::vector<uint8_t> t;
        const uint64_t z64 = pos;
        Le<uint32_t>(t, 0x06064B50), Le<uint64_t>(t, 44), Le<uint16_t>(t, 45), Le<uint16_t>(t, 45), Le<uint32_t>(t, 0), Le<uint32_t>(t, 0),
            Le<uint64_t>(t, ents.size()), Le<uint64_t>(t, ents.size()), Le<uint64_t>(t, cd.size()), Le<uint64_t>(t, cdOff);
        Le<uint32_t>(t, 0x07064B50), Le<uint32_t>(t, 0), Le<uint64_t>(t, z64), Le<uint32_t>(t, 1);
        Le<uint32_t>(t, 0x06054B50), Le<uint16_t>(t, 0), Le<uint16_t>(t, 0), Le<uint16_t>(t, 0xFFFF), Le<uint16_t>(t, 0xFFFF),
            Le<uint32_t>(t, 0xFFFFFFFF), Le<uint32_t>(t, 0xFFFFFFFF), Le<uint16_t>(t, 0);
        ok = ok && Put(t.data(), t.size());
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
        return ok;
    }
};

bool Compressible(const std::string& name) {
    const std::string l = Lower(name);
    for (const char* e : {".zip", ".7z", ".rar", ".rvz", ".wbfs", ".gcz", ".png", ".jpg", ".jpeg", ".mp4", ".mkv", ".webm", ".ogg", ".mp3", ".flac", ".pdf", ".cab"})
        if (Ends(l, e)) return false;
    return true;
}

// ---------------------------------------------------------------- art
// the original launcher's banner (Start.exe, bitmap 130) as a PNG
bool BannerFromStart(const std::string& start, const std::string& png) {
    HMODULE m = LoadLibraryExA(start.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    if (!m) return false;
    HBITMAP bmp = static_cast<HBITMAP>(LoadImageA(m, MAKEINTRESOURCEA(130), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
    FreeLibrary(m);
    if (!bmp) return false;
    bool ok = false;
    IWICImagingFactory* f = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(&f)))) {
        IWICBitmap* wb = nullptr;
        if (SUCCEEDED(f->CreateBitmapFromHBITMAP(bmp, nullptr, WICBitmapIgnoreAlpha, &wb))) {
            IWICStream* st = nullptr;
            IWICBitmapEncoder* enc = nullptr;
            IWICBitmapFrameEncode* fr = nullptr;
            wchar_t w[MAX_PATH];
            MultiByteToWideChar(CP_ACP, 0, png.c_str(), -1, w, MAX_PATH);
            UINT bw = 0, bh = 0;
            wb->GetSize(&bw, &bh);
            WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
            if (SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(w, GENERIC_WRITE)) &&
                SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(bw, bh)) &&
                SUCCEEDED(fr->SetPixelFormat(&fmt)) && SUCCEEDED(fr->WriteSource(wb, nullptr)) && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit()))
                ok = true;
            if (fr) fr->Release();
            if (enc) enc->Release();
            if (st) st->Release();
            wb->Release();
        }
        f->Release();
    }
    DeleteObject(bmp);
    return ok;
}

// the setup's icon: Start.exe's icon group (the game's icon) written over PTLE Setup's own
#pragma pack(push, 2)
struct GrpEntry {
    BYTE w, h, colors, reserved;
    WORD planes, bits;
    DWORD bytes;
    WORD id;
};
#pragma pack(pop)
BOOL CALLBACK FirstName(HMODULE, LPCSTR, LPSTR name, LONG_PTR out) {
    *reinterpret_cast<LPSTR*>(out) = IS_INTRESOURCE(name) ? name : nullptr;
    return IS_INTRESOURCE(name) ? FALSE : TRUE;
}
bool IconFromStart(const std::string& start, const std::string& exe) {
    HMODULE m = LoadLibraryExA(start.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    if (!m) return false;
    LPSTR grpName = nullptr;
    EnumResourceNamesA(m, RT_GROUP_ICON, FirstName, reinterpret_cast<LONG_PTR>(&grpName));
    HRSRC r = grpName ? FindResourceA(m, grpName, RT_GROUP_ICON) : nullptr;
    bool ok = false;
    if (r) {
        const BYTE* g = static_cast<const BYTE*>(LockResource(LoadResource(m, r)));
        const DWORD gsize = SizeofResource(m, r);
        const WORD n = *reinterpret_cast<const WORD*>(g + 4);
        if (gsize >= 6 + n * sizeof(GrpEntry)) {
            std::vector<BYTE> grp(g, g + 6 + n * sizeof(GrpEntry));
            HANDLE u = BeginUpdateResourceA(exe.c_str(), FALSE);
            if (u) {
                const WORD lang = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
                for (WORD i = 0; i < n; ++i) {
                    GrpEntry* e = reinterpret_cast<GrpEntry*>(&grp[6 + i * sizeof(GrpEntry)]);
                    HRSRC ir = FindResourceA(m, MAKEINTRESOURCEA(e->id), RT_ICON);
                    if (!ir) continue;
                    const WORD newId = static_cast<WORD>(100 + i);
                    UpdateResourceA(u, RT_ICON, MAKEINTRESOURCEA(newId), lang, LockResource(LoadResource(m, ir)), SizeofResource(m, ir));
                    e->id = newId;
                }
                UpdateResourceA(u, RT_GROUP_ICON, MAKEINTRESOURCEA(1), lang, grp.data(), static_cast<DWORD>(grp.size()));
                ok = EndUpdateResourceA(u, FALSE) != FALSE;
            }
        }
    }
    FreeLibrary(m);
    return ok;
}

// ---------------------------------------------------------------- build
DWORD WINAPI BuildWorker(void*) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CrcInit();
    std::string out = g_out;
    if (!out.empty() && out.back() != '\\') out += '\\';
    const std::string pay = out + "payload\\";
    CreateDirectoryA(out.substr(0, out.size() - 1).c_str(), nullptr);
    CreateDirectoryA(pay.substr(0, pay.size() - 1).c_str(), nullptr);
    std::string err;
    // the setup exe (next to the launcher)
    const std::string setupSrc = Exists(g_game + "PTLE Setup.exe") ? g_game + "PTLE Setup.exe" : (!g_root.empty() && Exists(g_root + "PTLE Setup.exe") ? g_root + "PTLE Setup.exe" : "");
    if (setupSrc.empty()) err = "PTLE Setup.exe is not next to the launcher (it comes with the Expanded Edition's zip)";
    const std::string start = !g_root.empty() && Exists(g_root + "Start.exe") ? g_root + "Start.exe" : "";
    // the components
    std::vector<const File*> game, audio;
    uint64_t total = 0;
    for (const File& f : g_files) {
        if (!g_take[f.kind]) continue;
        (f.kind == kAudio ? audio : game).push_back(&f);
        total += f.size;
    }
    std::string manual;
    if (Exists(g_game + "Expanded Edition Manual.pdf")) manual = g_game + "Expanded Edition Manual.pdf";
    else if (!g_root.empty() && Exists(g_root + "Expanded Edition Manual.pdf")) manual = g_root + "Expanded Edition Manual.pdf";
    std::vector<File> extra;  // the manual, at the install folder's root
    if (!manual.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (GetFileAttributesExA(manual.c_str(), GetFileExInfoStandard, &a)) {
            File m;
            m.rel = "Expanded Edition Manual.pdf", m.src = manual, m.size = (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
            m.time = a.ftLastWriteTime, m.kind = kRoot;
            extra.push_back(m);
            total += m.size;
        }
    }
    std::vector<File> archive;
    for (const char* p : {g_wii, g_xbox}) {
        if (!*p) continue;
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!GetFileAttributesExA(p, GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            err = std::string(p) + ": not a file";
            continue;
        }
        File x;
        x.src = p;
        x.rel = std::string(p).substr(std::string(p).find_last_of("\\/") + 1);
        x.size = (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
        x.time = a.ftLastWriteTime, x.kind = kRoot;
        archive.push_back(x);
        total += x.size;
    }
    g_total = total;
    g_done = 0;
    uint64_t gameSize = 0, audioSize = 0, archSize = 0;
    auto write = [&](const char* zipName, const std::vector<const File*>& files, uint64_t& size, const char* what) {
        if (!err.empty() || files.empty()) return;
        Zip z;
        if (!z.Open(pay + zipName)) {
            err = std::string("can't write ") + pay + zipName;
            return;
        }
        for (size_t i = 0; i < files.size() && err.empty(); ++i) {
            const File& f = *files[i];
            EnterCriticalSection(&g_cs);
            g_current = std::string(what) + ": " + f.rel;
            LeaveCriticalSection(&g_cs);
            z.Add(f, f.rel, Compressible(f.rel) && f.size > 0, 6, err);
            size += f.size;
        }
        if (!z.Close() && err.empty()) err = std::string("can't finish ") + zipName;
    };
    if (err.empty()) {
        Status("Writing the game...");
        std::vector<const File*> g2 = game;
        for (const File& m : extra) g2.push_back(&m);
        write("game.zip", g2, gameSize, "The game");
        Status("Writing the upscaled audio...");
        write("audio.zip", audio, audioSize, "Upscaled audio");
        std::vector<const File*> a2;
        for (const File& a : archive) a2.push_back(&a);
        Status("Archiving the other versions...");
        write("archive.zip", a2, archSize, "Other versions");
    }
    // art, the setup exe, setup.ini
    if (err.empty()) {
        Status("The installer's look...");
        DeleteFileA((pay + "banner.png").c_str());
        if (g_art == 1 && *g_picture) {
            const std::string pic = g_picture, ext = Lower(pic.substr(pic.find_last_of('.') == std::string::npos ? pic.size() : pic.find_last_of('.')));
            CopyFileA(g_picture, (pay + "banner" + (ext == ".jpeg" ? ".jpg" : ext)).c_str(), FALSE);
        } else if (!start.empty()) {
            BannerFromStart(start, pay + "banner.png");
        }
        if (!CopyFileA(setupSrc.c_str(), (out + "Setup.exe").c_str(), FALSE)) err = "can't write Setup.exe";
        else if (!start.empty()) IconFromStart(start, out + "Setup.exe");
    }
    if (err.empty()) {
        std::string ini = "[setup]\r\ntitle=" + std::string(g_title) + "\r\nversion=" PTLEFIX_VERSION "\r\ndefault_dir=" + g_dirDefault + "\r\n";
        // the welcome page says what this installer holds
        std::string welcome = "This installs the game as it was kept: the PC version with the Expanded Edition and its mods and settings";
        if (audioSize) welcome += ", its upscaled voices and sound effects";
        if (archSize) {
            const bool wii = *g_wii != 0, xbox = *g_xbox != 0;
            welcome += std::string(", and an archive of the ") + (wii && xbox ? "Wii and Xbox versions (Pitfall: The Big Adventure and the November 2003 prototype)"
                                                                     : wii ? "Wii version (Pitfall: The Big Adventure)" : "November 2003 Xbox prototype");
        }
        welcome += ".";
        if (!manual.empty()) welcome += " The manual (Expanded Edition Manual.pdf) explains what the Expanded Edition adds and how to use it.";
        ini += "welcome=" + welcome + "\r\n";
        int c = 1;
        auto comp = [&](const char* name, const char* desc, const char* zip, const char* target, uint64_t size, bool required) {
            char b[2048];
            std::snprintf(b, sizeof(b), "\r\n[c%d]\r\nname=%s\r\ndesc=%s\r\narchive=%s\r\ntarget=%s\r\nsize=%llu\r\nrequired=%d\r\ndefault=1\r\n", c++, name, desc, zip,
                          target, static_cast<unsigned long long>(size), required ? 1 : 0);
            ini += b;
        };
        comp("The game with the Expanded Edition", "PITFALL: The Lost Expedition (PC), the Expanded Edition and every mod and setting as they were kept.",
             "game.zip", "", gameSize + (extra.empty() ? 0 : extra[0].size), true);
        if (audioSize) comp("Upscaled voices and sound effects", "The game's voices and sound effects in higher quality (played in place of the originals).", "audio.zip", "", audioSize, false);
        if (archSize) {
            std::string names;
            for (const File& a : archive) names += (names.empty() ? "" : ", ") + a.rel;
            const std::string d = "The other versions kept as they are, in Archive: " + names + ".";
            const bool wii = *g_wii != 0, xbox = *g_xbox != 0;
            comp(wii && xbox ? "Archive of the Wii and Xbox versions" : wii ? "Archive of the Wii version" : "Archive of the Xbox prototype", d.c_str(),
                 "archive.zip", "Archive", archSize, false);
        }
        HANDLE f = CreateFileA((pay + "setup.ini").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD w = 0;
        if (f == INVALID_HANDLE_VALUE || !WriteFile(f, ini.data(), static_cast<DWORD>(ini.size()), &w, nullptr)) err = "can't write setup.ini";
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
    // a component left out this time: its old archive goes, so setup.ini and the folder agree
    if (err.empty()) {
        if (!audioSize) DeleteFileA((pay + "audio.zip").c_str());
        if (!archSize) DeleteFileA((pay + "archive.zip").c_str());
    }
    EnterCriticalSection(&g_cs);
    g_status = err.empty() ? "Done: the installer is in " + out + " (Setup.exe and the payload folder; copy them together)." : "Stopped: " + err;
    g_result = err.empty() ? out : "";
    g_current.clear();
    LeaveCriticalSection(&g_cs);
    g_running = 0;
    CoUninitialize();
    return 0;
}

bool PickFile(char* buf, const char* filter, const char* title) {
    OPENFILENAMEA of = {};
    of.lStructSize = sizeof(of);
    of.lpstrFilter = filter;
    of.lpstrFile = buf;
    of.nMaxFile = MAX_PATH;
    of.lpstrTitle = title;
    of.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&of) != FALSE;
}
bool PickFolder(char* buf, const char* title) {
    BROWSEINFOA bi = {};
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE id = SHBrowseForFolderA(&bi);
    if (!id) return false;
    const bool ok = SHGetPathFromIDListA(id, buf) != FALSE;
    CoTaskMemFree(id);
    return ok;
}

void Start(LPTHREAD_START_ROUTINE fn) {
    g_cancel = false;
    g_running = 1;
    if (HANDLE t = CreateThread(nullptr, 0, fn, nullptr, 0, nullptr)) CloseHandle(t);
    else g_running = 0;
}

}  // namespace

void SetGameDir(const std::string& dir) {
    static bool init = false;
    if (!init) InitializeCriticalSection(&g_cs), init = true;
    g_game = dir;
    // the install's root: the folder above Game when the game sits in a Game folder with Start.exe beside it
    const std::string up = g_game.size() > 5 && _stricmp(g_game.substr(g_game.size() - 5).c_str(), "Game\\") == 0 ? g_game.substr(0, g_game.size() - 5) : "";
    g_root = !up.empty() && (Exists(up + "Start.exe") || Exists(up + "Start.orig.exe") || Exists(up + "ReadMe.txt")) ? up : "";
    if (!*g_out) {
        const std::string base = g_root.empty() ? g_game : g_root;
        const std::string parent = base.substr(0, base.find_last_of('\\', base.size() - 2) + 1);
        std::snprintf(g_out, sizeof(g_out), "%sPitfall Expanded Edition Setup", parent.c_str());
    }
}

void Tab() {
    const float s = ImGui::GetFontSize() / 15.0f;
    static const char* steps[] = {"1. What goes in", "2. Other versions", "3. Look", "4. Build"};
    for (int i = 0; i < 4; ++i) {
        if (i) ImGui::SameLine();
        const bool cur = g_step == i;
        if (cur) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        ImGui::BeginDisabled(g_running);
        if (ImGui::Button(steps[i])) g_step = i;
        ImGui::EndDisabled();
        if (cur) ImGui::PopStyleColor();
    }
    ImGui::Separator();
    ImGui::TextWrapped("Makes an installer of the game as it is kept here (the game with the Expanded Edition, your mods and settings, "
                       "the upscaled audio) with the Wii and Xbox versions archived beside it: a Setup.exe and a payload folder.");
    ImGui::Spacing();
    if (g_step == 0) {
        ImGui::Text("Game folder: %s", g_game.c_str());
        if (!g_root.empty()) ImGui::Text("Beside it: %s", g_root.c_str());
        ImGui::TextDisabled("Only the Game folder is needed to play: the exe reads everything from there.");
        if (!g_scanned) {
            if (!g_running && ImGui::Button("Look through the game folder")) Start(ScanWorker);
        } else {
            uint64_t take = 0;
            if (ImGui::BeginTable("kinds", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Include", ImGuiTableColumnFlags_WidthStretch, 4.0f);
                ImGui::TableSetupColumn("Files", ImGuiTableColumnFlags_WidthStretch, 0.8f);
                ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableHeadersRow();
                for (int k = 0; k < kCount; ++k) {
                    if (!g_kindCount[k] && k != kGame) continue;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushID(k);
                    ImGui::BeginDisabled(k == kGame);
                    ImGui::Checkbox(kKindName[k], &g_take[k]);
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", kKindHelp[k]);
                    ImGui::PopID();
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", static_cast<unsigned>(g_kindCount[k]));
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(Size(g_kindSize[k]).c_str());
                    if (g_take[k]) take += g_kindSize[k];
                }
                ImGui::EndTable();
            }
            ImGui::Text("Going in: %s (before compression). Hover a line for what it holds.", Size(take).c_str());
            if (ImGui::Button("Look again")) g_scanned = false;
            ImGui::SameLine();
            if (ImGui::Button("Next")) g_step = 1;
        }
    } else if (g_step == 1) {
        ImGui::TextWrapped("Kept as they are in the installer's Archive folder (the launcher imports from them: Mods > From the Wii version / "
                           "From the Xbox prototype). Leave a line empty to leave that version out.");
        ImGui::Text("Wii: Pitfall: The Big Adventure (disc image, .rvz / .iso / .wbfs)");
        ImGui::SetNextItemWidth(-110 * s);
        ImGui::InputText("##wii", g_wii, sizeof(g_wii));
        ImGui::SameLine();
        if (ImGui::Button("Browse...##wii")) PickFile(g_wii, "Wii disc (*.rvz, *.iso, *.wbfs)\0*.rvz;*.iso;*.wbfs\0All files\0*.*\0", "The Wii disc image");
        ImGui::Text("Xbox prototype, November 2003 (proto.zip)");
        ImGui::SetNextItemWidth(-110 * s);
        ImGui::InputText("##xbox", g_xbox, sizeof(g_xbox));
        ImGui::SameLine();
        if (ImGui::Button("Browse...##xbox")) PickFile(g_xbox, "Xbox prototype (*.zip)\0*.zip\0All files\0*.*\0", "The Xbox prototype's zip");
        for (const char* p : {g_wii, g_xbox})
            if (*p && !Exists(p)) ImGui::TextColored(ImVec4(1, 0.45f, 0.3f, 1), "Not found: %s", p);
        if (ImGui::Button("Next")) g_step = 2;
    } else if (g_step == 2) {
        ImGui::Text("Title");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##title", g_title, sizeof(g_title));
        ImGui::Text("Installs into (suggested)");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##dirdef", g_dirDefault, sizeof(g_dirDefault));
        ImGui::Text("Banner");
        ImGui::RadioButton("The game's own (the original launcher's, from Start.exe)", &g_art, 0);
        ImGui::RadioButton("A picture of my own (PNG, JPG or BMP; about 3:1 looks best)", &g_art, 1);
        if (g_art == 1) {
            ImGui::SetNextItemWidth(-110 * s);
            ImGui::InputText("##pic", g_picture, sizeof(g_picture));
            ImGui::SameLine();
            if (ImGui::Button("Browse...##pic")) PickFile(g_picture, "Pictures (*.png, *.jpg, *.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0", "The installer's banner");
        }
        ImGui::TextDisabled("The installer's icon is the game's own (Start.exe's). The manual (Expanded Edition Manual.pdf) goes in when it is in the Game folder.");
        if (g_root.empty()) ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "No Start.exe beside the Game folder: the installer shows the title only.");
        if (ImGui::Button("Next")) g_step = 3;
    } else {
        ImGui::Text("Write the installer to");
        ImGui::SetNextItemWidth(-110 * s);
        ImGui::InputText("##out", g_out, sizeof(g_out));
        ImGui::SameLine();
        if (ImGui::Button("Browse...##out")) PickFolder(g_out, "Where to write the installer");
        ImGui::TextDisabled("Not inside the game folder. Needs about the size of what goes in (the game compresses a little).");
        if (!g_scanned) ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "Step 1 first: look through the game folder.");
        ImGui::BeginDisabled(g_running || !g_scanned);
        if (ImGui::Button("Build the installer", ImVec2(220 * s, 0))) {
            g_result.clear();
            Start(BuildWorker);
        }
        ImGui::EndDisabled();
        if (g_running) {
            ImGui::SameLine();
            if (ImGui::Button("Stop")) g_cancel = true;
        }
        const uint64_t tot = g_total, done = g_done;
        if (g_running || done) ImGui::ProgressBar(tot ? static_cast<float>(static_cast<double>(done) / tot) : 0.0f, ImVec2(-1, 0), (Size(done) + " / " + Size(tot)).c_str());
        if (!g_result.empty() && !g_running && ImGui::Button("Open the folder")) ShellExecuteA(nullptr, "open", g_result.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    EnterCriticalSection(&g_cs);
    const std::string st = g_status, cur = g_current;
    LeaveCriticalSection(&g_cs);
    if (!st.empty()) ImGui::TextWrapped("%s", st.c_str());
    if (g_running && !cur.empty()) ImGui::TextDisabled("%s", cur.c_str());
}

// command line "--make-installer <out folder> [--wii <file>] [--xbox <file>]": everything default (tests)
int MakeBlocking(const std::string& out, const std::string& wii, const std::string& xbox) {
    lstrcpynA(g_out, out.c_str(), MAX_PATH);
    lstrcpynA(g_wii, wii.c_str(), MAX_PATH);
    lstrcpynA(g_xbox, xbox.c_str(), MAX_PATH);
    g_running = 1;
    ScanWorker(nullptr);
    g_running = 1;
    BuildWorker(nullptr);
    return g_result.empty() ? 1 : 0;
}

}  // namespace builder
