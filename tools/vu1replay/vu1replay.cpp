// Offline VU1 replayer: restores a PS2X_VU1_ZEROW_DUMP capture (data memory, code, registers and flags at the
// start of the run), runs the same VU1 interpreter as the game, and decodes what XGKICK sends to the GS.
//
// usage: vu1replay <capture_dir>
//        vu1replay --diff <vu1mm_NN.bin>...   (recompiler vs interpreter; see README.md)
// Reads vu1_zw.txt / vu1_zw_data.bin / vu1_zw_code.bin from <capture_dir>. Prints every triangle with its
// vertices' Q and ADC (draw kick) bits. Set PS2X_VU1_EXEC_TRACE=0,2 to also log every instruction pair with
// VI registers and clip/MAC flags to vu1_exec.txt.
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "runtime/ps2_vu1_jit.h"
#include "vu/ps2_vu1_detail.h"
#include "runtime/gs/gs_frontend.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "ps2_runtime.h"

// The runtime library expects the recompiled game's function table; the replayer has no game code.
extern const uint32_t g_ps2RecompiledFunctionTableBase = 0x00000000u;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = 4u;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = 1u;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[1] = {};

namespace
{
    std::vector<uint8_t> readFile(const std::string &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    struct Vertex
    {
        float s, t, q;
        int x, y;
        uint32_t z;
        bool adc;
    };

    // Decodes PACKED GIF packets: ST / RGBAQ / XYZ2 / XYZF2, and prints each drawn triangle-strip triangle.
    void decodePacket(const uint8_t *data, uint32_t size, uint32_t packetIndex)
    {
        uint32_t offset = 0;
        std::vector<Vertex> verts;
        float s = 0, t = 0, q = 1;
        while (offset + 16u <= size)
        {
            uint64_t lo = 0, hi = 0;
            std::memcpy(&lo, data + offset, 8);
            std::memcpy(&hi, data + offset + 8, 8);
            offset += 16;
            const uint32_t nloop = lo & 0x7FFF, flg = (lo >> 58) & 3;
            uint32_t nreg = (lo >> 60) & 0xF;
            if (!nreg)
                nreg = 16;
            std::printf("packet %u: GIFtag nloop=%u flg=%u nreg=%u regs=%llx prim=%llx pre=%llu eop=%llu\n", packetIndex, nloop,
                        flg, nreg, (unsigned long long)hi, (unsigned long long)((lo >> 47) & 0x7FF),
                        (unsigned long long)((lo >> 46) & 1), (unsigned long long)((lo >> 15) & 1));
            if (flg != 0)
            {
                offset += flg == 1 ? ((nloop * nreg + 1) & ~1u) * 8 : nloop * 16;
                continue;
            }
            verts.clear();
            for (uint32_t loop = 0; loop < nloop; ++loop)
            {
                for (uint32_t r = 0; r < nreg && offset + 16 <= size; ++r, offset += 16)
                {
                    const uint32_t reg = (hi >> (4 * r)) & 0xF;
                    uint32_t w[4];
                    std::memcpy(w, data + offset, 16);
                    if (reg == 2)
                    {
                        std::memcpy(&s, &w[0], 4);
                        std::memcpy(&t, &w[1], 4);
                        std::memcpy(&q, &w[2], 4);
                    }
                    else if (reg == 4 || reg == 5)
                    {
                        Vertex v{s, t, q, static_cast<int>(w[0] & 0xFFFF), static_cast<int>(w[1] & 0xFFFF),
                                 reg == 4 ? (w[2] >> 4) & 0xFFFFFF : w[2], ((w[3] >> 15) & 1) != 0};
                        verts.push_back(v);
                        const size_t n = verts.size();
                        std::printf("  v%-3zu xy=%9.2f,%9.2f z=%-10u q=%-11.5g adc=%d", n - 1, v.x / 16.0 - 2048.0,
                                    v.y / 16.0 - 2048.0, v.z, v.q, v.adc);
                        if (n >= 3 && !v.adc)
                        {
                            const int behind = (verts[n - 3].q < 0) + (verts[n - 2].q < 0) + (verts[n - 1].q < 0);
                            std::printf("  DRAW tri %zu-%zu behind=%d%s", n - 3, n - 1, behind, behind ? "  <-- BAD" : "");
                        }
                        std::printf("\n");
                    }
                }
            }
            if ((lo >> 15) & 1)
                break;
        }
    }
}

namespace
{
    // --diff: replays a PS2X_VU1_VERIFY_DUMP case through the interpreter and the recompiler and reports the
    // first recompiled block after which their registers differ.
    struct Step
    {
        uint32_t pc;
        uint64_t cycle;
        VU1State state;
        std::shared_ptr<const std::vector<uint8_t>> data; // VU data memory at this point
    };

