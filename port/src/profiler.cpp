#include "profiler.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <timeapi.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "platform.h"
#include "gow2/paths.h"

namespace gow2::profiler
{
    namespace
    {
        constexpr int kMaxFrames = 48;

        struct Stack
        {
            DWORD64 frames[kMaxFrames];
            int count;
        };

        // Unwinds a suspended thread with the x64 unwind tables only. No heap
        // allocation happens here: the target may hold the heap lock.
        int unwind(CONTEXT ctx, DWORD64 *out, int max)
        {
            int n = 0;
            while (n < max && ctx.Rip != 0)
            {
                out[n++] = ctx.Rip;
                DWORD64 imageBase = 0;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
                if (!fn)
                {
                    // Leaf function: return address is at [rsp].
                    if (ctx.Rsp == 0)
                        break;
                    ctx.Rip = *reinterpret_cast<DWORD64 *>(ctx.Rsp);
                    ctx.Rsp += 8;
                    continue;
                }
                void *handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fn, &ctx, &handlerData, &establisher, nullptr);
            }
            return n;
        }

        std::vector<DWORD> otherThreads()
        {
            std::vector<DWORD> ids;
            const DWORD pid = GetCurrentProcessId();
            const DWORD self = GetCurrentThreadId();
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snap == INVALID_HANDLE_VALUE)
                return ids;
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            if (Thread32First(snap, &te))
            {
                do
                {
                    if (te.th32OwnerProcessID == pid && te.th32ThreadID != self)
                        ids.push_back(te.th32ThreadID);
                } while (Thread32Next(snap, &te));
            }
            CloseHandle(snap);
            return ids;
        }

        struct ThreadProfile
        {
            uint64_t samples = 0;
            std::unordered_map<DWORD64, uint64_t> self;          // by address
            std::vector<std::vector<DWORD64>> stacks;            // raw, resolved at the end
        };

        std::string symbolName(HANDLE process, DWORD64 address, std::unordered_map<DWORD64, std::string> &cache)
        {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512];
            auto *info = reinterpret_cast<SYMBOL_INFO *>(buffer);
            info->SizeOfStruct = sizeof(SYMBOL_INFO);
            info->MaxNameLen = 511;
            DWORD64 displacement = 0;
            if (SymFromAddr(process, address, &displacement, info))
            {
                // Cache by function start so every address in it maps to one name.
                return std::string(info->Name, info->NameLen);
            }
            char fallback[32];
            std::snprintf(fallback, sizeof(fallback), "0x%llx", static_cast<unsigned long long>(address));
            (void)cache;
            return fallback;
        }

        void run(double startSeconds, double durationSeconds)
        {
            using clock = std::chrono::steady_clock;
            std::this_thread::sleep_for(std::chrono::duration<double>(startSeconds));
            std::fprintf(stderr, "[profile] sampling for %.0f s\n", durationSeconds);

            std::map<DWORD, ThreadProfile> profiles;
            std::vector<std::pair<DWORD, HANDLE>> handles;
            auto refresh = [&] {
                for (auto &h : handles)
                    CloseHandle(h.second);
                handles.clear();
                for (DWORD id : otherThreads())
                {
                    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
                    if (h)
                        handles.emplace_back(id, h);
                }
            };
            refresh();

            const auto end = clock::now() + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(durationSeconds));
            auto nextRefresh = clock::now() + std::chrono::seconds(1);
            Stack stack{};
            timeBeginPeriod(1);
            while (clock::now() < end)
            {
                if (clock::now() > nextRefresh)
                {
                    refresh();
                    nextRefresh = clock::now() + std::chrono::seconds(1);
                }
                for (auto &[id, h] : handles)
                {
                    if (SuspendThread(h) == static_cast<DWORD>(-1))
                        continue;
                    CONTEXT ctx{};
                    ctx.ContextFlags = CONTEXT_FULL;
                    stack.count = 0;
                    if (GetThreadContext(h, &ctx))
                        stack.count = unwind(ctx, stack.frames, kMaxFrames);
                    ResumeThread(h);
                    if (stack.count == 0)
                        continue;
                    ThreadProfile &p = profiles[id];
                    ++p.samples;
                    ++p.self[stack.frames[0]];
                    p.stacks.emplace_back(stack.frames, stack.frames + stack.count);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            timeEndPeriod(1);
            for (auto &h : handles)
                CloseHandle(h.second);

            // Resolve and report.
            HANDLE process = GetCurrentProcess();
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            const std::string exeDir = gow2::toUtf8(gow2::platform::executableDir());
            SymInitialize(process, exeDir.c_str(), TRUE);
            std::unordered_map<DWORD64, std::string> addrName;
            auto nameOf = [&](DWORD64 a) -> const std::string & {
                auto it = addrName.find(a);
                if (it != addrName.end())
                    return it->second;
                return addrName.emplace(a, symbolName(process, a, addrName)).first->second;
            };

            const std::string outPath = gow2::toUtf8(gow2::platform::executableDir() / "profile.txt");
            FILE *out = std::fopen(outPath.c_str(), "w");
            if (!out)
                return;
            std::vector<std::pair<DWORD, const ThreadProfile *>> ordered;
            for (auto &[id, p] : profiles)
                ordered.emplace_back(id, &p);
            std::sort(ordered.begin(), ordered.end(), [](auto &a, auto &b) { return a.second->samples > b.second->samples; });
            for (auto &[id, p] : ordered)
            {
                if (p->samples < 50)
                    continue;
                std::map<std::string, uint64_t> self, incl;
                for (auto &[addr, n] : p->self)
                    self[nameOf(addr)] += n;
                for (const auto &s : p->stacks)
                {
                    std::unordered_set<std::string> seen;
                    for (DWORD64 a : s)
                    {
                        const std::string &n = nameOf(a);
                        if (seen.insert(n).second)
                            ++incl[n];
                    }
                }
                auto top = [](const std::map<std::string, uint64_t> &m, size_t n) {
                    std::vector<std::pair<std::string, uint64_t>> v(m.begin(), m.end());
                    std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.second > b.second; });
                    if (v.size() > n)
                        v.resize(n);
                    return v;
                };
                std::fprintf(out, "=== thread %lu: %llu samples\n-- self\n", id, static_cast<unsigned long long>(p->samples));
                for (auto &[name, n] : top(self, 40))
                    std::fprintf(out, "%6.2f%%  %s\n", 100.0 * n / p->samples, name.c_str());
                std::fprintf(out, "-- inclusive\n");
                for (auto &[name, n] : top(incl, 60))
                    std::fprintf(out, "%6.2f%%  %s\n", 100.0 * n / p->samples, name.c_str());
                std::fprintf(out, "\n");
            }
            std::fclose(out);
            SymCleanup(process);
            std::fprintf(stderr, "[profile] wrote %s\n", outPath.c_str());
        }
    }

    void startFromEnvironment()
    {
        const char *env = std::getenv("GOW2_PROFILE");
        if (!env)
            return;
        double start = std::atof(env);
        double duration = 15.0;
        if (const char *comma = std::strchr(env, ','))
            duration = std::atof(comma + 1);
        std::thread(run, start, duration).detach();
    }
}

#else
namespace gow2::profiler
{
    void startFromEnvironment() {}
}
#endif
