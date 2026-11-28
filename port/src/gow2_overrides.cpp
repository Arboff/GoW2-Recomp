// Game-specific runtime overrides for God of War II (SCES-54206).
//
// ps2recomp calls apply() from loadELF() when the ELF name, entry point and
// CRC32 all match, so these fixes never leak into another build. Boot fixes
// (function rebinding, stubbed IOP calls) collect here during bring-up.
// See docs/RESEARCH.md for the addresses behind future features (widescreen,
// cutscene skip).
#include "game_overrides.h"
#include "ps2_runtime.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace
{
    constexpr uint32_t kEntryPoint = 0x00100008u;
    constexpr uint32_t kElfCrc32 = 0xA772900Au;

    // --- GOW2_TRACE_FN=0x17EBE8,0x2A7AF8 --------------------------------------
    // Bring-up aid: wraps guest functions so every call (direct or through a
    // function pointer) logs its arguments, then runs the original code.
    struct TracedFunction
    {
        uint32_t address = 0;
        PS2Runtime::RecompiledFunction original = nullptr;
        std::atomic<uint32_t> calls{0};
    };
    std::array<TracedFunction, 16> g_traced;

    uint32_t gpr32(const R5900Context *ctx, int r)
    {
        uint32_t v;
        std::memcpy(&v, &ctx->r[r], sizeof(v));
        return v;
    }

    template <size_t N>
    void tracedTrampoline(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TracedFunction &t = g_traced[N];
        const uint32_t n = ++t.calls;
        const bool log = n <= 32 || (n & (n - 1)) == 0;
        const uint32_t a0 = gpr32(ctx, 4), a1 = gpr32(ctx, 5), a2 = gpr32(ctx, 6), a3 = gpr32(ctx, 7);
        const uint32_t ra = gpr32(ctx, 31);
        // GOW2_TRACE_PEEK=0x2D7A94: show one guest word and GS CSR around each call.
        static const uint32_t s_peek = [] {
            const char *p = std::getenv("GOW2_TRACE_PEEK");
            return p ? static_cast<uint32_t>(std::strtoul(p, nullptr, 0)) & 0x01FFFFFCu : 0u;
        }();
        uint32_t before = 0, after = 0;
        uint64_t csrBefore = 0, csrAfter = 0;
        if (s_peek)
        {
            std::memcpy(&before, rdram + s_peek, 4);
            csrBefore = runtime->memory().gs().csr.load();
        }
        t.original(rdram, ctx, runtime);
        if (s_peek)
        {
            std::memcpy(&after, rdram + s_peek, 4);
            csrAfter = runtime->memory().gs().csr.load();
        }
        // Also log whenever the result or the peeked word changes for a given
        // first argument, so rare events are not lost to the sampling above.
        static thread_local std::array<std::array<uint64_t, 8>, 16> s_last{};
        const uint64_t sig = (static_cast<uint64_t>(gpr32(ctx, 2)) << 32) | after;
        uint64_t &last = s_last[N][a0 & 7u];
        const bool changed = n > 1 && last != sig;
        last = sig;
        if (log || changed)
        {
            std::fprintf(stderr, "[trace] %08x #%u a0=%08x a1=%08x a2=%08x a3=%08x ra=%08x -> v0=%08x", t.address, n,
                         a0, a1, a2, a3, ra, gpr32(ctx, 2));
            if (s_peek)
                std::fprintf(stderr, " peek %08x->%08x csr %llx->%llx", before, after,
                             static_cast<unsigned long long>(csrBefore), static_cast<unsigned long long>(csrAfter));
            std::fprintf(stderr, "\n");
            // GOW2_TRACE_ARGDUMP=a3:64 prints the floats an argument register pointed to at entry.
            static const std::pair<int, uint32_t> s_argDump = []() -> std::pair<int, uint32_t>
            {
                const char *p = std::getenv("GOW2_TRACE_ARGDUMP");
                if (!p || p[0] != 'a' || p[1] < '0' || p[1] > '3')
                    return {-1, 0u};
                const char *colon = std::strchr(p, ':');
                return {4 + (p[1] - '0'), colon ? static_cast<uint32_t>(std::strtoul(colon + 1, nullptr, 0)) : 64u};
            }();
            if (s_argDump.first >= 0)
            {
                const uint32_t addr = (s_argDump.first == 4 ? a0 : s_argDump.first == 5 ? a1 : s_argDump.first == 6 ? a2 : a3) & 0x01FFFFFFu;
                for (uint32_t off = 0; off + 16u <= s_argDump.second && addr + off + 16u <= 0x02000000u; off += 16u)
                {
                    float v[4];
                    std::memcpy(v, rdram + addr + off, sizeof(v));
                    std::fprintf(stderr, "        [%08x] %11.5g %11.5g %11.5g %11.5g\n", addr + off, v[0], v[1], v[2], v[3]);
                }
            }
        }
    }

    template <size_t... I>
    constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(I)> makeTrampolines(std::index_sequence<I...>)
    {
        return {&tracedTrampoline<I>...};
    }
    constexpr auto kTrampolines = makeTrampolines(std::make_index_sequence<16>{});

    void installTraces(PS2Runtime &runtime)
    {
        const char *list = std::getenv("GOW2_TRACE_FN");
        if (!list)
            return;
        std::string s(list);
        size_t pos = 0, slot = 0;
        while (pos < s.size() && slot < g_traced.size())
        {
            const size_t comma = s.find(',', pos);
            const std::string item = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            pos = comma == std::string::npos ? s.size() : comma + 1;
            const uint32_t addr = static_cast<uint32_t>(std::strtoul(item.c_str(), nullptr, 0));
            PS2Runtime::RecompiledFunction original = runtime.lookupFunction(addr);
            if (!original)
            {
                std::cerr << "[trace] no function at 0x" << std::hex << addr << std::dec << std::endl;
                continue;
            }
            g_traced[slot].address = addr;
            g_traced[slot].original = original;
            runtime.registerFunction(addr, kTrampolines[slot]);
            std::cerr << "[trace] watching 0x" << std::hex << addr << std::dec << std::endl;
            ++slot;
        }
    }

    void applyGow2Pal(PS2Runtime &runtime)
    {
        std::cout << "[gow2] SCES-54206 overrides active" << std::endl;
        installTraces(runtime);
    }
}

PS2_REGISTER_GAME_OVERRIDE("God of War II (SCES-54206)", "SCES_542.06", kEntryPoint, kElfCrc32, &applyGow2Pal)
