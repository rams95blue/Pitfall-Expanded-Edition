// Environment reverb for the sound mixer (dsmix.cpp): early reflections and a feedback delay
// network (FDN) late tail, header-only so tools/audio can test it offline.
//
// Signal path, per output frame: the mono send is pre-delayed, then
//   - early reflections: six taps a side of the pre-delayed send (times grow with the room's size,
//     each tap quieter), the first distinct echoes of the walls;
//   - diffusion: four allpasses in series smear the send into a dense wash;
//   - late tail: eight delay lines (37..80 ms times the room's size) fed back through a Householder
//     matrix (every line hears all the others, energy kept), each line's loop losing exactly what
//     makes the tail fall 60 dB in RT60 seconds, and more at high frequencies (a one-pole low-pass
//     per line set from the high-frequency decay ratio), so caves ring long and dark and ice bright.
//     Two lines are slowly modulated (+-6 samples) so the tail does not ring metallic.
//   - output: two orthogonal sums of the lines for left and right (a wide, decorrelated stereo tail).
// The old reverb was Freeverb (eight combs into four allpasses): no early reflections, a decay set
// by an abstract "room size" rather than seconds, and a comb ripple audible on short sounds.
#pragma once
#include <cmath>
#include <cstddef>
#include <vector>

namespace reverb {

struct Params {
    float rt60;     // seconds for the tail to fall 60 dB (at 1 kHz)
    float hfRatio;  // high-frequency decay time / rt60 (below 1: darker tail)
    float preMs;    // pre-delay of the whole reverb
    float size;     // room size: scales the delay lines and the early taps (1 = medium hall)
    float early;    // early reflections level
    float late;     // late tail level
};

class Fdn {
public:
    static constexpr int kLines = 8;

    void Init(int rate) {
        rate_ = rate;
        const double s = rate / 48000.0;
        pre_.assign(static_cast<size_t>(rate * 0.25) + 1, 0.0f);  // up to 250 ms
        er_.assign(static_cast<size_t>(rate * 0.2) + 1, 0.0f);    // early taps up to 200 ms
        static const int kAp[4] = {142, 107, 379, 277};
        for (int i = 0; i < 4; ++i) ap_[i].assign(static_cast<size_t>(kAp[i] * s) + 1, 0.0f), apI_[i] = 0;
        for (int i = 0; i < kLines; ++i) {
            // longest line at the largest size, plus the modulation's swing
            line_[i].assign(static_cast<size_t>(kLineMs[i] * 2.5 * rate / 1000.0) + 32, 0.0f);
            lineI_[i] = 0;
            lp_[i] = 0;
        }
        preI_ = erI_ = 0;
        phase_[0] = 0, phase_[1] = 0.37f;
        Set({1.0f, 0.6f, 10.0f, 1.0f, 0.3f, 1.0f});
    }

    // parameters glide in through Set every block; recomputing is cheap
    void Set(const Params& p) {
        p_ = p;
        const float size = p.size < 0.3f ? 0.3f : (p.size > 2.4f ? 2.4f : p.size);
        const float rt = p.rt60 < 0.1f ? 0.1f : p.rt60;
        const float hf = rt * (p.hfRatio < 0.05f ? 0.05f : p.hfRatio);
        for (int i = 0; i < kLines; ++i) {
            // whole samples (a fractional read interpolates, and the interpolation is a low-pass inside
            // the loop: highs would die early); only the two modulated lines read between samples
            len_[i] = static_cast<float>(std::floor(kLineMs[i] * size * rate_ / 1000.0 + 0.5));
            const float sec = len_[i] / rate_;
            const float g = std::pow(10.0f, -3.0f * sec / rt);    // loop gain for rt60 (at 1 kHz)
            const float gh = std::pow(10.0f, -3.0f * sec / hf);   // at Nyquist
            // one-pole low-pass b/(1-a z^-1), b = g0*(1-a): DC gain g0, Nyquist gain g0*(1-a)/(1+a) = gh.
            // rt60 is quoted at mid frequencies (as rooms are measured), so g0 is raised until the
            // loop's gain at 1 kHz is g (the low end then rings a little longer, as in real rooms)
            const float cw = std::cos(6.2831853f * 1000.0f / rate_);
            float g0 = g, a = 0;
            for (int it = 0; it < 4; ++it) {
                a = gh < g0 ? (g0 - gh) / (g0 + gh) : 0.0f;
                const float at1k = g0 * (1 - a) / std::sqrt(1 - 2 * a * cw + a * a);
                g0 *= g / at1k;
                if (g0 > 0.9995f) g0 = 0.9995f;
            }
            a = gh < g0 ? (g0 - gh) / (g0 + gh) : 0.0f;
            a_[i] = a;
            g_[i] = g0 * (1 - a);
        }
        for (int k = 0; k < 6; ++k) {
            erL_[k] = static_cast<size_t>(kErMsL[k] * size * rate_ / 1000.0);
            erR_[k] = static_cast<size_t>(kErMsR[k] * size * rate_ / 1000.0);
        }
        preFrames_ = static_cast<size_t>(p.preMs * rate_ / 1000.0f);
        if (preFrames_ >= pre_.size()) preFrames_ = pre_.size() - 1;
    }

