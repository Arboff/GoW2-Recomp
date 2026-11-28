#include "hwwatch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>

#include "platform.h"
#include "gow2/paths.h"
#endif

namespace gow2::hwwatch
{
#ifdef _WIN32
    namespace
    {
        constexpr int kMaxHits = 40;
        constexpr int kMaxFrames = 6;

        struct Watch
        {
            uint8_t *page = nullptr;  // protected host page
            uint8_t *begin = nullptr; // watched host range
            uint8_t *end = nullptr;
            uint8_t *rdram = nullptr;
            uint32_t match = 0; // only report writes leaving this word in the written quadword (0 = all)
            std::atomic<int> hits{0};
            std::atomic<bool> active{false};
        };
        Watch g_watch;

        // GOW2_WATCH_HISTORY=<n>: with a match word, also keep the last n writes and print them when it appears.
        struct Record
        {
            uint32_t offset = 0;
            uint32_t value[4] = {};
            // Guest state of the dispatched EE thread: exact, unlike host call sites in an optimized build.
            uint32_t pc = 0, ra = 0, v0 = 0, s0 = 0, s1 = 0, t5 = 0, sp = 0, savedRa = 0;
            void *frames[kMaxFrames] = {};
            int count = 0;
        };
        std::vector<Record> g_history;
        size_t g_historyNext = 0;
        std::mutex g_historyMutex;

        struct Pending
        {
            bool armed = false;
            bool report = false;
            uint8_t *address = nullptr;
            void *frames[kMaxFrames] = {};
            int count = 0;
        };
        thread_local Pending t_pending;

        void protect(DWORD flags)
        {
            DWORD old = 0;
            VirtualProtect(g_watch.page, 0x1000, flags, &old);
        }

        std::string nameOf(void *address)
        {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256] = {};
            auto *info = reinterpret_cast<SYMBOL_INFO *>(buffer);
            info->SizeOfStruct = sizeof(SYMBOL_INFO);
            info->MaxNameLen = 255;
            DWORD64 displacement = 0;
            if (SymFromAddr(GetCurrentProcess(), reinterpret_cast<DWORD64>(address), &displacement, info))
                return std::string(info->Name) + "+0x" + [&] {
                    char hex[24];
                    std::snprintf(hex, sizeof(hex), "%llx", static_cast<unsigned long long>(displacement));
                    return std::string(hex);
                }();
            char hex[24];
            std::snprintf(hex, sizeof(hex), "%p", address);
            return hex;
        }

