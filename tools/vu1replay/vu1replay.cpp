// Offline VU1 replayer: restores a PS2X_VU1_ZEROW_DUMP capture (data memory, code, registers and flags at the
// start of the run), runs the same VU1 interpreter as the game, and decodes what XGKICK sends to the GS.
//
// usage: vu1replay <capture_dir>
// Reads vu1_zw.txt / vu1_zw_data.bin / vu1_zw_code.bin from <capture_dir>. Prints every triangle with its
// vertices' Q and ADC (draw kick) bits. Set PS2X_VU1_EXEC_TRACE=0,2 to also log every instruction pair with
// VI registers and clip/MAC flags to vu1_exec.txt.
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "runtime/gs/gs_frontend.h"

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

int main(int argc, char **argv)
{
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