    // mono in -> stereo wet
    void Run(float in, float& outL, float& outR) {
        // pre-delay
        pre_[preI_] = in;
        size_t j = preI_ + pre_.size() - preFrames_;
        if (j >= pre_.size()) j -= pre_.size();
        if (++preI_ >= pre_.size()) preI_ = 0;
        const float x = pre_[j];
        // early reflections
        er_[erI_] = x;
        float el = 0, eR = 0, gain = 1.0f;
        for (int k = 0; k < 6; ++k, gain *= 0.78f) {
            size_t a = erI_ + er_.size() - erL_[k], b = erI_ + er_.size() - erR_[k];
            if (a >= er_.size()) a -= er_.size();
            if (b >= er_.size()) b -= er_.size();
            el += er_[a] * gain * ((k & 1) ? -1.0f : 1.0f);
            eR += er_[b] * gain * ((k & 2) ? -1.0f : 1.0f);
        }
        if (++erI_ >= er_.size()) erI_ = 0;
        // diffusion
        float d = x;
        for (int i = 0; i < 4; ++i) {
            std::vector<float>& b = ap_[i];
            const float o = b[apI_[i]];
            const float v = d + o * 0.6f;
            b[apI_[i]] = v;
            d = o - v * 0.6f;
            if (++apI_[i] >= b.size()) apI_[i] = 0;
        }
        // late: read the lines (two modulated), damp, mix through the Householder matrix, write back
        float y[kLines];
        float sum = 0;
        phase_[0] += 0.53f / rate_, phase_[1] += 0.71f / rate_;
        if (phase_[0] > 1) phase_[0] -= 1;
        if (phase_[1] > 1) phase_[1] -= 1;
        for (int i = 0; i < kLines; ++i) {
            float delay = len_[i];
            if (i < 2) delay += 6.0f * std::sin(6.2831853f * phase_[i]);
            const std::vector<float>& b = line_[i];
            float rp = static_cast<float>(lineI_[i]) - delay;
            while (rp < 0) rp += static_cast<float>(b.size());
            const size_t r0 = static_cast<size_t>(rp);
            const float t = rp - static_cast<float>(r0);
            const size_t r1 = r0 + 1 >= b.size() ? 0 : r0 + 1;
            const float v = b[r0] + (b[r1] - b[r0]) * t;
            lp_[i] = g_[i] * v + a_[i] * lp_[i];
            y[i] = lp_[i];
            sum += y[i];
        }
        const float h = sum * (2.0f / kLines);
        float l = 0, r = 0;
        for (int i = 0; i < kLines; ++i) {
            l += y[i] * kOutL[i];
            r += y[i] * kOutR[i];
            std::vector<float>& b = line_[i];
            b[lineI_[i]] = (y[i] - h) + d * kIn[i];
            if (++lineI_[i] >= b.size()) lineI_[i] = 0;
        }
        const float n = 0.35355339f;  // 1/sqrt(8)
        outL = el * p_.early * 0.5f + l * n * p_.late;
        outR = eR * p_.early * 0.5f + r * n * p_.late;
    }

private:
    static constexpr double kLineMs[kLines] = {37.1, 41.3, 47.9, 53.2, 59.3, 67.1, 73.7, 79.9};
    static constexpr double kErMsL[6] = {7.1, 11.3, 17.9, 23.3, 31.7, 41.1};
    static constexpr double kErMsR[6] = {8.3, 13.1, 19.7, 26.9, 33.1, 43.7};
    static constexpr float kIn[kLines] = {1, -1, 1, -1, 1, 1, -1, -1};
    static constexpr float kOutL[kLines] = {1, 1, -1, -1, 1, -1, 1, -1};
    static constexpr float kOutR[kLines] = {1, -1, 1, -1, -1, 1, 1, -1};

    int rate_ = 48000;
    Params p_{};
    std::vector<float> pre_, er_, ap_[4], line_[kLines];
    size_t preI_ = 0, erI_ = 0, apI_[4] = {}, lineI_[kLines] = {}, preFrames_ = 0;
    size_t erL_[6] = {}, erR_[6] = {};
    float len_[kLines] = {}, g_[kLines] = {}, a_[kLines] = {}, lp_[kLines] = {};
    float phase_[2] = {};
};

}  // namespace reverb
