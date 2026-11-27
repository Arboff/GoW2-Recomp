// In-process sampling profiler for performance work (Windows only).
//
// GOW2_PROFILE=<start seconds>[,<duration seconds>] samples every thread of the
// process about once per millisecond, from <start> (default 0) for <duration>
// (default 15) seconds, then writes profile.txt next to the executable:
// per thread, the hottest functions by self time and by inclusive time.
#pragma once

namespace gow2::profiler
{
    void startFromEnvironment(); // no-op unless GOW2_PROFILE is set
}
