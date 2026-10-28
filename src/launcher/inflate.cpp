// Streaming raw-deflate decoder (RFC 1951), for zip entries too big to unpack in memory (the Xbox
// prototype's datasets.arc: 323 MB). Input is read from a file in 64 KB blocks; output goes to a
// callback in chunks, with a 32 KB history kept for back-references. Algorithm after zlib's puff.c
// (canonical Huffman decoding by counts), Mark Adler.
#include "inflate.h"

#include <cstring>

namespace inflate {
namespace {

constexpr int kMaxBits = 15;

struct In {
    HANDLE h;
    uint64_t pos, end;
    uint8_t buf[1 << 16];
    size_t n = 0, i = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    bool bad = false;
    int Byte() {
        if (i == n) {
            if (pos >= end) {
                bad = true;
                return 0;
            }
            const uint64_t want = end - pos < sizeof(buf) ? end - pos : sizeof(buf);
            LARGE_INTEGER li;
            li.QuadPart = static_cast<LONGLONG>(pos);
            DWORD got = 0;
            if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN) || !ReadFile(h, buf, static_cast<DWORD>(want), &got, nullptr) || !got) {
                bad = true;
                return 0;
            }
            pos += got, n = got, i = 0;
        }
        return buf[i++];
    }
    int Bits(int need) {
        uint32_t v = bitbuf;
        while (bitcnt < need) {
            v |= static_cast<uint32_t>(Byte()) << bitcnt;
            bitcnt += 8;
        }
        bitbuf = v >> need;
        bitcnt -= need;
        return static_cast<int>(v & ((1u << need) - 1));
    }
};

struct Out {
    const Sink& sink;
    uint8_t win[1 << 16];  // 64 KB ring (>= 32 KB history plus the pending chunk)
    size_t w = 0;          // write position in the ring (total & 0xFFFF)
    uint64_t total = 0, flushed = 0;
    bool stop = false;
    explicit Out(const Sink& s) : sink(s) {}
    void Flush() {
        while (flushed < total && !stop) {
            const size_t a = static_cast<size_t>(flushed & 0xFFFF);
            size_t len = static_cast<size_t>(total - flushed);
            if (a + len > sizeof(win)) len = sizeof(win) - a;
            if (!sink(win + a, len)) stop = true;
            flushed += len;
        }
    }
    void Put(uint8_t b) {
        win[w] = b;
        w = (w + 1) & 0xFFFF;
        ++total;
        if (total - flushed >= 0x8000) Flush();
    }
    bool Copy(size_t dist, size_t len) {
        if (dist > total || dist > 0x8000) return false;
        while (len--) Put(win[(w - dist) & 0xFFFF]);
        return true;
    }
};

struct Huff {
    short count[kMaxBits + 1];
    short symbol[288];
};

int Decode(In& s, const Huff& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= kMaxBits; ++len) {
        code |= s.Bits(1);
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
        if (s.bad) return -1;
    }
    return -10;
}

