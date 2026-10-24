// Sorting the game's sound effects into voice and effects for the export (Export tab, "Sort sound
// effects into voice / effects"). The Samples archive mixes the cutscene lines, Harry's quips, hints
// and every character's grunts and screams in with footsteps and explosions; an upscaler wants a
// speech model for the first and a general one for the rest.
//
// A file's kind comes from its name (the Sounds entry that plays it, see exporter.cpp SampleNames),
// helped by the sound itself where the name is not enough:
//   1. dialogue cues: "vo-", "...line3", "scene54harryline2", "hint_", "taunt", "78_harry_238e"
//      (cutscene script numbering), "yeah-gotchya", ...                                  -> voice
//   2. a person in the name (Harry, Nicole, Micay, St. Claire, Leech, Bernard, guards, henchmen,
//      explorers, the shaman, natives, Pusca...):
//        a vocal cue (grunt, scream, laugh, yell, "...vo", huh, whoa...)                 -> voice
//        an effort cue (hit, death, attack, dizzy, jump, throw...) and the sound is voiced -> voice
//        an effect cue (footsteps, falls, wood, water...) and the sound is not voiced      -> effects
//        otherwise: voiced (pitched like a voice most of the time it is audible)        -> voice
//   3. no person: screams and the like by name ("aaaah", "deathfallscream")              -> voice
//                 anything else (animals, machines, the world)                           -> effects
// Voiced: the share of the audible 30 ms frames whose autocorrelation peaks above 0.55 at a pitch of
// 70-450 Hz, with a median pitch of 80-420 Hz. Animals are voiced too, which is why the voicing only
// decides once the name names a person.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace soundkind {

struct Voicing {
    float voiced = 0;   // 0..1 of the audible frames
    float f0 = 0;       // median pitch of the voiced frames (Hz), 0 if none
    float seconds = 0;
};
Voicing Measure(const int16_t* pcm, size_t frames, int channels, int rate);

struct Result {
    bool voice = false;
    std::string why;  // for sorting.csv
};
Result Classify(const std::string& name, const Voicing& v);

}  // namespace soundkind
