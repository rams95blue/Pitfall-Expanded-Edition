// Offline checks of the mixer's resampler (src/qol/resample.h) and reverb (src/qol/reverb.h).
//   g++ -O2 -std=c++17 -I../../src tools/audio/audiotest.cpp -o audiotest && ./audiotest [out.wav dir]
// Prints: the resampler's pass band and image rejection against the old Catmull-Rom cubic, each
// environment's measured RT60 and loudness against the old Freeverb send (for calibrating the wet
// levels in dsmix.cpp), the tail's stability, and the cost per sample.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "qol/resample.h"
#include "qol/reverb.h"

constexpr int kRate = 48000;
constexpr double kPi = 3.14159265358979323846;

// ---- old reverb (dsmix.cpp up to 0.26.1), for loudness matching
struct Comb {
    std::vector<float> b; size_t i = 0; float store = 0;
    float Run(float in, float fb, float damp) { const float out = b[i]; store = out * (1 - damp) + store * damp; b[i] = in + store * fb; if (++i >= b.size()) i = 0; return out; }
};
struct Allpass {
    std::vector<float> b; size_t i = 0;
    float Run(float in) { const float bo = b[i]; const float out = -in + bo; b[i] = in + bo * 0.5f; if (++i >= b.size()) i = 0; return out; }
};
struct OldReverb {
    Comb cl[8], cr[8]; Allpass al[4], ar[4];
    void Init() {
        static const int kComb[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
        static const int kAll[4] = {556, 441, 341, 225};
        const double s = kRate / 44100.0;
        for (int k = 0; k < 8; ++k) cl[k].b.assign(size_t(kComb[k] * s), 0.0f), cr[k].b.assign(size_t((kComb[k] + 23) * s), 0.0f);
        for (int k = 0; k < 4; ++k) al[k].b.assign(size_t(kAll[k] * s), 0.0f), ar[k].b.assign(size_t((kAll[k] + 23) * s), 0.0f);
    }
    void Run(float in, float fb, float damp, float& ol, float& orr) {
        const float x = in * 0.015f; float l = 0, r = 0;
        for (int k = 0; k < 8; ++k) l += cl[k].Run(x, fb, damp), r += cr[k].Run(x, fb, damp);
        for (int k = 0; k < 4; ++k) l = al[k].Run(l), r = ar[k].Run(r);
        ol = l, orr = r;
    }
};
struct OldEnv { const char* name; float room, damp, wet; };
const OldEnv kOld[] = {{"None", 0, .5f, 0}, {"Jungle", .5f, .7f, .1f}, {"Village", .4f, .6f, .07f}, {"Room", .55f, .45f, .14f}, {"Temple", .78f, .35f, .2f},
                       {"Cave", .88f, .3f, .26f}, {"Ice cave", .9f, .12f, .28f}, {"Canyon", .72f, .5f, .16f}, {"Underwater", .82f, .9f, .35f}};
// ---- new environments: keep in step with kEnvs in dsmix.cpp (wet excluded: that is what is calibrated)
struct NewEnv { const char* name; float rt60, hf, preMs, size, early; };
const NewEnv kNew[] = {{"None", .3f, .5f, 0, 1, 0},          {"Jungle", 1.1f, .35f, 18, 1.4f, .2f},  {"Village", .9f, .5f, 12, 1, .35f},
                       {"Room", .6f, .6f, 5, .5f, .55f},     {"Temple", 2.4f, .55f, 22, 1.6f, .45f}, {"Cave", 3, .45f, 28, 1.9f, .5f},
                       {"Ice cave", 3.6f, .85f, 26, 1.8f, .55f}, {"Canyon", 2.2f, .5f, 70, 2.4f, .7f}, {"Underwater", 1.4f, .15f, 6, .8f, .2f}};

void WriteWav(const std::string& path, const std::vector<float>& st) {
    FILE* f = std::fopen(path.c_str(), "wb"); if (!f) return;
    std::vector<int16_t> s(st.size());
    for (size_t i = 0; i < st.size(); ++i) s[i] = int16_t(std::lround(std::max(-1.0f, std::min(1.0f, st[i])) * 32767));
    const uint32_t bytes = uint32_t(s.size() * 2), riff = 36 + bytes, fl = 16, rate = kRate, avg = kRate * 4; const uint16_t tag = 1, ch = 2, al = 4, bits = 16;
    std::fwrite("RIFF", 1, 4, f), std::fwrite(&riff, 4, 1, f), std::fwrite("WAVEfmt ", 1, 8, f), std::fwrite(&fl, 4, 1, f), std::fwrite(&tag, 2, 1, f), std::fwrite(&ch, 2, 1, f);
    std::fwrite(&rate, 4, 1, f), std::fwrite(&avg, 4, 1, f), std::fwrite(&al, 2, 1, f), std::fwrite(&bits, 2, 1, f), std::fwrite("data", 1, 4, f), std::fwrite(&bytes, 4, 1, f);
    std::fwrite(s.data(), 2, s.size(), f); std::fclose(f);
}

// magnitude of frequency f in x (Goertzel-like correlation over the middle, Hann window)
double Mag(const std::vector<float>& x, double f, int rate) {
    double re = 0, im = 0, w = 0; const size_t n = x.size();
    for (size_t i = n / 4; i < n * 3 / 4; ++i) { const double h = 0.5 - 0.5 * std::cos(2 * kPi * (i - n / 4) / (n / 2)); re += x[i] * h * std::cos(2 * kPi * f * i / rate); im += x[i] * h * std::sin(2 * kPi * f * i / rate); w += h; }
    return 2 * std::sqrt(re * re + im * im) / w;
}

std::vector<float> Upsample(const std::vector<float>& src, int rin, bool sinc, const resample::Table& t) {
    const double step = double(rin) / kRate; std::vector<float> out; float c[resample::kTaps];
    for (double pos = 0; pos < src.size(); pos += step) {
        const long p0 = long(pos); const float fr = float(pos - p0);
        auto at = [&](long i) { return i < 0 || i >= long(src.size()) ? 0.0f : src[size_t(i)]; };
        if (sinc) { t.At(fr, c); float s = 0; for (int j = 0; j < resample::kTaps; ++j) s += c[j] * at(p0 - (resample::kTaps / 2 - 1) + j); out.push_back(s); }
        else { const float a = at(p0 - 1), b = at(p0), cc = at(p0 + 1), d = at(p0 + 2); out.push_back(b + 0.5f * fr * (cc - a + fr * (2 * a - 5 * b + 4 * cc - d + fr * (3 * (b - cc) + d - a)))); }
    }
    return out;
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "";
    resample::Table tab; tab.Build();
    std::printf("== resampler, 16 kHz source to 48 kHz (dB; pass band: tone level, image: the mirror at 16k - f)\n");
    std::printf("  tone      sinc pass  sinc image   cubic pass  cubic image\n");
    for (double f : {1000.0, 3000.0, 5000.0, 6000.0, 7000.0, 7600.0}) {
        std::vector<float> src(16000); for (size_t i = 0; i < src.size(); ++i) src[i] = float(0.5 * std::sin(2 * kPi * f * i / 16000));
        const auto a = Upsample(src, 16000, true, tab), b = Upsample(src, 16000, false, tab);
        auto db = [](double m) { return 20 * std::log10(std::max(m, 1e-9) / 0.5); };
        std::printf("  %5.0f Hz  %8.2f  %10.1f   %10.2f  %11.1f\n", f, db(Mag(a, f, kRate)), db(Mag(a, 16000 - f, kRate)), db(Mag(b, f, kRate)), db(Mag(b, 16000 - f, kRate)));
    }
    {   // 44.1 kHz source: a 20 kHz tone and its alias at 48k: image at 44.1k-20k = 24.1k (above out Nyquist -> aliases to 23.9k)
        std::vector<float> src(44100); for (size_t i = 0; i < src.size(); ++i) src[i] = float(0.5 * std::sin(2 * kPi * 15000 * i / 44100));
        const auto a = Upsample(src, 44100, true, tab);
        std::printf("  44.1k source, 15 kHz tone: pass %.2f dB, image at 29.1k->18.9k %.1f dB\n", 20 * std::log10(Mag(a, 15000, kRate) / 0.5), 20 * std::log10(std::max(1e-9, Mag(a, 48000 - 29100, kRate)) / 0.5));
    }
    {   // offline down-conversion 96k -> 48k: a 30 kHz tone must vanish (alias at 18 kHz), 10 kHz stay
        std::vector<float> src(96000 * 2);  // stereo
        for (size_t i = 0; i < 96000; ++i) src[i * 2] = float(0.5 * std::sin(2 * kPi * 10000 * i / 96000)), src[i * 2 + 1] = float(0.5 * std::sin(2 * kPi * 30000 * i / 96000));
        const auto o = resample::Offline(src, 2, 96000, 48000);
        std::vector<float> l(o.size() / 2), r(o.size() / 2); for (size_t i = 0; i < l.size(); ++i) l[i] = o[i * 2], r[i] = o[i * 2 + 1];
        std::printf("  offline 96k->48k: 10 kHz %.2f dB, 30 kHz alias at 18 kHz %.1f dB, %zu frames\n", 20 * std::log10(Mag(l, 10000, kRate) / 0.5), 20 * std::log10(std::max(1e-9, Mag(r, 18000, kRate)) / 0.5), l.size());
    }

    std::printf("\n== reverb: impulse response per environment (8 s); loudness = wet energy for a unit send\n");
    std::printf("  env          RT60 want  1k T30   stable  old energy  new energy  wet for equal loudness (old wet)\n");
    for (size_t e = 1; e < sizeof(kNew) / sizeof(kNew[0]); ++e) {
        const NewEnv& n = kNew[e]; const OldEnv& o = kOld[e];
        reverb::Fdn f; f.Init(kRate); f.Set({n.rt60, n.hf, n.preMs, n.size, n.early, 1.0f});
        OldReverb old; old.Init();
        const float fb = o.room * 0.28f + 0.7f, damp = o.damp * 0.4f, oldWet = o.wet * 3.0f;
        const size_t N = kRate * 8; std::vector<double> en(N); double eNew = 0, eOld = 0, peak = 0; std::vector<float> ir; ir.reserve(N * 2);
        for (size_t i = 0; i < N; ++i) {
            const float x = i == 0 ? 1.0f : 0.0f; float l, r, ol, orr;
            f.Run(x, l, r); old.Run(x, fb, damp, ol, orr);
            en[i] = double(l) * l + double(r) * r; eNew += en[i]; eOld += (double(ol) * ol + double(orr) * orr) * oldWet * oldWet;
            peak = std::max(peak, double(std::fabs(l))); ir.push_back(l), ir.push_back(r);
        }
        // the 1 kHz octave (RBJ band-pass, Q 1.41, twice): RT60 is quoted there
        {
            const double w = 2 * kPi * 1000 / kRate, al = std::sin(w) / (2 * 1.41), a0 = 1 + al;
            const double b0 = al / a0, b2 = -al / a0, a1 = -2 * std::cos(w) / a0, a2 = (1 - al) / a0;
            for (int c = 0; c < 2; ++c)
                for (int pass = 0; pass < 2; ++pass) {
                    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
                    for (size_t i = 0; i < N; ++i) {
                        const double x = ir[i * 2 + c], y = b0 * x + b2 * x2 - a1 * y1 - a2 * y2;
                        x2 = x1, x1 = x, y2 = y1, y1 = y, ir[i * 2 + c] = float(y);
                    }
                }
            for (size_t i = 0; i < N; ++i) en[i] = double(ir[i * 2]) * ir[i * 2] + double(ir[i * 2 + 1]) * ir[i * 2 + 1];
        }
        // Schroeder integration, T30 (-5 to -35 dB) times 2
        std::vector<double> sch(N); double acc = 0; for (size_t i = N; i-- > 0;) acc += en[i], sch[i] = acc;
        size_t i5 = 0, i35 = 0; for (size_t i = 0; i < N; ++i) { const double d = 10 * std::log10(sch[i] / sch[0]); if (!i5 && d < -5) i5 = i; if (!i35 && d < -35) { i35 = i; break; } }
        const double t30 = i35 ? 2.0 * (i35 - i5) / kRate : -1;
        const bool stable = peak < 10 && std::isfinite(peak);
        const double wet = eNew > 0 ? std::sqrt(eOld / eNew) : 0;
        std::printf("  %-11s  %6.2f s  %6.2f s   %-5s  %10.4f  %10.4f  %.3f  (%.2f)\n", n.name, n.rt60, t30, stable ? "yes" : "NO", eOld, eNew, wet, o.wet);
    }
    {   // a long noise run with parameter glides: nothing must blow up
        reverb::Fdn f; f.Init(kRate); uint32_t seed = 1; double peak = 0;
        for (int blk = 0; blk < 200 * 60; ++blk) {
            const NewEnv& n = kNew[1 + (blk / 400) % 8];
            f.Set({n.rt60, n.hf, n.preMs, n.size, n.early, 1});
            for (int i = 0; i < 240; ++i) { seed = seed * 1664525 + 1013904223; float l, r; f.Run(((seed >> 9) / 8388608.0f - 1) * 0.3f, l, r); peak = std::max(peak, double(std::fabs(l))); }
        }
        std::printf("  60 s of noise through every environment in turn: peak %.2f (%s)\n", peak, peak < 20 && std::isfinite(peak) ? "stable" : "UNSTABLE");
    }
    {   // cost: the reverb per sample, the resampler per voice-sample
        reverb::Fdn f; f.Init(kRate); float l, r, s = 0; auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kRate * 10; ++i) f.Run(i & 1 ? 0.1f : -0.1f, l, r), s += l;
        auto t1 = std::chrono::steady_clock::now(); float c[resample::kTaps], src[resample::kTaps] = {};
        for (int i = 0; i < kRate * 10; ++i) { tab.At((i % 977) / 977.0f, c); float a = 0; for (int j = 0; j < resample::kTaps; ++j) a += c[j] * src[j]; s += a; src[i % 32] = float(i & 7); }
        auto t2 = std::chrono::steady_clock::now();
        std::printf("\n== cost: reverb %.0f ns/sample (%.2f%% of a core), resampler %.0f ns per voice-sample (16 voices: %.1f%%)  [%g]\n",
                    std::chrono::duration<double, std::nano>(t1 - t0).count() / (kRate * 10), std::chrono::duration<double>(t1 - t0).count() * 10,
                    std::chrono::duration<double, std::nano>(t2 - t1).count() / (kRate * 10), std::chrono::duration<double>(t2 - t1).count() * 160, s);
    }
}
