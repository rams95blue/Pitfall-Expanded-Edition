// Voice or sound effect, from a sample's name and sound (see soundkind.h).
#include "soundkind.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <regex>
#include <vector>

namespace soundkind {

Voicing Measure(const int16_t* pcm, size_t frames, int channels, int rate) {
    Voicing v;
    if (!pcm || !frames || channels < 1 || rate < 1000) return v;
    v.seconds = static_cast<float>(frames) / rate;
    std::vector<float> x(frames);
    for (size_t i = 0; i < frames; ++i) {
        float s = 0;
        for (int c = 0; c < channels; ++c) s += pcm[i * channels + c];
        x[i] = s / channels / 32768.0f;
    }
    const size_t fl = static_cast<size_t>(0.03 * rate), hop = static_cast<size_t>(0.01 * rate);
    if (frames <= fl || !hop) return v;
    std::vector<float> energy;
    for (size_t i = 0; i + fl < frames; i += hop) {
        double m = 0, e = 0;
        for (size_t k = 0; k < fl; ++k) m += x[i + k];
        m /= fl;
        for (size_t k = 0; k < fl; ++k) e += (x[i + k] - m) * (x[i + k] - m);
        energy.push_back(static_cast<float>(e / fl));
    }
    const float thr = std::max(*std::max_element(energy.begin(), energy.end()) * 0.01f, 1e-6f);
    const size_t lo = static_cast<size_t>(rate / 450), hi = std::min(static_cast<size_t>(rate / 70), fl - 1);
    int active = 0, voiced = 0;
    std::vector<float> pitches, s(fl);
    for (size_t f = 0, i = 0; f < energy.size(); ++f, i += hop) {
        if (energy[f] < thr) continue;
        ++active;
        double m = 0;
        for (size_t k = 0; k < fl; ++k) m += x[i + k];
        m /= fl;
        for (size_t k = 0; k < fl; ++k) s[k] = static_cast<float>(x[i + k] - m);
        double a0 = 0;
        for (size_t k = 0; k < fl; ++k) a0 += static_cast<double>(s[k]) * s[k];
        if (a0 <= 0 || hi <= lo) continue;
        double best = -1e30;
        size_t lag = lo;
        for (size_t l = lo; l < hi; ++l) {
            double a = 0;
            for (size_t k = 0; k + l < fl; ++k) a += static_cast<double>(s[k]) * s[k + l];
            if (a > best) best = a, lag = l;
        }
        if (best / a0 > 0.55) ++voiced, pitches.push_back(static_cast<float>(rate) / lag);
    }
    v.voiced = active ? static_cast<float>(voiced) / active : 0;
    if (!pitches.empty()) {
        std::nth_element(pitches.begin(), pitches.begin() + pitches.size() / 2, pitches.end());
        v.f0 = pitches[pitches.size() / 2];
    }
    return v;
}

namespace {
const std::regex& Re(int i) {
    static const std::regex r[] = {
        // 0 people
        std::regex("(harry|nicole|micay|stclair|leech|leach|bernard|guards?|henchm[ae]n|explorer|shaman|natives?|gennative|bushninja|spinja|"
                   "pilot|chief|crowd|puscas?|villagers?)"),
        // 1 dialogue
        std::regex("(^vo[-_]|[-_]vo[-_]|vo$|line\\d|line$|^hint[-_]|taunt|negatory|gotch?ya|shout|_help|almost_there|^scene\\d+|harry\\d{3}|"
                   "^\\d+[-_](harry|nicole|guard|leech|micay|stclair|bernard|explorer)\\d?[-_]|cinematic_(harry|nicole|micay|stclair)|"
                   "ambient_find|ambient_free|to_leech|to_bernard|leech_ambient|jawjacking|_says|talk|speech|dialog|greet|goodbye|hello|"
                   "thanks|welcome|offertreasure|_hey|hints?$|_no_|chant|cheer|olympicwin|yummy)"),
        // 2 vocal
        std::regex("(grunt|scream|aa+h|ahh|yell|laugh|cough|gasp|groan|moan|pain|ouch|oof|huh|whoa|sigh|cry|struggle|effort|chuckle|mmt|"
                   "sneeze|yawn|zenhum|hum$|vo|_ho(_|$))"),
        // 3 effort (needs a voiced sound)
        std::regex("(dizzy|death|die|hurt|hit|caught|attack|scared|breath|drown|whistle|idle|jump|throw|land|fall|pain)"),
        // 4 effect
        std::regex("(^hf[-_]|^bm[-_]|foot|step|shoes|fall|land|impact|break|splash|swish|whoosh|swoosh|punch|thud|slap|explo|boom|fire|"
                   "flame|steam|drip|water|wind|rain|door|lever|click|metal|wood|stone|rock|grass|dirt|mud|ice|snow|rope|vine|chain|gong|"
                   "bell|kaching|sparks|engine|prop|plane|machete|club|sling|tnt|fuse|book|menu|ui_|pickup|place|throw|whip|crack|creak|"
                   "rumble|scrape|slide|roll|swing|clang|bounce|squish|splat|rustle|bush|leaves|torch|pulley|wheel|platform|plat)"),
        // 5 screams without a name
        std::regex("(^aa+h|scream|^yeah|^nooo|^hey)"),
        // 6 the export's "_<hash>" for a repeated name
        std::regex("_[0-9a-f]{8}$"),
    };
    return r[i];
}
}  // namespace

Result Classify(const std::string& name, const Voicing& v) {
    std::string s = name;
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    s = std::regex_replace(s, Re(6), "");
    if (s.compare(0, 5, "cine_") == 0) s = s.substr(5);  // a cutscene's copy of a sound
    const bool voiced = v.voiced >= 0.5f && v.f0 >= 80 && v.f0 <= 420 && v.seconds >= 0.25f;
    std::smatch who;
    if (std::regex_search(s, Re(1))) return {true, "dialogue in the name"};
    if (std::regex_search(s, who, Re(0))) {
        const std::string w = who[1].str();
        if (std::regex_search(s, Re(2))) return {true, w + ", vocal in the name"};
        if (std::regex_search(s, Re(3)) && v.voiced >= 0.35f && v.f0 >= 80 && v.f0 <= 420) return {true, w + ", an effort that sounds voiced"};
        if (std::regex_search(s, Re(4)) && !voiced) return {false, w + ", an effect in the name"};
        if (voiced) return {true, w + ", sounds voiced"};
        return {false, w + ", not voiced"};
    }
    if (std::regex_search(s, Re(5))) return {true, "a scream by name"};
    return {false, "no person in the name"};
}

}  // namespace soundkind
