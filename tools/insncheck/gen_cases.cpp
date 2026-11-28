// Instruction translation checker, stage 1: run ps2recomp's real decoder and code generator over random
// encodings of every register-only EE instruction (ALU, HI/LO, SA, MMI, FPU, VU0 macro) and write one C++
// function per encoding (cases.inc) plus a manifest (cases.txt: index, raw word, mnemonic).
//
// usage: gen_cases <out_dir> [encodings_per_op]
#include "ps2recomp/code_generator.h"
#include "ps2recomp/r5900_decoder.h"
#include "ps2recomp/instructions.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace ps2recomp;

namespace
{
    enum : uint32_t
    {
        F_RS = 1u << 0,   // bits 21-25
        F_RT = 1u << 1,   // bits 16-20
        F_RD = 1u << 2,   // bits 11-15
        F_SA = 1u << 3,   // bits 6-10
        F_IMM = 1u << 4,  // bits 0-15
        F_DEST = 1u << 5, // COP2 dest mask, bits 21-24 (never 0)
        F_FSF = 1u << 6,  // bits 21-22
        F_FTF = 1u << 7,  // bits 23-24
        F_MEM = 1u << 8,  // load/store: rs is the base (the runner points it at a RAM window), small offset
    };
    // Offset alignment for memory ops, stored in bits 12-15 of the field word.
    constexpr uint32_t align(uint32_t bytes) { return F_MEM | ((bytes - 1u) << 12); }

    struct OpSpec
    {
        const char *name;
        uint32_t base;
        uint32_t fields;
    };

    constexpr uint32_t special(uint32_t funct) { return funct; }
    constexpr uint32_t itype(uint32_t op) { return op << 26; }
    constexpr uint32_t regimm(uint32_t rt) { return (1u << 26) | (rt << 16); }
    constexpr uint32_t mmi(uint32_t funct) { return (0x1Cu << 26) | funct; }
    constexpr uint32_t mmiSub(uint32_t group, uint32_t sub) { return (0x1Cu << 26) | (sub << 6) | group; }
    constexpr uint32_t cop1(uint32_t fmt, uint32_t funct) { return (0x11u << 26) | (fmt << 21) | funct; }
    constexpr uint32_t cop2Move(uint32_t rs) { return (0x12u << 26) | (rs << 21); }
    constexpr uint32_t vu1(uint32_t funct) { return (0x12u << 26) | (1u << 25) | funct; }
    constexpr uint32_t vu2(uint32_t op) { return (0x12u << 26) | (1u << 25) | ((op >> 2) << 6) | 0x3Cu | (op & 3u); }