        LONG CALLBACK onException(EXCEPTION_POINTERS *info)
        {
            const DWORD code = info->ExceptionRecord->ExceptionCode;
            if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2 &&
                info->ExceptionRecord->ExceptionInformation[0] == 1)
            {
                auto *address = reinterpret_cast<uint8_t *>(info->ExceptionRecord->ExceptionInformation[1]);
                if (!g_watch.page || address < g_watch.page || address >= g_watch.page + 0x1000)
                    return EXCEPTION_CONTINUE_SEARCH;
                t_pending.armed = true;
                t_pending.report = g_watch.active && address + 16 > g_watch.begin && address < g_watch.end;
                if (t_pending.report)
                {
                    t_pending.address = address;
                    t_pending.count = 1;
                    t_pending.frames[0] = info->ExceptionRecord->ExceptionAddress;
                    CONTEXT context = *info->ContextRecord;
                    while (t_pending.count < kMaxFrames)
                    {
                        DWORD64 imageBase = 0;
                        PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
                        if (!function)
                        {
                            // A leaf function has no unwind data: its return address is on top of the stack.
                            context.Rip = *reinterpret_cast<const DWORD64 *>(context.Rsp);
                            context.Rsp += 8;
                        }
                        else
                        {
                            void *handler = nullptr;
                            DWORD64 establisher = 0;
                            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handler, &establisher, nullptr);
                        }
                        if (!context.Rip)
                            break;
                        t_pending.frames[t_pending.count++] = reinterpret_cast<void *>(context.Rip);
                    }
                }
                protect(PAGE_READWRITE);
                info->ContextRecord->EFlags |= 0x100; // single-step, then re-protect
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            if (code == EXCEPTION_SINGLE_STEP && t_pending.armed)
            {
                t_pending.armed = false;
                uint32_t value[4] = {};
                if (t_pending.report)
                {
                    uint8_t *aligned = g_watch.rdram + ((t_pending.address - g_watch.rdram) & ~15ll);
                    std::memcpy(value, aligned, sizeof(value));
                    if (!g_history.empty())
                    {
                        std::lock_guard<std::mutex> lock(g_historyMutex);
                        Record &r = g_history[g_historyNext++ % g_history.size()];
                        r.offset = static_cast<uint32_t>(t_pending.address - g_watch.rdram);
                        std::memcpy(r.value, value, sizeof(value));
                        std::memcpy(r.frames, t_pending.frames, sizeof(r.frames));
                        r.count = t_pending.count;
                        uint32_t regs[7] = {};
                        if (guestRegisters(regs))
                        {
                            r.pc = regs[0], r.ra = regs[1], r.v0 = regs[2];
                            r.s0 = regs[3], r.s1 = regs[4], r.t5 = regs[5], r.sp = regs[6];
                            std::memcpy(&r.savedRa, g_watch.rdram + (r.sp & 0x01FFFFF8u), sizeof(r.savedRa));
                        }
                    }
                    if (g_watch.match && value[0] != g_watch.match && value[1] != g_watch.match && value[2] != g_watch.match &&
                        value[3] != g_watch.match)
                        t_pending.report = false;
                }
                if (t_pending.report)
                {
                    const int hit = ++g_watch.hits;
                    if (!g_history.empty())
                    {
                        std::lock_guard<std::mutex> lock(g_historyMutex);
                        for (size_t k = g_historyNext > g_history.size() ? g_historyNext - g_history.size() : 0;
                             k < g_historyNext; ++k)
                        {
                            const Record &r = g_history[k % g_history.size()];
                            std::string path;
                            for (int i = 0; i < std::min(r.count, 3); ++i)
                                path += (i ? " <- " : "") + nameOf(r.frames[i]);
                            std::fprintf(stderr,
                                         "[hwhistory] 0x%07x now %08x %08x %08x %08x  guest pc=%06x ra=%06x v0=%08x s0=%08x s1=%08x t5=%08x sp=%08x [sp]=%08x  by %s\n",
                                         r.offset, r.value[0], r.value[1], r.value[2], r.value[3], r.pc, r.ra, r.v0, r.s0,
                                         r.s1, r.t5, r.sp, r.savedRa, path.c_str());
                        }
                        g_watch.active = false;
                    }
                    std::string stack;
                    for (int i = 0; i < t_pending.count; ++i)
                        stack += (i ? " <- " : "") + nameOf(t_pending.frames[i]);
                    std::fprintf(stderr, "[hwwatch] #%d write at 0x%07llx now %08x %08x %08x %08x  by %s\n", hit,
                                 static_cast<unsigned long long>(t_pending.address - g_watch.rdram), value[0], value[1],
                                 value[2], value[3], stack.c_str());
                    if (hit >= kMaxHits)
                        g_watch.active = false;
                }
                if (g_watch.active)
                    protect(PAGE_READONLY);
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }

    void startFromEnvironment(uint8_t *rdram)
    {
        const char *env = std::getenv("GOW2_WATCH");
        if (!env || !rdram)
            return;
        char *end = nullptr;
        const uint32_t address = static_cast<uint32_t>(std::strtoul(env, &end, 0)) & 0x01FFFFFFu;
        const uint32_t bytes = (end && *end == ',') ? static_cast<uint32_t>(std::strtoul(end + 1, &end, 0)) : 4u;
        const double after = (end && *end == ',') ? std::strtod(end + 1, &end) : 0.0;
        g_watch.match = (end && *end == ',') ? static_cast<uint32_t>(std::strtoul(end + 1, &end, 0)) : 0u;
        if (const char *history = std::getenv("GOW2_WATCH_HISTORY"))
            g_history.resize(std::max(1, std::atoi(history)));

        const std::string exeDir = gow2::toUtf8(gow2::platform::executableDir());
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(GetCurrentProcess(), exeDir.c_str(), TRUE);
        AddVectoredExceptionHandler(1, &onException);

        std::thread([rdram, address, bytes, after]
                    {
            std::this_thread::sleep_for(std::chrono::duration<double>(after));
            g_watch.rdram = rdram;
            g_watch.begin = rdram + address;
            g_watch.end = g_watch.begin + bytes;
            g_watch.page = reinterpret_cast<uint8_t *>(reinterpret_cast<uintptr_t>(g_watch.begin) & ~uintptr_t(0xFFF));
            g_watch.active = true;
            std::fprintf(stderr, "[hwwatch] watching guest 0x%07x + %u bytes\n", address, bytes);
            protect(PAGE_READONLY); })
            .detach();
    }
#else
    void startFromEnvironment(uint8_t *) {}
#endif
}
