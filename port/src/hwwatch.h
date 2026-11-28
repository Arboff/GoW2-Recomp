// Guest-memory watchpoint for bring-up (Windows only).
//
// GOW2_WATCH=<guest address>,<bytes>[,<start seconds>[,<match word>]] write-protects the host page holding
// the range after <start> seconds. Writes to the range (from recompiled code or the runtime) are logged with the
// new quadword and the host functions on the call stack, whose names are the guest functions (sub_XXXXXXXX);
// with <match word>, only writes after which the written quadword contains it. Logs the first 40, then removes
// the protection.
#pragma once

#include <cstdint>

namespace gow2::hwwatch
{
    void startFromEnvironment(uint8_t *rdram); // no-op unless GOW2_WATCH is set
}