    const OpSpec kOps[] = {
        // SPECIAL
        {"sll", special(0x00), F_RT | F_RD | F_SA},
        {"srl", special(0x02), F_RT | F_RD | F_SA},
        {"sra", special(0x03), F_RT | F_RD | F_SA},
        {"sllv", special(0x04), F_RS | F_RT | F_RD},
        {"srlv", special(0x06), F_RS | F_RT | F_RD},
        {"srav", special(0x07), F_RS | F_RT | F_RD},
        {"movz", special(0x0A), F_RS | F_RT | F_RD},
        {"movn", special(0x0B), F_RS | F_RT | F_RD},
        {"mfhi", special(0x10), F_RD},
        {"mthi", special(0x11), F_RS},
        {"mflo", special(0x12), F_RD},
        {"mtlo", special(0x13), F_RS},
        {"dsllv", special(0x14), F_RS | F_RT | F_RD},
        {"dsrlv", special(0x16), F_RS | F_RT | F_RD},
        {"dsrav", special(0x17), F_RS | F_RT | F_RD},
        {"mult", special(0x18), F_RS | F_RT | F_RD},
        {"multu", special(0x19), F_RS | F_RT | F_RD},
        {"div", special(0x1A), F_RS | F_RT},
        {"divu", special(0x1B), F_RS | F_RT},
        {"addu", special(0x21), F_RS | F_RT | F_RD},
        {"subu", special(0x23), F_RS | F_RT | F_RD},
        {"and", special(0x24), F_RS | F_RT | F_RD},
        {"or", special(0x25), F_RS | F_RT | F_RD},
        {"xor", special(0x26), F_RS | F_RT | F_RD},
        {"nor", special(0x27), F_RS | F_RT | F_RD},
        {"mfsa", special(0x28), F_RD},
        {"mtsa", special(0x29), F_RS},
        {"slt", special(0x2A), F_RS | F_RT | F_RD},
        {"sltu", special(0x2B), F_RS | F_RT | F_RD},
        {"daddu", special(0x2D), F_RS | F_RT | F_RD},
        {"dsubu", special(0x2F), F_RS | F_RT | F_RD},
        {"dsll", special(0x38), F_RT | F_RD | F_SA},
        {"dsrl", special(0x3A), F_RT | F_RD | F_SA},
        {"dsra", special(0x3B), F_RT | F_RD | F_SA},
        {"dsll32", special(0x3C), F_RT | F_RD | F_SA},
        {"dsrl32", special(0x3E), F_RT | F_RD | F_SA},
        {"dsra32", special(0x3F), F_RT | F_RD | F_SA},
        // Loads and stores (base register = rs, aligned offsets where the instruction requires them)
        {"lb", itype(0x20), F_RS | F_RT | align(1)},
        {"lh", itype(0x21), F_RS | F_RT | align(2)},
        {"lwl", itype(0x22), F_RS | F_RT | align(1)},
        {"lw", itype(0x23), F_RS | F_RT | align(4)},
        {"lbu", itype(0x24), F_RS | F_RT | align(1)},
        {"lhu", itype(0x25), F_RS | F_RT | align(2)},
        {"lwr", itype(0x26), F_RS | F_RT | align(1)},
        {"lwu", itype(0x27), F_RS | F_RT | align(4)},
        {"sb", itype(0x28), F_RS | F_RT | align(1)},
        {"sh", itype(0x29), F_RS | F_RT | align(2)},
        {"swl", itype(0x2A), F_RS | F_RT | align(1)},
        {"sw", itype(0x2B), F_RS | F_RT | align(4)},
        {"sdl", itype(0x2C), F_RS | F_RT | align(1)},
        {"sdr", itype(0x2D), F_RS | F_RT | align(1)},
        {"swr", itype(0x2E), F_RS | F_RT | align(1)},
        {"ldl", itype(0x1A), F_RS | F_RT | align(1)},
        {"ldr", itype(0x1B), F_RS | F_RT | align(1)},
        {"lq", itype(0x1E), F_RS | F_RT | align(1)},
        {"sq", itype(0x1F), F_RS | F_RT | align(1)},
        {"ld", itype(0x37), F_RS | F_RT | align(8)},
        {"sd", itype(0x3F), F_RS | F_RT | align(8)},
        {"lwc1", itype(0x31), F_RS | F_RT | align(4)},
        {"swc1", itype(0x39), F_RS | F_RT | align(4)},
        {"lqc2", itype(0x36), F_RS | F_RT | align(1)},
        {"sqc2", itype(0x3E), F_RS | F_RT | align(1)},
        // I-type
        {"addiu", itype(0x09), F_RS | F_RT | F_IMM},
        {"slti", itype(0x0A), F_RS | F_RT | F_IMM},
        {"sltiu", itype(0x0B), F_RS | F_RT | F_IMM},
        {"andi", itype(0x0C), F_RS | F_RT | F_IMM},
        {"ori", itype(0x0D), F_RS | F_RT | F_IMM},
        {"xori", itype(0x0E), F_RS | F_RT | F_IMM},
        {"lui", itype(0x0F), F_RT | F_IMM},
        {"daddiu", itype(0x19), F_RS | F_RT | F_IMM},
        // REGIMM
        {"mtsab", regimm(0x18), F_RS | F_IMM},
        {"mtsah", regimm(0x19), F_RS | F_IMM},
        // MMI
        {"madd", mmi(0x00), F_RS | F_RT | F_RD},
        {"maddu", mmi(0x01), F_RS | F_RT | F_RD},
        {"plzcw", mmi(0x04), F_RS | F_RD},
        {"mfhi1", mmi(0x10), F_RD},
        {"mthi1", mmi(0x11), F_RS},
        {"mflo1", mmi(0x12), F_RD},
        {"mtlo1", mmi(0x13), F_RS},
        {"mult1", mmi(0x18), F_RS | F_RT | F_RD},
        {"multu1", mmi(0x19), F_RS | F_RT | F_RD},
        {"div1", mmi(0x1A), F_RS | F_RT},
        {"divu1", mmi(0x1B), F_RS | F_RT},
        {"madd1", mmi(0x20), F_RS | F_RT | F_RD},
        {"maddu1", mmi(0x21), F_RS | F_RT | F_RD},
        {"pmfhl.lw", mmiSub(0x30, 0), F_RD},
        {"pmfhl.uw", mmiSub(0x30, 1), F_RD},
        {"pmfhl.slw", mmiSub(0x30, 2), F_RD},
        {"pmfhl.lh", mmiSub(0x30, 3), F_RD},
        {"pmfhl.sh", mmiSub(0x30, 4), F_RD},
        {"pmthl.lw", mmiSub(0x31, 0), F_RS},
        {"psllh", mmi(0x34), F_RT | F_RD | F_SA},
        {"psrlh", mmi(0x36), F_RT | F_RD | F_SA},
        {"psrah", mmi(0x37), F_RT | F_RD | F_SA},
        {"psllw", mmi(0x3C), F_RT | F_RD | F_SA},
        {"psrlw", mmi(0x3E), F_RT | F_RD | F_SA},
        {"psraw", mmi(0x3F), F_RT | F_RD | F_SA},
        // MMI0
        {"paddw", mmiSub(0x08, 0x00), F_RS | F_RT | F_RD},
        {"psubw", mmiSub(0x08, 0x01), F_RS | F_RT | F_RD},
        {"pcgtw", mmiSub(0x08, 0x02), F_RS | F_RT | F_RD},
        {"pmaxw", mmiSub(0x08, 0x03), F_RS | F_RT | F_RD},
        {"paddh", mmiSub(0x08, 0x04), F_RS | F_RT | F_RD},
        {"psubh", mmiSub(0x08, 0x05), F_RS | F_RT | F_RD},
        {"pcgth", mmiSub(0x08, 0x06), F_RS | F_RT | F_RD},
        {"pmaxh", mmiSub(0x08, 0x07), F_RS | F_RT | F_RD},
        {"paddb", mmiSub(0x08, 0x08), F_RS | F_RT | F_RD},
        {"psubb", mmiSub(0x08, 0x09), F_RS | F_RT | F_RD},
        {"pcgtb", mmiSub(0x08, 0x0A), F_RS | F_RT | F_RD},
        {"paddsw", mmiSub(0x08, 0x10), F_RS | F_RT | F_RD},
        {"psubsw", mmiSub(0x08, 0x11), F_RS | F_RT | F_RD},
        {"pextlw", mmiSub(0x08, 0x12), F_RS | F_RT | F_RD},
        {"ppacw", mmiSub(0x08, 0x13), F_RS | F_RT | F_RD},
        {"paddsh", mmiSub(0x08, 0x14), F_RS | F_RT | F_RD},
        {"psubsh", mmiSub(0x08, 0x15), F_RS | F_RT | F_RD},
        {"pextlh", mmiSub(0x08, 0x16), F_RS | F_RT | F_RD},
        {"ppach", mmiSub(0x08, 0x17), F_RS | F_RT | F_RD},
        {"paddsb", mmiSub(0x08, 0x18), F_RS | F_RT | F_RD},
        {"psubsb", mmiSub(0x08, 0x19), F_RS | F_RT | F_RD},
        {"pextlb", mmiSub(0x08, 0x1A), F_RS | F_RT | F_RD},
        {"ppacb", mmiSub(0x08, 0x1B), F_RS | F_RT | F_RD},
        {"pext5", mmiSub(0x08, 0x1E), F_RT | F_RD},
        {"ppac5", mmiSub(0x08, 0x1F), F_RT | F_RD},
        // MMI1
        {"pabsw", mmiSub(0x28, 0x01), F_RT | F_RD},
        {"pceqw", mmiSub(0x28, 0x02), F_RS | F_RT | F_RD},
        {"pminw", mmiSub(0x28, 0x03), F_RS | F_RT | F_RD},
        {"padsbh", mmiSub(0x28, 0x04), F_RS | F_RT | F_RD},
        {"pabsh", mmiSub(0x28, 0x05), F_RT | F_RD},
        {"pceqh", mmiSub(0x28, 0x06), F_RS | F_RT | F_RD},
        {"pminh", mmiSub(0x28, 0x07), F_RS | F_RT | F_RD},
        {"pceqb", mmiSub(0x28, 0x0A), F_RS | F_RT | F_RD},
        {"padduw", mmiSub(0x28, 0x10), F_RS | F_RT | F_RD},
        {"psubuw", mmiSub(0x28, 0x11), F_RS | F_RT | F_RD},
        {"pextuw", mmiSub(0x28, 0x12), F_RS | F_RT | F_RD},
        {"padduh", mmiSub(0x28, 0x14), F_RS | F_RT | F_RD},
        {"psubuh", mmiSub(0x28, 0x15), F_RS | F_RT | F_RD},
        {"pextuh", mmiSub(0x28, 0x16), F_RS | F_RT | F_RD},
        {"paddub", mmiSub(0x28, 0x18), F_RS | F_RT | F_RD},
        {"psubub", mmiSub(0x28, 0x19), F_RS | F_RT | F_RD},
        {"pextub", mmiSub(0x28, 0x1A), F_RS | F_RT | F_RD},
        {"qfsrv", mmiSub(0x28, 0x1B), F_RS | F_RT | F_RD},
        // MMI2
        {"pmaddw", mmiSub(0x09, 0x00), F_RS | F_RT | F_RD},
        {"psllvw", mmiSub(0x09, 0x02), F_RS | F_RT | F_RD},
        {"psrlvw", mmiSub(0x09, 0x03), F_RS | F_RT | F_RD},
        {"pmsubw", mmiSub(0x09, 0x04), F_RS | F_RT | F_RD},
        {"pmfhi", mmiSub(0x09, 0x08), F_RD},
        {"pmflo", mmiSub(0x09, 0x09), F_RD},
        {"pinth", mmiSub(0x09, 0x0A), F_RS | F_RT | F_RD},
        {"pmultw", mmiSub(0x09, 0x0C), F_RS | F_RT | F_RD},
        {"pdivw", mmiSub(0x09, 0x0D), F_RS | F_RT},
        {"pcpyld", mmiSub(0x09, 0x0E), F_RS | F_RT | F_RD},
        {"pmaddh", mmiSub(0x09, 0x10), F_RS | F_RT | F_RD},
        {"phmadh", mmiSub(0x09, 0x11), F_RS | F_RT | F_RD},
        {"pand", mmiSub(0x09, 0x12), F_RS | F_RT | F_RD},
        {"pxor", mmiSub(0x09, 0x13), F_RS | F_RT | F_RD},
        {"pmsubh", mmiSub(0x09, 0x14), F_RS | F_RT | F_RD},
        {"phmsbh", mmiSub(0x09, 0x15), F_RS | F_RT | F_RD},
        {"pexeh", mmiSub(0x09, 0x1A), F_RT | F_RD},
        {"prevh", mmiSub(0x09, 0x1B), F_RT | F_RD},
        {"pmulth", mmiSub(0x09, 0x1C), F_RS | F_RT | F_RD},
        {"pexew", mmiSub(0x09, 0x1E), F_RT | F_RD},
        {"prot3w", mmiSub(0x09, 0x1F), F_RT | F_RD},
        // MMI3
        {"pmadduw", mmiSub(0x29, 0x00), F_RS | F_RT | F_RD},
        {"psravw", mmiSub(0x29, 0x03), F_RS | F_RT | F_RD},
        {"pmthi", mmiSub(0x29, 0x08), F_RS},
        {"pmtlo", mmiSub(0x29, 0x09), F_RS},
        {"pinteh", mmiSub(0x29, 0x0A), F_RS | F_RT | F_RD},
        {"pmultuw", mmiSub(0x29, 0x0C), F_RS | F_RT | F_RD},
        {"pdivuw", mmiSub(0x29, 0x0D), F_RS | F_RT},
        {"pcpyud", mmiSub(0x29, 0x0E), F_RS | F_RT | F_RD},
        {"por", mmiSub(0x29, 0x12), F_RS | F_RT | F_RD},
        {"pnor", mmiSub(0x29, 0x13), F_RS | F_RT | F_RD},
        {"pexch", mmiSub(0x29, 0x1A), F_RT | F_RD},
        {"pcpyh", mmiSub(0x29, 0x1B), F_RT | F_RD},
        {"pexcw", mmiSub(0x29, 0x1E), F_RT | F_RD},
        // COP1 (fields: ft = RT, fs = RD, fd = SA)
        {"mfc1", cop1(0x00, 0), F_RT | F_RD},
        {"mtc1", cop1(0x04, 0), F_RT | F_RD},
        {"add.s", cop1(0x10, 0x00), F_RT | F_RD | F_SA},
        {"sub.s", cop1(0x10, 0x01), F_RT | F_RD | F_SA},
        {"mul.s", cop1(0x10, 0x02), F_RT | F_RD | F_SA},
        {"div.s", cop1(0x10, 0x03), F_RT | F_RD | F_SA},
        {"sqrt.s", cop1(0x10, 0x04), F_RT | F_SA},
        {"abs.s", cop1(0x10, 0x05), F_RD | F_SA},
        {"mov.s", cop1(0x10, 0x06), F_RD | F_SA},
        {"neg.s", cop1(0x10, 0x07), F_RD | F_SA},
        {"rsqrt.s", cop1(0x10, 0x16), F_RT | F_RD | F_SA},
        {"adda.s", cop1(0x10, 0x18), F_RT | F_RD},
        {"suba.s", cop1(0x10, 0x19), F_RT | F_RD},
        {"mula.s", cop1(0x10, 0x1A), F_RT | F_RD},
        {"madd.s", cop1(0x10, 0x1C), F_RT | F_RD | F_SA},
        {"msub.s", cop1(0x10, 0x1D), F_RT | F_RD | F_SA},
        {"madda.s", cop1(0x10, 0x1E), F_RT | F_RD},
        {"msuba.s", cop1(0x10, 0x1F), F_RT | F_RD},
        {"cvt.w.s", cop1(0x10, 0x24), F_RD | F_SA},
        {"max.s", cop1(0x10, 0x28), F_RT | F_RD | F_SA},
        {"min.s", cop1(0x10, 0x29), F_RT | F_RD | F_SA},
        {"c.f.s", cop1(0x10, 0x30), F_RT | F_RD},
        {"c.eq.s", cop1(0x10, 0x32), F_RT | F_RD},
        {"c.lt.s", cop1(0x10, 0x34), F_RT | F_RD},
        {"c.le.s", cop1(0x10, 0x36), F_RT | F_RD},
        {"cvt.s.w", cop1(0x14, 0x20), F_RD | F_SA},
        // COP2 moves
        {"qmfc2", cop2Move(0x01), F_RT | F_RD},
        {"qmtc2", cop2Move(0x05), F_RT | F_RD},
        // VU0 macro, special1 (ft = RT, fs = RD, fd = SA)
        {"vaddbc", vu1(0x00), F_DEST | F_RT | F_RD | F_SA},
        {"vsubbc", vu1(0x04), F_DEST | F_RT | F_RD | F_SA},
        {"vmaddbc", vu1(0x08), F_DEST | F_RT | F_RD | F_SA},
        {"vmsubbc", vu1(0x0C), F_DEST | F_RT | F_RD | F_SA},
        {"vmaxbc", vu1(0x10), F_DEST | F_RT | F_RD | F_SA},
        {"vminibc", vu1(0x14), F_DEST | F_RT | F_RD | F_SA},
        {"vmulbc", vu1(0x18), F_DEST | F_RT | F_RD | F_SA},
        {"vmulq", vu1(0x1C), F_DEST | F_RD | F_SA},
        {"vmaxi", vu1(0x1D), F_DEST | F_RD | F_SA},
        {"vmuli", vu1(0x1E), F_DEST | F_RD | F_SA},
        {"vminii", vu1(0x1F), F_DEST | F_RD | F_SA},
        {"vaddq", vu1(0x20), F_DEST | F_RD | F_SA},
        {"vmaddq", vu1(0x21), F_DEST | F_RD | F_SA},
        {"vaddi", vu1(0x22), F_DEST | F_RD | F_SA},
        {"vmaddi", vu1(0x23), F_DEST | F_RD | F_SA},
        {"vsubq", vu1(0x24), F_DEST | F_RD | F_SA},
        {"vmsubq", vu1(0x25), F_DEST | F_RD | F_SA},
        {"vsubi", vu1(0x26), F_DEST | F_RD | F_SA},
        {"vmsubi", vu1(0x27), F_DEST | F_RD | F_SA},
        {"vadd", vu1(0x28), F_DEST | F_RT | F_RD | F_SA},
        {"vmadd", vu1(0x29), F_DEST | F_RT | F_RD | F_SA},
        {"vmul", vu1(0x2A), F_DEST | F_RT | F_RD | F_SA},
        {"vmax", vu1(0x2B), F_DEST | F_RT | F_RD | F_SA},
        {"vsub", vu1(0x2C), F_DEST | F_RT | F_RD | F_SA},
        {"vmsub", vu1(0x2D), F_DEST | F_RT | F_RD | F_SA},
        {"vopmsub", vu1(0x2E), F_DEST | F_RT | F_RD | F_SA},
        {"vmini", vu1(0x2F), F_DEST | F_RT | F_RD | F_SA},
        {"viadd", vu1(0x30), F_RT | F_RD | F_SA},
        {"visub", vu1(0x31), F_RT | F_RD | F_SA},
        {"viaddi", vu1(0x32), F_RT | F_RD | F_SA},
        {"viand", vu1(0x34), F_RT | F_RD | F_SA},
        {"vior", vu1(0x35), F_RT | F_RD | F_SA},
        // VU0 macro, special2 (ft = RT, fs = RD)
        {"vaddabc", vu2(0x00), F_DEST | F_RT | F_RD},
        {"vsubabc", vu2(0x04), F_DEST | F_RT | F_RD},
        {"vmaddabc", vu2(0x08), F_DEST | F_RT | F_RD},
        {"vmsubabc", vu2(0x0C), F_DEST | F_RT | F_RD},
        {"vitof0", vu2(0x10), F_DEST | F_RT | F_RD},
        {"vitof4", vu2(0x11), F_DEST | F_RT | F_RD},
        {"vitof12", vu2(0x12), F_DEST | F_RT | F_RD},
        {"vitof15", vu2(0x13), F_DEST | F_RT | F_RD},
        {"vftoi0", vu2(0x14), F_DEST | F_RT | F_RD},
        {"vftoi4", vu2(0x15), F_DEST | F_RT | F_RD},
        {"vftoi12", vu2(0x16), F_DEST | F_RT | F_RD},
        {"vftoi15", vu2(0x17), F_DEST | F_RT | F_RD},
        {"vmulabc", vu2(0x18), F_DEST | F_RT | F_RD},
        {"vmulaq", vu2(0x1C), F_DEST | F_RD},
        {"vabs", vu2(0x1D), F_DEST | F_RT | F_RD},
        {"vmulai", vu2(0x1E), F_DEST | F_RD},
        {"vaddaq", vu2(0x20), F_DEST | F_RD},
        {"vmaddaq", vu2(0x21), F_DEST | F_RD},
        {"vaddai", vu2(0x22), F_DEST | F_RD},
        {"vmaddai", vu2(0x23), F_DEST | F_RD},
        {"vsubaq", vu2(0x24), F_DEST | F_RD},
        {"vmsubaq", vu2(0x25), F_DEST | F_RD},
        {"vsubai", vu2(0x26), F_DEST | F_RD},
        {"vmsubai", vu2(0x27), F_DEST | F_RD},
        {"vadda", vu2(0x28), F_DEST | F_RT | F_RD},
        {"vmadda", vu2(0x29), F_DEST | F_RT | F_RD},
        {"vmula", vu2(0x2A), F_DEST | F_RT | F_RD},
        {"vsuba", vu2(0x2C), F_DEST | F_RT | F_RD},
        {"vmsuba", vu2(0x2D), F_DEST | F_RT | F_RD},
        {"vopmula", vu2(0x2E), F_DEST | F_RT | F_RD},
        {"vmove", vu2(0x30), F_DEST | F_RT | F_RD},
        {"vmr32", vu2(0x31), F_DEST | F_RT | F_RD},
        {"vdiv", vu2(0x38), F_FSF | F_FTF | F_RT | F_RD},
        {"vsqrt", vu2(0x39), F_FTF | F_RT},
        {"vrsqrt", vu2(0x3A), F_FSF | F_FTF | F_RT | F_RD},
        {"vmtir", vu2(0x3C), F_FSF | F_RT | F_RD},
        {"vmfir", vu2(0x3D), F_DEST | F_RT | F_RD},
    };

