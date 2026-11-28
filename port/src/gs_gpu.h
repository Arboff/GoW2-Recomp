// The GPU renderer: the PS2's Graphics Synthesizer emulated in Vulkan compute by paraLLEl-GS
// (https://github.com/Arntzen-Software/parallel-gs, LGPL-3.0+). Built with -DGOW2_PARALLEL_GS=ON.
#pragma once

#include <memory>
#include <string>

struct GSRegisters;
class GSRasterBackend;

namespace gow2::gpu
{
    // A GS backend that consumes the raw GIF stream on the GPU. Returns null, with the reason in `error`, if
    // this build has no paraLLEl-GS or the GPU can't run it.
    std::unique_ptr<GSRasterBackend> createBackend(const GSRegisters *privRegs, std::string &error);
}
