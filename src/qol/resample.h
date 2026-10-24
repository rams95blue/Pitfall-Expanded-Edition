// Band-limited resampling for the sound mixer (dsmix.cpp) and the hi-res sound loader (hisound.cpp),
// header-only so tools/audio can test it offline.
//
// The mixer used to read its sources with a Catmull-Rom cubic: cheap, but its images (the copies of
// the spectrum a rate change leaves above the source's Nyquist frequency) are only 20-30 dB down, so a
// 16 kHz effect played at 48 kHz carried a metallic hiss above 8 kHz. Now each output sample is a
// 32-tap Kaiser-windowed sinc of the source, its coefficients taken from a 256-phase table with linear
// interpolation between neighbouring phases. tools/audio/audiotest.cpp measures it: flat to 85% of
// the source's Nyquist frequency (6.8 kHz for a 16 kHz effect, where the cubic was already -3 dB),
// images 80-125 dB down (the cubic's: 10-30 dB).
#pragma once
#include <cmath>
#include <cstddef>
#include <vector>

namespace resample {

constexpr int kTaps = 32;     // source samples per output sample: i0-15 .. i0+16
constexpr int kPhases = 256;  // fractional positions in the table (interpolated between)
constexpr double kBeta = 7.5; // Kaiser window shape (~75 dB stop band)
constexpr double kCut = 0.94; // cutoff, fraction of the source's Nyquist frequency

inline double BesselI0(double x) {
    double s = 1, t = 1;
    for (int k = 1; k < 40; ++k) {
        t *= (x / (2 * k)) * (x / (2 * k));
        s += t;
        if (t < 1e-12 * s) break;
    }
    return s;
}

// windowed sinc at x source samples from the centre, for a kernel `half` samples wide each side and
// a cutoff of `cut` (fraction of the source's Nyquist)
inline double Kernel(double x, double half, double cut) {
    const double u = x / half;
    if (u <= -1 || u >= 1) return 0;
    const double pi = 3.14159265358979323846;
    const double s = std::fabs(x) < 1e-9 ? cut : std::sin(pi * cut * x) / (pi * x);
    return s * BesselI0(kBeta * std::sqrt(1 - u * u)) / BesselI0(kBeta);
}

// the mixer's table: row p (0..kPhases) holds the taps for a fractional position p / kPhases
struct Table {
    std::vector<float> c;
    void Build() {
        c.assign(static_cast<size_t>(kPhases + 1) * kTaps, 0.0f);
        for (int p = 0; p <= kPhases; ++p) {
            const double t = static_cast<double>(p) / kPhases;
            double sum = 0, w[kTaps];
            for (int k = 0; k < kTaps; ++k) sum += (w[k] = Kernel((k - (kTaps / 2 - 1)) - t, kTaps / 2, kCut));
            for (int k = 0; k < kTaps; ++k) c[static_cast<size_t>(p) * kTaps + k] = static_cast<float>(w[k] / sum);  // unity gain at DC
        }
    }
    // coefficients for a fractional position t (0..1)
    void At(float t, float* out) const {
        const float fp = t * kPhases;
        int p = static_cast<int>(fp);
        if (p >= kPhases) p = kPhases - 1;
        const float f = fp - static_cast<float>(p);
        const float* a = &c[static_cast<size_t>(p) * kTaps];
        const float* b = a + kTaps;
        for (int k = 0; k < kTaps; ++k) out[k] = a[k] + (b[k] - a[k]) * f;
    }
};

// whole-buffer rate conversion (load time: a replacement above 48 kHz is brought down to it).
// Interleaved in and out; the kernel widens with the ratio when going down, so nothing aliases.
inline std::vector<float> Offline(const std::vector<float>& in, int ch, int rateIn, int rateOut) {
    if (ch < 1 || rateIn <= 0 || rateOut <= 0) return {};
    const size_t inFrames = in.size() / static_cast<size_t>(ch);
    if (rateIn == rateOut) return in;
    const double ratio = static_cast<double>(rateIn) / rateOut;  // source frames per output frame
    const double scale = ratio > 1 ? ratio : 1.0;
    const double cut = kCut / scale, half = (kTaps / 2) * scale;
    const size_t outFrames = static_cast<size_t>(inFrames / ratio);
    std::vector<float> out(outFrames * static_cast<size_t>(ch), 0.0f);
    std::vector<double> w;
    for (size_t o = 0; o < outFrames; ++o) {
        const double pos = o * ratio;
        const long c0 = static_cast<long>(std::floor(pos));
        const long lo = c0 - static_cast<long>(std::ceil(half)) + 1, hi = c0 + static_cast<long>(std::ceil(half));
        w.assign(static_cast<size_t>(hi - lo + 1), 0.0);
        double sum = 0;
        for (long i = lo; i <= hi; ++i) sum += (w[static_cast<size_t>(i - lo)] = Kernel(static_cast<double>(i) - pos, half, cut));
        if (sum == 0) continue;
        for (int c = 0; c < ch; ++c) {
            double acc = 0;
            for (long i = lo; i <= hi; ++i)
                if (i >= 0 && static_cast<size_t>(i) < inFrames) acc += w[static_cast<size_t>(i - lo)] * in[static_cast<size_t>(i) * ch + c];
            out[o * ch + c] = static_cast<float>(acc / sum);
        }
    }
    return out;
}

}  // namespace resample
