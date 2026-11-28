// Instruction translation checker, stage 2: execute every generated case (cases.inc) on random register
// states and write before/after snapshots to results.bin for check.py to compare against its reference model.
//
// usage: run_cases <out_file> [trials_per_case]
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

// The memory cases only touch ordinary RAM (fast path); the slow path for I/O, scratchpad and VU memory is
// never taken here, so these stand-ins just stop the run if it ever is.
uint8_t PS2Runtime::Load8(uint8_t *, R5900Context *, uint32_t) { std::abort(); }
uint16_t PS2Runtime::Load16(uint8_t *, R5900Context *, uint32_t) { std::abort(); }
uint32_t PS2Runtime::Load32(uint8_t *, R5900Context *, uint32_t) { std::abort(); }
uint64_t PS2Runtime::Load64(uint8_t *, R5900Context *, uint32_t) { std::abort(); }
__m128i PS2Runtime::Load128(uint8_t *, R5900Context *, uint32_t) { std::abort(); }
void PS2Runtime::Store8(uint8_t *, R5900Context *, uint32_t, uint8_t) { std::abort(); }
void PS2Runtime::Store16(uint8_t *, R5900Context *, uint32_t, uint16_t) { std::abort(); }
void PS2Runtime::Store32(uint8_t *, R5900Context *, uint32_t, uint32_t) { std::abort(); }
void PS2Runtime::Store64(uint8_t *, R5900Context *, uint32_t, uint64_t) { std::abort(); }
void PS2Runtime::Store128(uint8_t *, R5900Context *, uint32_t, __m128i) { std::abort(); }

#include "cases.inc"

namespace
{
#pragma pack(push, 1)
    struct Snap
    {
        uint8_t gpr[32][16];
        uint64_t hi, lo, hi1, lo1;
        uint32_t sa;
        float f[32];
        float facc;
        uint32_t fcr31;
        float vf[32][4];
        uint16_t vi[16];
        float q, p, i;
        float acc[4];
        uint8_t mem[1024]; // guest RAM 0x00200000-0x002003FF, where memory cases point their base register
    };
#pragma pack(pop)
    constexpr uint32_t kMemWindow = 0x00200000u;

    void snap(const R5900Context &c, const uint8_t *rdram, Snap &s)
    {
        std::memcpy(s.mem, rdram + kMemWindow, sizeof(s.mem));
        std::memcpy(s.gpr, c.r, sizeof(s.gpr));
        s.hi = c.hi;
        s.lo = c.lo;
        s.hi1 = c.hi1;
        s.lo1 = c.lo1;
        s.sa = c.sa;
        std::memcpy(s.f, c.f, sizeof(s.f));
        s.facc = c.f_acc;
        s.fcr31 = c.fcr31;
        std::memcpy(s.vf, c.vu0_vf, sizeof(s.vf));
        std::memcpy(s.vi, c.vi, sizeof(s.vi));
        s.q = c.vu0_q;
        s.p = c.vu0_p;
        s.i = c.vu0_i;
        std::memcpy(s.acc, &c.vu0_acc, sizeof(s.acc));
    }

    float randomFloat(std::mt19937 &rng)
    {
        std::uniform_real_distribution<float> mag(-3.0f, 3.0f);
        switch (rng() % 8u)
        {
        case 0:
            return 0.0f;
        case 1:
            return static_cast<float>(static_cast<int>(rng() % 201u) - 100);
        default:
        {
            const float m = std::pow(10.0f, mag(rng));
            return (rng() & 1u) ? -m : m;
        }
        }
    }

    uint64_t randomWord64(std::mt19937 &rng)
    {
        const uint64_t a = rng(), b = rng();
        switch (rng() % 6u)
        {
        case 0: // small signed 32-bit, sign-extended
            return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(static_cast<int16_t>(a))));
        case 1: // sign-extended 32-bit
            return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(a)));
        case 2: // float bits in the low word
        {
            const float f = randomFloat(rng);
            uint32_t bits;
            std::memcpy(&bits, &f, 4);
            return (b << 32) | bits;
        }
        default:
            return (a << 32) | b;
        }
    }

    void randomize(R5900Context &c, std::mt19937 &rng)
    {
        for (int r = 0; r < 32; ++r)
        {
            uint64_t parts[2] = {randomWord64(rng), randomWord64(rng)};
            if (r == 0)
                parts[0] = parts[1] = 0;
            std::memcpy(&c.r[r], parts, 16);
        }
        c.hi = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(rng())));
        c.lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(rng())));
        c.hi1 = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(rng())));
        c.lo1 = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(rng())));
        c.sa = (rng() % 16u) * 8u;
        for (int r = 0; r < 32; ++r)
            c.f[r] = randomFloat(rng);
        c.f_acc = randomFloat(rng);
        c.fcr31 = (rng() & 1u) ? (1u << 23) : 0u;
        for (int r = 1; r < 32; ++r)
            c.vu0_vf[r] = _mm_setr_ps(randomFloat(rng), randomFloat(rng), randomFloat(rng), randomFloat(rng));
        c.vu0_vf[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        for (int r = 0; r < 16; ++r)
            c.vi[r] = r == 0 ? 0 : static_cast<uint16_t>(rng());
        c.vu0_q = std::fabs(randomFloat(rng)) + 0.5f;
        c.vu0_p = randomFloat(rng);
        c.vu0_i = randomFloat(rng);
        c.vu0_acc = _mm_setr_ps(randomFloat(rng), randomFloat(rng), randomFloat(rng), randomFloat(rng));
    }
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: run_cases <out_file> [trials_per_case]\n");
        return 1;
    }
    const int trials = argc > 2 ? std::atoi(argv[2]) : 24;
    FILE *out = std::fopen(argv[1], "wb");
    if (!out)
        return 1;
    std::vector<uint8_t> rdram(32u * 1024u * 1024u);
    std::mt19937 rng(0xC0FFEEu);
    const uint32_t count = sizeof(kGeneratedCases) / sizeof(kGeneratedCases[0]);
    for (uint32_t index = 0; index < count; ++index)
    {
        for (int t = 0; t < trials; ++t)
        {
            R5900Context ctx;
            randomize(ctx, rng);
            for (uint32_t k = 0; k < 1024u; ++k)
                rdram[kMemWindow + k] = static_cast<uint8_t>(rng());
            if (kGeneratedCases[index].mem)
            {
                const uint32_t base = (kGeneratedCases[index].raw >> 21) & 31u;
                const uint64_t addr = kMemWindow + 0x180u + 16u * (rng() % 8u);
                uint64_t parts[2];
                std::memcpy(parts, &ctx.r[base], 16);
                parts[0] = addr;
                std::memcpy(&ctx.r[base], parts, 16);
            }
            Snap before{}, after{};
            snap(ctx, rdram.data(), before);
            kGeneratedCases[index].fn(rdram.data(), &ctx, nullptr);
            snap(ctx, rdram.data(), after);
            std::fwrite(&index, 4, 1, out);
            std::fwrite(&kGeneratedCases[index].raw, 4, 1, out);
            std::fwrite(&before, sizeof(before), 1, out);
            std::fwrite(&after, sizeof(after), 1, out);
        }
    }
    std::fclose(out);
    std::printf("%u cases x %d trials, snapshot %zu bytes\n", count, trials, sizeof(Snap));
    return 0;
}