    uint32_t randomEncoding(const OpSpec &op, std::mt19937 &rng, int variant)
    {
        auto reg = [&](bool nonZero)
        {
            // Prefer distinct registers, but sometimes alias source and destination.
            uint32_t r = rng() % 32u;
            if (nonZero && r == 0u)
                r = 1u + rng() % 31u;
            return r;
        };
        uint32_t raw = op.base;
        const bool isCop2Vector = (op.base >> 26) == 0x12u;
        const bool aliasVariant = (variant % 4) == 3;
        uint32_t rs = reg(false), rt = reg(true), rd = reg(true), sa = rng() % 32u;
        if (aliasVariant)
            rd = rt;
        if (op.fields & F_RS)
            raw |= rs << 21;
        if (op.fields & F_RT)
            raw |= rt << 16;
        if (op.fields & F_RD)
            raw |= (isCop2Vector && (op.fields & F_SA) == 0u ? rd : rd) << 11;
        if (op.fields & F_SA)
        {
            if (isCop2Vector)
                sa = 1u + rng() % 31u; // fd: never vf0 (writes to it are ignored by hardware)
            raw |= sa << 6;
        }
        if (op.fields & F_IMM)
            raw |= rng() & 0xFFFFu;
        if (op.fields & F_MEM)
        {
            const uint32_t alignMask = (op.fields >> 12) & 0xFu;
            int32_t offset = static_cast<int32_t>(rng() % 128u) - 64;
            offset &= ~static_cast<int32_t>(alignMask);
            raw |= static_cast<uint32_t>(offset) & 0xFFFFu;
            if (((raw >> 21) & 31u) == 0u)
                raw |= (1u + rng() % 31u) << 21; // base register must not be r0
        }
        if (op.fields & F_DEST)
            raw |= (1u + rng() % 15u) << 21;
        if (op.fields & F_FSF)
            raw |= (rng() % 4u) << 21;
        if (op.fields & F_FTF)
            raw |= (rng() % 4u) << 23;
        const std::string name = op.name;
        // VI registers are vi0-vi15: real code never puts 16-31 in an integer-register field.
        if (name == "viadd" || name == "visub" || name == "viand" || name == "vior")
            raw &= ~((1u << 20) | (1u << 15) | (1u << 10));
        else if (name == "viaddi")
            raw &= ~((1u << 20) | (1u << 15));
        else if (name == "vmtir")
            raw &= ~(1u << 20);
        else if (name == "vmfir")
            raw &= ~(1u << 15);
        // Broadcast variants: random field in bits 0-1 (special1 bc ops and special2 bc ops).
        if (name.size() > 2 && name.compare(name.size() - 2, 2, "bc") == 0)
            raw |= rng() % 4u;
        return raw;
    }
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: gen_cases <out_dir> [encodings_per_op]\n");
        return 1;
    }
    const std::string outDir = argv[1];
    const int perOp = argc > 2 ? std::atoi(argv[2]) : 8;

    R5900Decoder decoder;
    std::vector<Symbol> symbols;
    std::vector<Section> sections;
    CodeGenerator gen(symbols, sections);
    gen.setEmitInstructionComments(false);

    std::ofstream cases(outDir + "/cases.inc");
    std::ofstream manifest(outDir + "/cases.txt");
    std::mt19937 rng(0x5EEDu);
    std::vector<std::pair<uint32_t, std::string>> table;
    std::vector<bool> memFlags;
    int index = 0;
    for (const OpSpec &op : kOps)
    {
        for (int v = 0; v < perOp; ++v)
        {
            const uint32_t raw = randomEncoding(op, rng, v);
            Instruction inst = decoder.decodeInstruction(0x00100000u, raw);
            std::string code;
            try
            {
                code = gen.translateInstruction(inst);
            }
            catch (const std::exception &e)
            {
                code = std::string("/* translate threw: ") + e.what() + " */";
            }
            cases << "// " << op.name << " raw=0x" << std::hex << raw << std::dec << "\n";
            cases << "static void case_" << index << "(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)\n{\n"
                  << "    (void)rdram; (void)runtime;\n    " << code << "\n}\n";
            manifest << index << " " << std::hex << raw << std::dec << " " << op.name << "\n";
            table.emplace_back(raw, op.name);
            memFlags.push_back((op.fields & F_MEM) != 0u);
            ++index;
        }
    }
    cases << "struct GeneratedCase { uint32_t raw; const char *name; void (*fn)(uint8_t *, R5900Context *, PS2Runtime *); bool mem; };\n";
    cases << "static const GeneratedCase kGeneratedCases[] = {\n";
    for (int i = 0; i < index; ++i)
        cases << "    {0x" << std::hex << table[i].first << std::dec << "u, \"" << table[i].second << "\", &case_" << i << ", "
              << (memFlags[i] ? "true" : "false") << "},\n";
    cases << "};\n";
    std::printf("%d cases written to %s\n", index, outDir.c_str());
    return 0;
}
