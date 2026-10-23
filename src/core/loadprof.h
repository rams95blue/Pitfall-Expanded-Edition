// Load profiler: while a level loads, samples every thread of the game (where each one is running and
// the calls that led there) and writes the busiest places to ptlefix.log when the load ends. Used to
// find out what a slow load waits on ([Debug] Verbose=1 or LoadProfile=1).
#pragma once
#include <cstdint>

namespace loadprof {

void Start(const char* what);  // a level load began (any thread)
void Stop();                    // it ended: report
void NotePresentThread();       // called from the Present hook: names the render thread in the report

}  // namespace loadprof