    // A copy of VU data memory, shared with the previous step while nothing has changed.
    std::shared_ptr<const std::vector<uint8_t>> snapshotData(const uint8_t *data,
                                                             const std::shared_ptr<const std::vector<uint8_t>> &previous)
    {
        if (previous && std::memcmp(previous->data(), data, PS2_VU1_DATA_SIZE) == 0)
            return previous;
        return std::make_shared<const std::vector<uint8_t>>(data, data + PS2_VU1_DATA_SIZE);
    }

    struct DiffTrace
    {
        const uint8_t *interpreterData = nullptr;
        const uint8_t *recompiledData = nullptr;
        std::vector<Step> interpreter;
        std::vector<std::pair<uint32_t, Step>> blocks; // block start pc, state after it
    };

    void onInterpreterPair(void *user, uint32_t pc, uint64_t cycle, const VU1State &state)
    {
        DiffTrace &trace = *static_cast<DiffTrace *>(user);
        const auto previous = trace.interpreter.empty() ? nullptr : trace.interpreter.back().data;
        trace.interpreter.push_back({pc, cycle, state, snapshotData(trace.interpreterData, previous)});
    }

    void onRecompiledBlock(void *user, uint32_t blockPc, uint32_t nextPc, uint64_t cycle, const VU1State &state)
    {
        DiffTrace &trace = *static_cast<DiffTrace *>(user);
        const auto previous = trace.blocks.empty() ? nullptr : trace.blocks.back().second.data;
        trace.blocks.push_back({blockPc, {nextPc, cycle, state, snapshotData(trace.recompiledData, previous)}});
    }

    bool sameWord(uint32_t a, uint32_t b)
    {
        // The interpreter saturates the exact MADD result, the recompiler the rounded one.
        const uint32_t ma = a & 0x7FFFFFFFu, mb = b & 0x7FFFFFFFu;
        return a == b || ((a ^ b) < 0x80000000u && ma >= 0x7F7FFFF0u && ma <= 0x7F7FFFFFu && mb >= 0x7F7FFFF0u &&
                          mb <= 0x7F7FFFFFu);
    }

    int compareStates(const VU1State &ref, const VU1State &jit)
    {
        int differences = 0;
        const auto vector = [&](const char *name, int index, const float *a, const float *b) {
            uint32_t x[4], y[4];
            std::memcpy(x, a, 16);
            std::memcpy(y, b, 16);
            if (sameWord(x[0], y[0]) && sameWord(x[1], y[1]) && sameWord(x[2], y[2]) && sameWord(x[3], y[3]))
                return;
            std::printf("  %s%d ref %08x %08x %08x %08x  jit %08x %08x %08x %08x\n", name, index, x[0], x[1], x[2], x[3],
                        y[0], y[1], y[2], y[3]);
            ++differences;
        };
        for (int r = 1; r < 32; ++r)
            vector("vf", r, ref.vf[r], jit.vf[r]);
        vector("acc", 0, ref.acc, jit.acc);
        for (int r = 1; r < 16; ++r)
            if (static_cast<uint16_t>(ref.vi[r]) != static_cast<uint16_t>(jit.vi[r]))
            {
                std::printf("  vi%d ref %04x jit %04x\n", r, static_cast<uint16_t>(ref.vi[r]),
                            static_cast<uint16_t>(jit.vi[r]));
                ++differences;
            }
        const auto scalar = [&](const char *name, float a, float b) {
            uint32_t x, y;
            std::memcpy(&x, &a, 4);
            std::memcpy(&y, &b, 4);
            if (!sameWord(x, y))
            {
                std::printf("  %s ref %08x jit %08x\n", name, x, y);
                ++differences;
            }
        };
        scalar("q", ref.q, jit.q);
        scalar("p", ref.p, jit.p);
        scalar("i", ref.i, jit.i);
        return differences;
    }

