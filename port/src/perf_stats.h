// Process and system load figures for the performance monitor (F3). Windows implementation; other
// platforms report zeros. Kept apart from the drawing code because windows.h and raylib.h clash.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gow2::perf
{
    struct ThreadLoad
    {
        std::string name;
        float cpuPercent = 0.0f; // percent of one core
    };

    struct SystemStats
    {
        unsigned logicalCores = 1;
        float cpuPercent = 0.0f;          // this process, percent of the whole machine
        float coresBusy = 0.0f;           // this process, in cores
        std::vector<ThreadLoad> threads;  // this process's busiest threads first, grouped by name
        uint64_t ramBytes = 0;            // this process's working set
        uint64_t ramSystemUsed = 0;
        uint64_t ramSystemTotal = 0;
        uint64_t vramBytes = 0;           // this process's GPU memory (0 = unavailable)
        uint64_t vramBudget = 0;          // what the OS currently lets this process use
        std::string gpuName;
    };

    // Rates cover the time since the previous call (the first call reports no CPU load).
    SystemStats sample();
}
