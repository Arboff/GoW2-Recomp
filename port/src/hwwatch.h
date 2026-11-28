// Guest-memory watchpoint for bring-up (Windows only).
//
// GOW2_WATCH=<guest address>,<bytes>[,<start seconds>[,<match word>]] write-protects the host page holding
// the range after <start> seconds. Writes to the range (from recompiled code or the runtime) are logged with the
// new quadword and the host functions on the call stack, whose names are the guest functions (sub_XXXXXXXX);
// with <match word>, only writes after which the written quadword contains it. Logs the first 40, then removes
// the protection. GOW2_WATCH_HISTORY=<n> (with a match word) also keeps the last n writes with the guest pc and
// registers of each, prints them at the first match and stops.
#pragma once

#include <cstdint>

namespace gow2::hwwatch
{
    // pc, ra, v0, s0, s1, t5 and sp of the EE thread being dispatched (gow2_overrides.cpp, which has the guest types).
    bool guestRegisters(uint32_t (&out)[7]);
    void startFromEnvironment(uint8_t *rdram); // no-op unless GOW2_WATCH is set
}