    int compareData(const uint8_t *ref, const uint8_t *jit)
    {
        int differences = 0;
        for (uint32_t a = 0; a < PS2_VU1_DATA_SIZE; a += 16)
        {
            uint32_t x[4], y[4];
            std::memcpy(x, ref + a, 16);
            std::memcpy(y, jit + a, 16);
            if (sameWord(x[0], y[0]) && sameWord(x[1], y[1]) && sameWord(x[2], y[2]) && sameWord(x[3], y[3]))
                continue;
            if (differences++ < 8)
                std::printf("  data 0x%03x ref %08x %08x %08x %08x  jit %08x %08x %08x %08x\n", a / 16u, x[0], x[1], x[2],
                            x[3], y[0], y[1], y[2], y[3]);
        }
        return differences;
    }

    void printPair(const uint8_t *code, uint32_t pc, const char *note)
    {
        uint32_t lower, upper;
        std::memcpy(&lower, code + (pc & 0x3FFFu), 4);
        std::memcpy(&upper, code + (pc & 0x3FFFu) + 4, 4);
        std::printf("    %04x upper=%08x lower=%08x %s\n", pc, upper, lower, note);
    }

    int runDiff(const std::string &path)
    {
        const std::vector<uint8_t> file = readFile(path);
        uint32_t sizes[3] = {};
        if (file.size() > 20 && std::memcmp(file.data(), "VU1MM001", 8) == 0)
            std::memcpy(sizes, file.data() + 8, 12);
        if (sizes[0] != sizeof(VU1State) || sizes[1] != PS2_VU1_DATA_SIZE || sizes[2] != PS2_VU1_CODE_SIZE ||
            file.size() != 20u + sizes[0] + sizes[1] + sizes[2])
        {
            std::fprintf(stderr, "not a vu1mm case from this build: %s\n", path.c_str());
            return 1;
        }
        VU1State start;
        std::memcpy(&start, file.data() + 20, sizeof(VU1State));
        const uint8_t *startData = file.data() + 20 + sizeof(VU1State);
        const uint8_t *code = startData + PS2_VU1_DATA_SIZE;
        if (FILE *out = std::fopen((path + ".code.bin").c_str(), "wb")) // for tools/debug/vudis.py
        {
            std::fwrite(code, 1, PS2_VU1_CODE_SIZE, out);
            std::fclose(out);
        }

        static PS2Memory memory;
        static bool initialized = memory.initialize();
        if (!initialized)
            return 1;
        std::memcpy(memory.getVU1Code(), code, PS2_VU1_CODE_SIZE);
        std::memcpy(memory.getVU1Data(), startData, PS2_VU1_DATA_SIZE);
        memory.setGifPacketCallback([](const uint8_t *, uint32_t) {});
        static GS gs;

        DiffTrace trace;
        std::vector<uint8_t> jitData(startData, startData + PS2_VU1_DATA_SIZE);
        trace.interpreterData = memory.getVU1Data();
        trace.recompiledData = jitData.data();
        g_vu1DebugHooks = {&onInterpreterPair, &onRecompiledBlock, &trace};

        auto interpreter = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
        interpreter->reset();
        interpreter->state() = start;
        interpreter->resume(memory.getVU1Code(), PS2_VU1_CODE_SIZE, memory.getVU1Data(), PS2_VU1_DATA_SIZE, gs, &memory,
                            start.top, start.itop, 65536);
        const VU1State reference = interpreter->state();

        VU1State jitState = start;
        Vu1Jit::PacketLog packets;
        Vu1Jit jit;
        auto decoder = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
        const bool ran = jit.run(*decoder, jitState, memory.getVU1Code(), PS2_VU1_CODE_SIZE, 0, false, jitData.data(),
                                 PS2_VU1_DATA_SIZE, gs, &memory, 65536, &packets);
        g_vu1DebugHooks = {};
        if (!ran || trace.interpreter.empty())
        {
            std::fprintf(stderr, "the recompiler refused this program\n");
            return 1;
        }

        const uint64_t base = trace.interpreter.front().cycle;
        std::printf("%s: start pc=0x%x, %zu pairs interpreted, %zu blocks recompiled\n", path.c_str(), start.pc,
                    trace.interpreter.size(), trace.blocks.size());
        const auto cycleOf = [&](size_t k) { return static_cast<unsigned long long>(trace.interpreter[k].cycle - base); };
        const auto printRange = [&](size_t from, size_t to) {
            for (size_t k = from; k < std::min(to, trace.interpreter.size()); ++k)
            {
                char note[64];
                std::snprintf(note, sizeof(note), "cycle %llu mac=%04x vi7=%04x", cycleOf(k),
                              trace.interpreter[k].state.mac, static_cast<uint16_t>(trace.interpreter[k].state.vi[7]));
                printPair(code, trace.interpreter[k].pc, note);
            }
        };
        size_t at = 0;
        size_t previousAt = 0;
        for (size_t b = 0; b + 1 < trace.blocks.size(); ++b)
        {
            const uint32_t blockPc = trace.blocks[b].first;
            const Step &after = trace.blocks[b].second;
            while (at < trace.interpreter.size() && cycleOf(at) < after.cycle)
                ++at;
            if (at == trace.interpreter.size() || cycleOf(at) != after.cycle || trace.interpreter[at].pc != after.pc)
            {
                std::printf("block %zu (pc 0x%x) ends at cycle %llu, next pc 0x%x; the interpreter has no such point:\n", b,
                            blockPc, static_cast<unsigned long long>(after.cycle), after.pc);
                printRange(previousAt, at + 3);
                return 2;
            }
            if (compareStates(trace.interpreter[at].state, after.state) +
                    compareData(trace.interpreter[at].data->data(), after.data->data()) !=
                0)
            {
                std::printf("first difference after block %zu (pc 0x%x). Interpreted pairs in that block:\n", b, blockPc);
                printRange(previousAt, at);
                std::printf("registers before the block:\n");
                const VU1State &before = trace.interpreter[previousAt].state;
                for (int r = 0; r < 32; ++r)
                {
                    uint32_t w[4];
                    std::memcpy(w, before.vf[r], 16);
                    std::printf("  vf%02d %08x %08x %08x %08x  (%g %g %g %g)\n", r, w[0], w[1], w[2], w[3], before.vf[r][0],
                                before.vf[r][1], before.vf[r][2], before.vf[r][3]);
                }
                uint32_t w[4];
                std::memcpy(w, before.acc, 16);
                std::printf("  acc  %08x %08x %08x %08x  q=%g\n", w[0], w[1], w[2], w[3], before.q);
                return 2;
            }
            previousAt = at;
        }
        std::printf("all earlier blocks match. Last block starts at cycle %llu:\n", cycleOf(previousAt));
        printRange(previousAt, previousAt + 40);
        std::printf("final state:\n");
        int differences = compareStates(reference, jitState);
        differences += compareData(memory.getVU1Data(), jitData.data());
        std::printf("  mac ref %04x jit %04x, clip ref %06x jit %06x\n", reference.mac & 0xFFFFu, jitState.mac & 0xFFFFu,
                    reference.clip, jitState.clip);
        return differences != 0 ? 2 : 0;
    }
}

int main(int argc, char **argv)
{
    if (argc > 2 && std::string(argv[1]) == "--diff")
    {
        _putenv_s("PS2X_VU1_JIT", "0"); // the interpreter is the reference
        int result = 0;
        for (int k = 2; k < argc; ++k)
            result = std::max(result, runDiff(argv[k]));
        return result;
    }
    const std::string dir = argc > 1 ? argv[1] : ".";
    std::vector<uint8_t> code = readFile(dir + "/vu1_zw_code.bin");
    std::vector<uint8_t> data = readFile(dir + "/vu1_zw_data.bin");
    std::ifstream regs(dir + "/vu1_zw.txt");
    if (code.size() != PS2_VU1_CODE_SIZE || data.size() != PS2_VU1_DATA_SIZE || !regs)
    {
        std::fprintf(stderr, "capture files missing in %s\n", dir.c_str());
        return 1;
    }

    static PS2Memory memory;
    if (!memory.initialize())
        return 1;
    std::memcpy(memory.getVU1Code(), code.data(), code.size());
    std::memcpy(memory.getVU1Data(), data.data(), data.size());
    uint32_t packets = 0;
    memory.setGifPacketCallback([&](const uint8_t *packet, uint32_t size) { decodePacket(packet, size, packets++); });

    auto vu1 = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
    vu1->reset();
    VU1State &state = vu1->state();
    uint32_t pc = 0, top = 0, itop = 0;
    std::string line;
    while (std::getline(regs, line))
    {
        unsigned r = 0, w[8] = {};
        if (std::sscanf(line.c_str(), "RUN pc=0x%x top=0x%x itop=0x%x", &pc, &top, &itop) == 3)
            continue;
        if (std::sscanf(line.c_str(), "vfx%u %x %x %x %x", &r, &w[0], &w[1], &w[2], &w[3]) == 5 && r < 32)
            std::memcpy(state.vf[r], w, 16);
        else if (std::sscanf(line.c_str(), "vi%u %x", &r, &w[0]) == 2 && r < 16)
            state.vi[r] = static_cast<int16_t>(w[0]);
        else if (std::sscanf(line.c_str(), "sx %x %x %x %x %x %x %x %x", &w[0], &w[1], &w[2], &w[3], &w[4], &w[5], &w[6], &w[7]) == 8)
        {
            std::memcpy(state.acc, w, 16);
            std::memcpy(&state.q, &w[4], 4);
            std::memcpy(&state.i, &w[5], 4);
            std::memcpy(&state.p, &w[6], 4);
            state.r = w[7];
        }
        else if (std::sscanf(line.c_str(), "flags clip=%x mac=%x status=%x", &w[0], &w[1], &w[2]) == 3)
        {
            state.clip = w[0];
            state.mac = w[1];
            state.status = w[2];
        }
        else if (line.rfind("KICK", 0) == 0)
            break;
    }
    std::printf("start pc=0x%x top=0x%x itop=0x%x clip=%06x\n", pc, top, itop, state.clip);
    if (argc > 3 && std::string(argv[2]) == "--flags")
    {
        // Experiment: replace God of War II's draw-variant flags (ITOP+69 .x), e.g. to force the clipping path.
        const uint32_t address = ((itop + 69u) & 0x3FFu) * 16u;
        uint32_t original = 0;
        std::memcpy(&original, memory.getVU1Data() + address, 4);
        const uint32_t replacement = static_cast<uint32_t>(std::strtoul(argv[3], nullptr, 0));
        std::memcpy(memory.getVU1Data() + address, &replacement, 4);
        std::printf("flags at ITOP+69 changed from 0x%04x to 0x%04x\n", original & 0xFFFF, replacement & 0xFFFF);
    }

    static GS gs; // only reached if the memory had no GIF callback
    vu1->execute(memory.getVU1Code(), PS2_VU1_CODE_SIZE, memory.getVU1Data(), PS2_VU1_DATA_SIZE, gs, &memory, pc, top, itop,
                 65536);
    std::printf("run finished at pc=0x%x, %u packets\n", state.pc, packets);
    return 0;
}
