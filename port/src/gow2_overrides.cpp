// Game-specific runtime overrides for God of War II (SCES-54206 and SCUS-97481).
//
// ps2recomp calls apply() from loadELF() when the ELF name, entry point and
// CRC32 all match, so these fixes never leak into another build. Boot fixes
// (function rebinding, stubbed IOP calls) collect here during bring-up.
// See docs/RESEARCH.md for the addresses behind future features (widescreen,
// cutscene skip).
#include "game_overrides.h"
#include "overlay.h"
#include "frame_gen.h"
#include "hwwatch.h"
#include "ps2_host_hooks.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace
{
    constexpr uint32_t kEntryPoint = 0x00100008u;
    constexpr uint32_t kElfCrc32Pal = 0xA772900Au;
    constexpr uint32_t kElfCrc32Usa = 0x6B1BFCE9u;

    // Addresses that differ between the supported executables.
    struct RegionAddresses
    {
        const char *serial;
        uint32_t gp;
        uint32_t dpadd, dpsub, dpmul, dpdiv, sin, sqrt, pow, floor, fabs;
        // Presents a finished frame; called once per game frame by the frame loop (PAL 0x186C00, USA 0x186E08).
        uint32_t flip;
        // Sends the next frame's drawing, right after the finished frame was copied into the display buffer
        // (PAL 0x14E350, USA 0x14E380).
        uint32_t nextFrameKick;
    };
    constexpr RegionAddresses kPal{"SCES-54206", 0x003037F0u,
                                   0x002C02F8u, 0x002C0350u, 0x002C03B8u, 0x002C0660u, 0x002C2D78u, 0x002C32A0u,
                                   0x002C2E70u, 0x002C5D58u, 0x002C5D00u, 0x00186A40u, 0x0014DDC8u};
    constexpr RegionAddresses kUsa{"SCUS-97481", 0x00303DF0u,
                                   0x002C0968u, 0x002C09C0u, 0x002C0A28u, 0x002C0CD0u, 0x002C33E8u, 0x002C3910u,
                                   0x002C34E0u, 0x002C63C8u, 0x002C6370u, 0x00186C48u, 0x0014DDF8u};
    const RegionAddresses *g_region = &kPal;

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

    // --- GOW2_MATHTEST=1 ------------------------------------------------------
    // Calls the game's recompiled newlib double math (and the soft-double
    // helpers it uses) with random inputs and compares with the host. Doubles
    // are passed in $a0/$a1 and returned in $v0. Stubbing sin() with the float
    // version of it once broke every rotation in the game.
    uint64_t callGuest(PS2Runtime &runtime, uint32_t address, uint64_t a0, uint64_t a1)
    {
        R5900Context context{};
        R5900Context *ctx = &context;
        SET_GPR_U64(ctx, 4, a0);
        SET_GPR_U64(ctx, 5, a1);
        SET_GPR_U64(ctx, 28, g_region->gp); // $gp
        SET_GPR_U64(ctx, 29, 0x01F00000u); // $sp: free RAM while the game has not started
        SET_GPR_U64(ctx, 31, 0x00100000u); // $ra: any address outside the callee
        ctx->pc = address;
        runtime.lookupFunction(address)(runtime.memory().getRDRAM(), ctx, &runtime);
        return GPR_U64(ctx, 2);
    }

    void runMathTest(PS2Runtime &runtime)
    {
        if (!std::getenv("GOW2_MATHTEST"))
            return;
        struct Case
        {
            const char *name;
            uint32_t address;
            double (*reference)(double, double);
            double lo, hi, lo2, hi2;
        };
        const RegionAddresses &r = *g_region;
        const Case cases[] = {
            {"dpadd", r.dpadd, [](double a, double b) { return a + b; }, -1000, 1000, -1000, 1000},
            {"dpsub", r.dpsub, [](double a, double b) { return a - b; }, -1000, 1000, -1000, 1000},
            {"dpmul", r.dpmul, [](double a, double b) { return a * b; }, -1000, 1000, -1000, 1000},
            {"dpdiv", r.dpdiv, [](double a, double b) { return a / b; }, -1000, 1000, 0.001, 1000},
            {"sin", r.sin, [](double a, double) { return std::sin(a); }, -50, 50, 0, 0},
            {"sqrt", r.sqrt, [](double a, double) { return std::sqrt(a); }, 0, 100000, 0, 0},
            {"pow", r.pow, [](double a, double b) { return std::pow(a, b); }, 0.001, 100, -4, 4},
            {"floor", r.floor, [](double a, double) { return std::floor(a); }, -100000, 100000, 0, 0},
            {"fabs", r.fabs, [](double a, double) { return std::fabs(a); }, -1000, 1000, 0, 0},
        };
        uint64_t state = 0x9E3779B97F4A7C15ull;
        auto random = [&state](double lo, double hi) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return lo + (hi - lo) * static_cast<double>(state >> 11) * (1.0 / 9007199254740992.0);
        };
        for (const Case &c : cases)
        {
            int failures = 0;
            const int trials = 20000;
            for (int i = 0; i < trials; ++i)
            {
                // Every eighth trial uses a small integer, to cover the exact special cases.
                double a = random(c.lo, c.hi), b = random(c.lo2, c.hi2);
                if (i % 8 == 0)
                {
                    a = std::floor(a / 100.0);
                    a = std::fmin(std::fmax(a, c.lo), c.hi);
                    b = c.lo2 == c.hi2 ? b : std::floor(b);
                }
                const double expected = c.reference(a, b);
                const double actual = std::bit_cast<double>(
                    callGuest(runtime, c.address, std::bit_cast<uint64_t>(a), std::bit_cast<uint64_t>(b)));
                // The soft-double code rounds like IEEE; allow a few ulps for the libm algorithms.
                const bool ok = (std::isnan(expected) && std::isnan(actual)) || expected == actual ||
                                std::fabs(actual - expected) <= 1e-9 * std::fmax(std::fabs(expected), 1.0);
                if (!ok && ++failures <= 3)
                    std::fprintf(stderr, "[mathtest] %s(%.17g, %.17g) = %.17g, expected %.17g\n", c.name, a, b, actual,
                                 expected);
            }
            std::fprintf(stderr, "[mathtest] %-6s %d/%d wrong\n", c.name, failures, trials);
        }
    }

    // The flip function presents a finished frame: the performance monitor counts the game's real frame rate there.
    PS2Runtime::RecompiledFunction g_flipOriginal = nullptr;

    void countedFlip(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        gow2::overlay::frameFlipped();
        g_flipOriginal(rdram, ctx, runtime);
    }

    void installFrameCounter(PS2Runtime &runtime)
    {
        g_flipOriginal = runtime.lookupFunction(g_region->flip);
        if (g_flipOriginal)
            runtime.registerFunction(g_region->flip, &countedFlip);
    }

    // PAL 0x14DDC8 sends the next frame's drawing. By then 0x14E350 has copied the finished frame into the display
    // buffer (the address in DISPFB never changes) and waited for it, so a new picture is up: frame generation
    // paces itself on this.
    PS2Runtime::RecompiledFunction g_nextFrameKickOriginal = nullptr;

    void signalledNextFrameKick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        gow2::framegen::gameFramePresented();
        g_nextFrameKickOriginal(rdram, ctx, runtime);
    }

    void installFrameSignal(PS2Runtime &runtime)
    {
        g_nextFrameKickOriginal = runtime.lookupFunction(g_region->nextFrameKick);
        if (g_nextFrameKickOriginal)
            runtime.registerFunction(g_region->nextFrameKick, &signalledNextFrameKick);
    }

    void applyGow2(PS2Runtime &runtime, const RegionAddresses &region)
    {
        g_region = &region;
        std::cout << "[gow2] " << region.serial << " overrides active" << std::endl;
        runMathTest(runtime);
        installFrameCounter(runtime);
        installFrameSignal(runtime);
        installTraces(runtime);
    }
}

namespace
{
    void applyGow2Pal(PS2Runtime &runtime) { applyGow2(runtime, kPal); }
    void applyGow2Usa(PS2Runtime &runtime) { applyGow2(runtime, kUsa); }
}

PS2_REGISTER_GAME_OVERRIDE("God of War II (SCES-54206)", "SCES_542.06", kEntryPoint, kElfCrc32Pal, &applyGow2Pal)
PS2_REGISTER_GAME_OVERRIDE("God of War II (SCUS-97481)", "SCUS_974.81", kEntryPoint, kElfCrc32Usa, &applyGow2Usa)

bool gow2::hwwatch::guestRegisters(uint32_t (&out)[7])
{
    const R5900Context *ee = ps2x::host::liveEeContext().load(std::memory_order_relaxed);
    if (!ee)
        return false;
    constexpr int registers[6] = {31, 2, 16, 17, 13, 29}; // ra, v0, s0, s1, t5, sp
    out[0] = ee->pc;
    for (int k = 0; k < 6; ++k)
        std::memcpy(&out[k + 1], &ee->r[registers[k]], sizeof(uint32_t));
    return true;
}