int Construct(Huff& h, const short* length, int n) {
    for (int len = 0; len <= kMaxBits; ++len) h.count[len] = 0;
    for (int sym = 0; sym < n; ++sym) h.count[length[sym]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= kMaxBits; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    short offs[kMaxBits + 1];
    offs[1] = 0;
    for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = static_cast<short>(offs[len] + h.count[len]);
    for (int sym = 0; sym < n; ++sym)
        if (length[sym] != 0) h.symbol[offs[length[sym]]++] = static_cast<short>(sym);
    return left;
}

int Codes(In& s, Out& o, const Huff& lencode, const Huff& distcode) {
    static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    int symbol;
    do {
        symbol = Decode(s, lencode);
        if (symbol < 0 || s.bad) return -1;
        if (symbol < 256) {
            o.Put(static_cast<uint8_t>(symbol));
        } else if (symbol > 256) {
            symbol -= 257;
            if (symbol >= 29) return -2;
            const int len = lbase[symbol] + s.Bits(lext[symbol]);
            const int ds = Decode(s, distcode);
            if (ds < 0 || ds >= 30) return -3;
            const size_t dist = static_cast<size_t>(dbase[ds] + s.Bits(dext[ds]));
            if (!o.Copy(dist, static_cast<size_t>(len))) return -4;
        }
        if (o.stop) return 1;
    } while (symbol != 256);
    return 0;
}

int Fixed(In& s, Out& o) {
    static Huff lencode, distcode;
    static bool built = false;
    if (!built) {
        short lengths[288];
        int sym = 0;
        for (; sym < 144; ++sym) lengths[sym] = 8;
        for (; sym < 256; ++sym) lengths[sym] = 9;
        for (; sym < 280; ++sym) lengths[sym] = 7;
        for (; sym < 288; ++sym) lengths[sym] = 8;
        Construct(lencode, lengths, 288);
        for (sym = 0; sym < 30; ++sym) lengths[sym] = 5;
        Construct(distcode, lengths, 30);
        built = true;
    }
    return Codes(s, o, lencode, distcode);
}

int Dynamic(In& s, Out& o) {
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    short lengths[320];
    const int nlen = s.Bits(5) + 257, ndist = s.Bits(5) + 1, ncode = s.Bits(4) + 4;
    if (nlen > 286 || ndist > 30) return -3;
    int index = 0;
    for (; index < ncode; ++index) lengths[order[index]] = static_cast<short>(s.Bits(3));
    for (; index < 19; ++index) lengths[order[index]] = 0;
    Huff lencode, distcode;
    if (Construct(lencode, lengths, 19) != 0) return -4;
    index = 0;
    while (index < nlen + ndist) {
        int symbol = Decode(s, lencode);
        if (symbol < 0) return symbol;
        if (symbol < 16) {
            lengths[index++] = static_cast<short>(symbol);
        } else {
            short len = 0;
            if (symbol == 16) {
                if (index == 0) return -5;
                len = lengths[index - 1];
                symbol = 3 + s.Bits(2);
            } else if (symbol == 17) {
                symbol = 3 + s.Bits(3);
            } else {
                symbol = 11 + s.Bits(7);
            }
            if (index + symbol > nlen + ndist) return -6;
            while (symbol--) lengths[index++] = len;
        }
    }
    if (lengths[256] == 0) return -9;
    int err = Construct(lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1])) return -7;
    err = Construct(distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1])) return -8;
    return Codes(s, o, lencode, distcode);
}

int Stored(In& s, Out& o) {
    s.bitbuf = 0, s.bitcnt = 0;
    const int a = s.Byte(), b = s.Byte(), c = s.Byte(), d = s.Byte();
    const unsigned len = static_cast<unsigned>(a | b << 8);
    if ((static_cast<unsigned>(c | d << 8)) != (~len & 0xFFFF)) return -2;
    for (unsigned k = 0; k < len && !s.bad; ++k) {
        o.Put(static_cast<uint8_t>(s.Byte()));
        if (o.stop) return 1;
    }
    return s.bad ? -1 : 0;
}

}  // namespace

bool Stream(HANDLE file, uint64_t offset, uint64_t packed, const Sink& sink) {
    static In s;  // 64 KB buffer: not on the stack
    s.h = file, s.pos = offset, s.end = offset + packed, s.n = s.i = 0, s.bitbuf = 0, s.bitcnt = 0, s.bad = false;
    Out* o = new Out(sink);
    int last, err = 0;
    do {
        last = s.Bits(1);
        const int type = s.Bits(2);
        err = type == 0 ? Stored(s, *o) : type == 1 ? Fixed(s, *o) : type == 2 ? Dynamic(s, *o) : -1;
        if (err != 0 || s.bad) break;
    } while (!last);
    if (err == 0 && !s.bad) o->Flush();
    const bool ok = (err == 0 && !s.bad) || err == 1 || o->stop;
    delete o;
    return ok;
}

}  // namespace inflate
