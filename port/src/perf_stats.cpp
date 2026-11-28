#include "perf_stats.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <map>
#endif

namespace gow2::perf
{
#ifdef _WIN32
    namespace
    {
        uint64_t ticks(const FILETIME &time)
        {
            return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        }

        // Thread names set with SetThreadDescription (the runtime names its game and GS threads).
        std::string threadName(HANDLE thread)
        {
            using GetThreadDescriptionFn = HRESULT(WINAPI *)(HANDLE, PWSTR *);
            static const auto getDescription = reinterpret_cast<GetThreadDescriptionFn>(
                reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"Kernel32.dll"), "GetThreadDescription")));
            PWSTR wide = nullptr;
            if (!getDescription || FAILED(getDescription(thread, &wide)) || !wide)
                return {};
            std::string name;
            for (const wchar_t *c = wide; *c; ++c)
                name += (*c < 128) ? static_cast<char>(*c) : '?';
            LocalFree(wide);
            return name;
        }

        struct Sampler
        {
            std::chrono::steady_clock::time_point lastTime{};
            uint64_t lastProcessTicks = 0;
            std::map<DWORD, uint64_t> lastThreadTicks;
            std::vector<IDXGIAdapter3 *> adapters;
            std::vector<std::string> adapterNames;

            Sampler()
            {
                IDXGIFactory1 *factory = nullptr;
                if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))))
                    return;
                IDXGIAdapter1 *adapter = nullptr;
                for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
                {
                    DXGI_ADAPTER_DESC1 desc{};
                    IDXGIAdapter3 *adapter3 = nullptr;
                    if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                        SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void **>(&adapter3))))
                    {
                        std::string name;
                        for (const wchar_t *c = desc.Description; *c; ++c)
                            name += (*c < 128) ? static_cast<char>(*c) : '?';
                        adapters.push_back(adapter3);
                        adapterNames.push_back(name);
                    }
                    adapter->Release();
                }
                factory->Release();
            }

            // This process's GPU memory on whichever adapter it is using (the one with the most of it).
            void sampleVideoMemory(SystemStats &stats)
            {
                for (size_t i = 0; i < adapters.size(); ++i)
                {
                    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                    if (SUCCEEDED(adapters[i]->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) &&
                        (stats.gpuName.empty() || info.CurrentUsage > stats.vramBytes))
                    {
                        stats.vramBytes = info.CurrentUsage;
                        stats.vramBudget = info.Budget;
                        stats.gpuName = adapterNames[i];
                    }
                }
            }

            void sampleThreads(SystemStats &stats, double seconds)
            {
                HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                if (snapshot == INVALID_HANDLE_VALUE)
                    return;
                std::map<DWORD, uint64_t> current;
                std::map<std::string, float> byName;
                THREADENTRY32 entry{};
                entry.dwSize = sizeof(entry);
                const DWORD process = GetCurrentProcessId();
                for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
                {
                    if (entry.th32OwnerProcessID != process)
                        continue;
                    HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
                    if (!thread)
                        continue;
                    FILETIME created, exited, kernel, user;
                    if (GetThreadTimes(thread, &created, &exited, &kernel, &user))
                    {
                        const uint64_t total = ticks(kernel) + ticks(user);
                        current[entry.th32ThreadID] = total;
                        const auto last = lastThreadTicks.find(entry.th32ThreadID);
                        if (last != lastThreadTicks.end() && seconds > 0.0)
                        {
                            const float percent = static_cast<float>((total - last->second) * 100e-7 / seconds);
                            std::string name = threadName(thread);
                            byName[name.empty() ? "other" : name] += percent;
                        }
                    }
                    CloseHandle(thread);
                }
                CloseHandle(snapshot);
                lastThreadTicks = std::move(current);
                for (const auto &[name, percent] : byName)
                    stats.threads.push_back({name, percent});
                std::sort(stats.threads.begin(), stats.threads.end(),
                          [](const ThreadLoad &a, const ThreadLoad &b) { return a.cpuPercent > b.cpuPercent; });
            }
        };
    }

    SystemStats sample()
    {
        static Sampler sampler;
        SystemStats stats;
        stats.logicalCores = std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));

        const auto now = std::chrono::steady_clock::now();
        const double seconds = sampler.lastTime.time_since_epoch().count() == 0
                                   ? 0.0
                                   : std::chrono::duration<double>(now - sampler.lastTime).count();
        sampler.lastTime = now;
        FILETIME created, exited, kernel, user;
        if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        {
            const uint64_t total = ticks(kernel) + ticks(user);
            if (seconds > 0.0)
            {
                stats.coresBusy = static_cast<float>((total - sampler.lastProcessTicks) * 1e-7 / seconds);
                stats.cpuPercent = stats.coresBusy * 100.0f / static_cast<float>(stats.logicalCores);
            }
            sampler.lastProcessTicks = total;
        }
        sampler.sampleThreads(stats, seconds);

        PROCESS_MEMORY_COUNTERS memory{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)))
            stats.ramBytes = memory.WorkingSetSize;
        MEMORYSTATUSEX system{};
        system.dwLength = sizeof(system);
        if (GlobalMemoryStatusEx(&system))
        {
            stats.ramSystemTotal = system.ullTotalPhys;
            stats.ramSystemUsed = system.ullTotalPhys - system.ullAvailPhys;
        }
        sampler.sampleVideoMemory(stats);
        return stats;
    }
#else
    SystemStats sample() { return {}; }
#endif
}
