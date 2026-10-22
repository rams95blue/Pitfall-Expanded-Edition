// XMV -> AVI (xmv.h). The layout follows FFmpeg's demuxer (libavformat/xmv.c):
//
//   header   u32 next packet size, u32 this packet size, u32 max packet size, "xobX", u32 version,
//            u32 width, u32 height, u32 duration (ms), u16 audio tracks, u16, then per track
//            {u16 codec (0x69 Xbox ADPCM, 1 PCM), u16 channels, u32 rate, u16 bits, u16 flags}
//   packets  u32 next packet size, u32 video header (bits 0-22 data size, 23-30 frame count, 31
//            new extradata), u32 (unused), per audio track u32 (bits 0-22 data size); then the video data (minus 4
//            bytes per audio track: the sizes are 4 short each), then each track's audio data.
//            Video data: optional u32 extradata, then frames {u32: bits 0-16 size/4 - 1, 17-31 ms
//            since the previous frame; the frame, its 32-bit words little-endian}.
// WMV2 wants the words big-endian and its 4-byte extradata in the standard bit order. The AVI runs
// at a fixed frame rate (the most common frame step); a frame that comes late leaves an empty
// chunk (the previous picture stays).
#include "xmv.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace xmv {
namespace {
uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

struct Frame {
    uint32_t ms;  // presentation time
    std::vector<uint8_t> data;
    bool key;
};

void Put32(std::vector<uint8_t>& o, uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void Put16(std::vector<uint8_t>& o, uint16_t v) { o.push_back(static_cast<uint8_t>(v)), o.push_back(static_cast<uint8_t>(v >> 8)); }
void Tag(std::vector<uint8_t>& o, const char* t) { o.insert(o.end(), t, t + 4); }
size_t Open(std::vector<uint8_t>& o, const char* tag, const char* list = nullptr) {  // returns the size field's offset
    Tag(o, tag);
    const size_t at = o.size();
    Put32(o, 0);
    if (list) Tag(o, list);
    return at;
}
void Close(std::vector<uint8_t>& o, size_t at) {
    const uint32_t n = static_cast<uint32_t>(o.size() - at - 4);
    std::memcpy(&o[at], &n, 4);
    if (o.size() & 1) o.push_back(0);
}
}  // namespace

bool ToAvi(const std::vector<uint8_t>& d, std::vector<uint8_t>& avi, std::string* err,
           const std::function<std::vector<int16_t>(const uint8_t*, size_t, int)>& adpcm) {
    auto fail = [&](const char* w) {
        if (err) *err = w;
        return false;
    };
    if (d.size() < 36 || std::memcmp(&d[12], "xobX", 4) != 0) return fail("not an XMV movie");
    const uint32_t firstSize = U32(&d[4]);
    const uint32_t width = U32(&d[20]), height = U32(&d[24]);
    const uint16_t tracks = U16(&d[32]);
    size_t p = 36;
    if (p + 12ull * tracks > d.size() || !width || !height || width > 4096 || height > 4096) return fail("bad XMV header");
    uint16_t codec = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    if (tracks) codec = U16(&d[p]), channels = U16(&d[p + 2]), rate = U32(&d[p + 4]), bits = U16(&d[p + 8]);
    p += 12ull * tracks;
    const bool haveAudio = tracks && channels >= 1 && channels <= 2 && rate >= 8000 && rate <= 96000 && (codec == 0x69 || (codec == 1 && bits == 16));

    std::vector<Frame> frames;
    std::vector<int16_t> pcm;
    uint8_t extra[4] = {0, 0, 0, 0};
    bool haveExtra = false;
    uint64_t next = p, nextSize = firstSize >= p ? firstSize - p : 0;
    uint32_t pts = 0;
    while (nextSize && next + nextSize <= d.size()) {
        const uint64_t here = next, size = nextSize;
        if (size < 12ull + 4ull * tracks) break;
        size_t q = static_cast<size_t>(here);
        nextSize = U32(&d[q]);
        const uint32_t vh = U32(&d[q + 4]);
        uint32_t vsize = vh & 0x7FFFFF;
        const uint32_t frameCount = (vh >> 23) & 0xFF;  // the rest of the video data is padding
        const bool newExtra = (vh >> 31) != 0;
        q += 12;  // next packet size, then an 8-byte video header (its second word unused)
        std::vector<uint32_t> asize(tracks);
        for (uint16_t t = 0; t < tracks; ++t, q += 4) asize[t] = U32(&d[q]) & 0x7FFFFF;
        for (uint16_t t = 1; t < tracks; ++t)
            if (!asize[t]) asize[t] = asize[t - 1];
        vsize = vsize >= 4u * tracks ? vsize - 4u * tracks : 0;
        size_t v = q, vend = q + vsize;
        size_t a = vend;
        if (a > d.size()) return fail("XMV packet past the end");
        if (vsize >= 4 && newExtra) {
            const uint32_t x = U32(&d[v]);
            uint32_t w = 0;
            w |= (x & 0x01u) << 15, w |= ((x >> 1) & 1u) << 14, w |= ((x >> 2) & 1u) << 13, w |= ((x >> 3) & 1u) << 12;
            w |= ((x >> 4) & 1u) << 11, w |= ((x >> 5) & 1u) << 10, w |= ((x >> 6) & 7u) << 7;
            if (!haveExtra) extra[0] = static_cast<uint8_t>(w >> 24), extra[1] = static_cast<uint8_t>(w >> 16), extra[2] = static_cast<uint8_t>(w >> 8),
                            extra[3] = static_cast<uint8_t>(w);
            haveExtra = true;
            v += 4;
        }
        for (uint32_t fn = 0; fn < frameCount && v + 4 <= vend; ++fn) {
            const uint32_t fh = U32(&d[v]);
            const uint32_t fsize = (fh & 0x1FFFF) * 4 + 4;
            if (v + 4 + fsize > vend) break;
            pts += fh >> 17;
            Frame f;
            f.ms = pts;
            f.data.resize(fsize);
            for (uint32_t k = 0; k < fsize; k += 4) {  // little-endian words -> WMV2's big-endian
                f.data[k] = d[v + 4 + k + 3], f.data[k + 1] = d[v + 4 + k + 2], f.data[k + 2] = d[v + 4 + k + 1], f.data[k + 3] = d[v + 4 + k];
            }
            f.key = (f.data[0] & 0x80) == 0;
            frames.push_back(std::move(f));
            v += 4 + fsize;
        }
        if (haveAudio && asize[0] && a + asize[0] <= d.size()) {
            if (codec == 0x69) {
                const size_t blk = 36u * channels, n = asize[0] / blk * blk;
                const std::vector<int16_t> s = adpcm(&d[a], n, channels);
                pcm.insert(pcm.end(), s.begin(), s.end());
            } else {
                const int16_t* s = reinterpret_cast<const int16_t*>(&d[a]);
                pcm.insert(pcm.end(), s, s + asize[0] / 2);
            }
        }
        next = here + size;
    }
    if (frames.empty()) return fail("no video frames in the XMV");
    if (!haveExtra) return fail("XMV without WMV2 settings");

    // the frame rate: the most common step between frames
    std::map<uint32_t, int> steps;
    for (size_t i = 1; i < frames.size(); ++i) ++steps[frames[i].ms - frames[i - 1].ms];
    uint32_t step = 33;
    int best = 0;
    for (const auto& s : steps)
        if (s.first && s.second > best) best = s.second, step = s.first;
    // 33 ms -> 30000/1001 is wrong for 30 fps files; take the XMV's whole-number rate when it is one
    const uint32_t fpsNum = step == 33 || step == 34 ? 30 : step == 40 ? 25 : 1000, fpsDen = step == 33 || step == 34 ? 1 : step == 40 ? 1 : step;
    auto slotOf = [&](uint32_t ms) { return static_cast<uint32_t>((static_cast<uint64_t>(ms) * fpsNum + 500ull * fpsDen) / (1000ull * fpsDen)); };
    // each frame its own slot, at its time or right after the previous one (never dropped: the
    // frames after it are coded from it)
    std::vector<uint32_t> slotOfFrame(frames.size());
    const uint32_t first = slotOf(frames.front().ms);
    for (size_t i = 0; i < frames.size(); ++i) {
        uint32_t sl = slotOf(frames[i].ms) - first;
        if (i && sl <= slotOfFrame[i - 1]) sl = slotOfFrame[i - 1] + 1;
        slotOfFrame[i] = sl;
    }
    const uint32_t slots = slotOfFrame.back() + 1;

    // ---- the AVI
    avi.clear();
    avi.reserve(d.size() + pcm.size() * 2 + 1024);
    const size_t riff = Open(avi, "RIFF", "AVI ");
    const size_t hdrl = Open(avi, "LIST", "hdrl");
    {
        const size_t h = Open(avi, "avih");
        Put32(avi, static_cast<uint32_t>(1000000ull * fpsDen / fpsNum));  // us per frame
        Put32(avi, 0), Put32(avi, 0), Put32(avi, 0x10);                     // max bytes/s, padding, AVIF_HASINDEX
        Put32(avi, slots), Put32(avi, 0), Put32(avi, haveAudio ? 2 : 1), Put32(avi, 0);
        Put32(avi, width), Put32(avi, height), Put32(avi, 0), Put32(avi, 0), Put32(avi, 0), Put32(avi, 0);
        Close(avi, h);
    }
    {
        const size_t sl = Open(avi, "LIST", "strl");
        const size_t sh = Open(avi, "strh");
        Tag(avi, "vids"), Tag(avi, "WMV2");
        Put32(avi, 0), Put16(avi, 0), Put16(avi, 0), Put32(avi, 0);
        Put32(avi, fpsDen), Put32(avi, fpsNum), Put32(avi, 0), Put32(avi, slots);  // scale, rate, start, length
        Put32(avi, 0), Put32(avi, 0xFFFFFFFF), Put32(avi, 0);
        Put16(avi, 0), Put16(avi, 0), Put16(avi, static_cast<uint16_t>(width)), Put16(avi, static_cast<uint16_t>(height));
        Close(avi, sh);
        const size_t sf = Open(avi, "strf");
        Put32(avi, 44), Put32(avi, width), Put32(avi, height), Put16(avi, 1), Put16(avi, 24);  // BITMAPINFOHEADER + extradata
        Tag(avi, "WMV2"), Put32(avi, width * height * 3), Put32(avi, 0), Put32(avi, 0), Put32(avi, 0), Put32(avi, 0);
        avi.insert(avi.end(), extra, extra + 4);
        Close(avi, sf);
        Close(avi, sl);
    }
    const uint32_t blockAlign = 2u * channels;
    if (haveAudio) {
        const size_t sl = Open(avi, "LIST", "strl");
        const size_t sh = Open(avi, "strh");
        Tag(avi, "auds"), Put32(avi, 0);
        Put32(avi, 0), Put16(avi, 0), Put16(avi, 0), Put32(avi, 0);
        Put32(avi, blockAlign), Put32(avi, rate * blockAlign), Put32(avi, 0), Put32(avi, static_cast<uint32_t>(pcm.size() / channels));
        Put32(avi, 0), Put32(avi, 0xFFFFFFFF), Put32(avi, blockAlign);
        Put16(avi, 0), Put16(avi, 0), Put16(avi, 0), Put16(avi, 0);
        Close(avi, sh);
        const size_t sf = Open(avi, "strf");
        Put16(avi, 1), Put16(avi, channels), Put32(avi, rate), Put32(avi, rate * blockAlign), Put16(avi, static_cast<uint16_t>(blockAlign)), Put16(avi, 16);
        Put16(avi, 0);
        Close(avi, sf);
        Close(avi, sl);
    }
    Close(avi, hdrl);
    const size_t movi = Open(avi, "LIST", "movi");
    const size_t moviBase = movi + 4;  // idx1 offsets count from the "movi" tag
    struct Idx {
        char id[4];
        uint32_t flags, off, size;
    };
    std::vector<Idx> idx;
    auto chunk = [&](const char* id, const uint8_t* data, size_t n, bool key) {
        Idx e;
        std::memcpy(e.id, id, 4);
        e.flags = key ? 0x10 : 0;
        e.off = static_cast<uint32_t>(avi.size() - moviBase);
        e.size = static_cast<uint32_t>(n);
        idx.push_back(e);
        Tag(avi, id), Put32(avi, static_cast<uint32_t>(n));
        if (n) avi.insert(avi.end(), data, data + n);
        if (avi.size() & 1) avi.push_back(0);
    };
    // interleaved: audio about half a second ahead of the pictures, in chunks of half a second
    const size_t totalAudio = haveAudio ? pcm.size() / channels : 0;
    size_t audioPos = 0, fi = 0;
    for (uint32_t s = 0; s < slots; ++s) {
        if (haveAudio && audioPos < totalAudio) {
            const size_t ahead = std::min(totalAudio, static_cast<size_t>((static_cast<uint64_t>(s) * fpsDen * rate) / fpsNum + rate / 2));
            if (ahead > audioPos && (ahead - audioPos >= rate / 2 || s + 1 == slots)) {
                chunk("01wb", reinterpret_cast<const uint8_t*>(&pcm[audioPos * channels]), (ahead - audioPos) * blockAlign, true);
                audioPos = ahead;
            }
        }
        if (fi < frames.size() && slotOfFrame[fi] == s) {
            chunk("00dc", frames[fi].data.data(), frames[fi].data.size(), frames[fi].key);
            ++fi;
        } else {
            chunk("00dc", nullptr, 0, false);  // nothing new: the previous picture stays
        }
    }
    if (haveAudio && audioPos < totalAudio)
        chunk("01wb", reinterpret_cast<const uint8_t*>(&pcm[audioPos * channels]), (totalAudio - audioPos) * blockAlign, true);
    Close(avi, movi);
    const size_t ix = Open(avi, "idx1");
    for (const Idx& e : idx) Tag(avi, e.id), Put32(avi, e.flags), Put32(avi, e.off), Put32(avi, e.size);
    Close(avi, ix);
    Close(avi, riff);
    return true;
}
}  // namespace xmv
