// God of War II PC Recomp - game entry point.
//
// Reads gow2recomp.ini (written by gow2-setup), installs the host hooks for
// input and presentation, points the PS2 runtime at the user's ISO, then boots
// the recompiled executable.
#include "input.h"
#include "platform.h"
#include "profiler.h"
#include "hwwatch.h"
#include "overlay.h"
#include "video.h"
#include "frame_gen.h"

#include "gow2/paths.h"
#include "gow2/settings.h"
#include "gs_gpu.h"

#include "ps2_host_hooks.h"
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
#include <algorithm>

namespace fs = std::filesystem;

namespace
{
    // GOW2_TRACE=1: every 2 s, print what each EE thread is doing. This is the
    // quickest way to see where boot stalls without a debugger.
    std::atomic<bool> g_watchdogStop{false};

    void runWatchdog(PS2Runtime *runtime)
    {
        using namespace std::chrono_literals;
        int tick = 0;
        while (!g_watchdogStop.load())
        {
            std::this_thread::sleep_for(2s);
            if (g_watchdogStop.load())
                break;
            const EeKernelSnapshot snap = runtime->eeScheduler().snapshot();
            std::fprintf(stderr, "[watchdog t=%ds] vsync=%llu running=%d cycle=%llu threads=%zu\n", (++tick) * 2,
                         static_cast<unsigned long long>(runtime->eeScheduler().currentVSyncTick()),
                         snap.runningThreadId, static_cast<unsigned long long>(snap.eeCycle), snap.threads.size());
            {
                const auto &mem = runtime->memory();
                const auto &gs = mem.gs();
                std::fprintf(stderr, "    traffic: dma=%llu gif=%llu gsw=%llu vif=%llu dispfb1=0x%llx display1=0x%llx csr=0x%llx imr=0x%llx\n",
                             static_cast<unsigned long long>(mem.dmaStartCount()),
                             static_cast<unsigned long long>(mem.gifCopyCount()),
                             static_cast<unsigned long long>(mem.gsWriteCount()),
                             static_cast<unsigned long long>(mem.vifWriteCount()),
                             static_cast<unsigned long long>(gs.dispfb1),
                             static_cast<unsigned long long>(gs.display1),
                             static_cast<unsigned long long>(gs.csr.load()),
                             static_cast<unsigned long long>(gs.imr));
            }
            for (const auto &t : snap.threads)
                std::fprintf(stderr, "    thread %d status=%d wait=%d/%d prio=%d pc=0x%08x ra=0x%08x entry=0x%08x\n",
                             t.id, int(t.status), int(t.waitReason), t.waitId, t.currentPriority, t.pc, t.ra, t.entry);
            for (const auto &sem : snap.semaphores)
                if (sem.waiters)
                    std::fprintf(stderr, "    sema %d count=%d/%d waiters=%u\n", sem.id, sem.count, sem.maxCount, sem.waiters);
            // GOW2_RAMDUMP=1: write all 32 MB of guest RAM to ramdump_<t>.bin on
            // every tick, for offline inspection of game structures.
            if (std::getenv("GOW2_RAMDUMP"))
            {
                if (const uint8_t *ram = runtime->memory().getRDRAM())
                {
                    char name[64];
                    std::snprintf(name, sizeof(name), "ramdump_%02d.bin", tick * 2);
                    if (FILE *f = std::fopen(name, "wb"))
                    {
                        std::fwrite(ram, 1, 0x02000000u, f);
                        std::fclose(f);
                    }
                    // The 16 KB scratchpad (0x70000000) holds hot data such as camera matrices.
                    if (const uint8_t *spr = runtime->memory().getScratchpad())
                    {
                        std::snprintf(name, sizeof(name), "spr_%02d.bin", tick * 2);
                        if (FILE *f = std::fopen(name, "wb"))
                        {
                            std::fwrite(spr, 1, 0x4000u, f);
                            std::fclose(f);
                        }
                    }
                }
            }
            // GOW2_PEEK=0x2D7950,0x2D7958 prints guest words (and the word they point to).
            if (const char *peek = std::getenv("GOW2_PEEK"))
            {
                const uint8_t *ram = runtime->memory().getRDRAM();
                std::string list(peek);
                size_t pos = 0;
                while (ram && pos < list.size())
                {
                    const size_t comma = list.find(',', pos);
                    const std::string item = list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    pos = comma == std::string::npos ? list.size() : comma + 1;
                    const uint32_t addr = static_cast<uint32_t>(std::strtoul(item.c_str(), nullptr, 0)) & 0x01FFFFFCu;
                    uint32_t value = 0, deref = 0;
                    std::memcpy(&value, ram + addr, 4);
                    if ((value & 0x01FFFFFFu) + 4u <= 0x02000000u)
                        std::memcpy(&deref, ram + (value & 0x01FFFFFCu), 4);
                    std::fprintf(stderr, "    peek [0x%08x] = 0x%08x  (-> 0x%08x)\n", addr, value, deref);
                }
            }
            // Live PC histogram over ~200 ms: where the running EE thread really is.
            if (const R5900Context *live = ps2x::host::liveEeContext().load())
            {
                std::map<uint32_t, int> hist;
                for (int i = 0; i < 400; ++i)
                {
                    ++hist[live->pc];
                    std::this_thread::sleep_for(std::chrono::microseconds(500));
                }
                std::vector<std::pair<int, uint32_t>> top;
                for (const auto &[pc, n] : hist)
                    top.emplace_back(n, pc);
                std::sort(top.rbegin(), top.rend());
                std::fprintf(stderr, "    live pc:");
                for (size_t i = 0; i < top.size() && i < 24; ++i)
                    std::fprintf(stderr, " %08x(%d)", top[i].second, top[i].first);
                std::fprintf(stderr, "\n");

                // GOW2_STACK=1: heuristic backtrace. Every word in the first 1 KiB above
                // $sp that points just after a JAL in .text is a likely return address.
                if (std::getenv("GOW2_STACK"))
                {
                    const uint8_t *ram = runtime->memory().getRDRAM();
                    uint64_t spv[2];
                    std::memcpy(spv, &live->r[29], sizeof(spv));
                    const uint32_t sp = static_cast<uint32_t>(spv[0]) & 0x01FFFFF0u;
                    std::fprintf(stderr, "    stack(sp=%08x):", sp);
                    for (uint32_t off = 0; ram && off < 0x400 && sp + off + 4 <= 0x02000000u; off += 4)
                    {
                        uint32_t w = 0;
                        std::memcpy(&w, ram + sp + off, 4);
                        if (w < 0x00100008u || w >= 0x002D7780u || (w & 3u))
                            continue;
                        uint32_t prev = 0;
                        std::memcpy(&prev, ram + (w - 8u), 4); // JAL sits before its delay slot
                        if ((prev >> 26) == 3u || (prev & 0xFC00003Fu) == 0x00000009u /* JALR */)
                            std::fprintf(stderr, " +%x:%08x", off, w);
                    }
                    std::fprintf(stderr, "\n");
                }

                // GOW2_REGS=16,18,2 prints those GPRs (low 64 bits) from the live context.
                if (const char *regs = std::getenv("GOW2_REGS"))
                {
                    std::string list(regs);
                    size_t pos = 0;
                    std::fprintf(stderr, "    regs:");
                    while (pos < list.size())
                    {
                        const size_t comma = list.find(',', pos);
                        const int r = std::atoi(list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos).c_str());
                        pos = comma == std::string::npos ? list.size() : comma + 1;
                        if (r < 0 || r > 31)
                            continue;
                        uint64_t v[2];
                        std::memcpy(v, &live->r[r], sizeof(v));
                        std::fprintf(stderr, " r%d=%016llx", r, static_cast<unsigned long long>(v[0]));
                    }
                    std::fprintf(stderr, "\n");
                }
            }
            const auto iop = runtime->iopDebugSnapshot();
            std::fprintf(stderr, "    iop: modules=%u threads=%u rpcServers=%u cycles=%llu instr=%llu\n", iop.emulatorLoadedModules,
                         iop.emulatorThreads, iop.emulatorRpcServers, static_cast<unsigned long long>(iop.emulatorCycles),
                         static_cast<unsigned long long>(iop.emulatorInstructions));
            if (tick == 1)
            {
                for (const auto &svc : iop.services)
                {
                    std::fprintf(stderr, "      service %s active=%d sids:", svc.name.c_str(), svc.active ? 1 : 0);
                    for (uint32_t sid : svc.sids)
                        std::fprintf(stderr, " %08x", sid);
                    std::fprintf(stderr, "\n");
                }
            }
            const size_t firstDiag = iop.diagnostics.size() > 6 ? iop.diagnostics.size() - 6 : 0;
            for (size_t i = firstDiag; i < iop.diagnostics.size(); ++i)
                std::fprintf(stderr, "      diag: %s\n", iop.diagnostics[i].c_str());
            std::fflush(stderr);
        }
    }
}

int main(int argc, char **argv)
{
    try
    {
        fs::path iniPath = gow2::platform::executableDir() / "gow2recomp.ini";
        for (int i = 1; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--ini")
                iniPath = gow2::fromUtf8(argv[i + 1]);

        gow2::Settings settings;
        if (!gow2::loadSettings(iniPath, settings) || settings.isoPath.empty() || settings.bootElf.empty())
        {
            gow2::platform::showError("No game configured. Run gow2-setup.exe with your God of War II ISO first.\n(looked for " +
                  gow2::toUtf8(iniPath) + ")");
            return 1;
        }
        // The runtime reads this when it first advances the IOP; an explicit environment value wins.
        if (settings.realtimeAudio && !std::getenv("PS2X_IOP_REALTIME"))
            gow2::platform::setEnvironment("PS2X_IOP_REALTIME", "1");
        std::error_code ec;
        if (!fs::exists(settings.isoPath, ec))
        {
            gow2::platform::showError("The ISO from setup is missing: " + gow2::toUtf8(settings.isoPath) +
                  "\nRun gow2-setup.exe again with the new location.");
            return 1;
        }
        const fs::path elfPath = settings.gameDir / settings.bootElf;
        if (!fs::exists(elfPath, ec))
        {
            gow2::platform::showError("Boot files missing: " + gow2::toUtf8(elfPath) + "\nRun gow2-setup.exe again.");
            return 1;
        }

        // --- Host hooks -----------------------------------------------------
        gow2::input::initialize(settings);
        ps2x::host::PadHooks pad;
        pad.readPad = &gow2::input::readPad;
        pad.setRumble = &gow2::input::setRumble;
        ps2x::host::setPadHooks(pad);

        gow2::video::configure(settings);
        ps2x::host::VideoHooks video;
        video.windowWidth = settings.windowWidth;
        video.windowHeight = settings.windowHeight;
        video.windowFlags = (settings.vsync ? FLAG_VSYNC_HINT : 0u) | FLAG_WINDOW_HIGHDPI;
        video.targetFps = settings.fpsCap;
        video.onWindowCreated = &gow2::video::onWindowCreated;
        video.present = &gow2::video::present;
        // GOW2_FPS_CAP and GOW2_FRAMEGEN override [video] fps_cap and frame_gen.
        if (const char *capOverride = std::getenv("GOW2_FPS_CAP"))
        {
            settings.fpsCap = std::max(0, std::atoi(capOverride));
            video.targetFps = settings.fpsCap;
        }
        const char *frameGenOverride = std::getenv("GOW2_FRAMEGEN");
        gow2::framegen::setFpsCap(settings.fpsCap);
        gow2::framegen::setMultiplier(frameGenOverride ? gow2::parseFrameGeneration(frameGenOverride)
                                                       : settings.frameGeneration);
        video.pacePresent = &gow2::framegen::pacePresent;
        video.onShutdown = &gow2::video::onShutdown;
        ps2x::host::setVideoHooks(video);

        const char *rendererOverride = std::getenv("GOW2_RENDERER");
        const bool wantGpu = rendererOverride ? std::string(rendererOverride) == "gpu"
                                              : settings.renderer == gow2::Renderer::Gpu;
        if (wantGpu)
        {
            ps2x::host::GraphicsHooks graphics;
            graphics.createRasterBackend = [](const GSRegisters *privRegs, void *) -> std::unique_ptr<GSRasterBackend>
            {
                std::string error;
                auto backend = gow2::gpu::createBackend(privRegs, error);
                if (backend)
                    gow2::overlay::setRendererName("GPU (paraLLEl-GS)");
                else
                    std::fprintf(stderr, "[gpu] %s; using the software renderer\n", error.c_str());
                return backend;
            };
            ps2x::host::setGraphicsHooks(graphics);
        }

        // --- Disc and storage -----------------------------------------------
        // cdrom0: reads go to the user's ISO; loose files (IRX, TOC) come from
        // the small extracted folder; memory cards live in the user profile.
        PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
        paths.cdImage = settings.isoPath;
        PS2Runtime::setIoPaths(paths);

        PS2Runtime runtime;
        if (!runtime.initialize("God of War II - PC Recomp"))
        {
            gow2::platform::showError("Failed to initialise the PS2 runtime.");
            return 1;
        }
        if (!runtime.loadELF(gow2::toUtf8(elfPath)))
        {
            gow2::platform::showError("Failed to load " + gow2::toUtf8(elfPath));
            return 1;
        }

        paths = PS2Runtime::getIoPaths(); // loadELF re-derived the roots from the ELF folder
        paths.cdImage = settings.isoPath;
        paths.mcRoot = gow2::platform::userDataDir() / "memcards";
        fs::create_directories(paths.mcRoot, ec);
        PS2Runtime::setIoPaths(paths);

        gow2::overlay::setVSyncCounter(&runtime.memory().gs().vsyncTick);
        gow2::profiler::startFromEnvironment();
        gow2::hwwatch::startFromEnvironment(runtime.memory().getRDRAM());
        std::thread watchdog;
        if (std::getenv("GOW2_TRACE"))
            watchdog = std::thread(runWatchdog, &runtime);

        runtime.run();

        g_watchdogStop.store(true);
        if (watchdog.joinable())
            watchdog.join();

        gow2::input::shutdown();
        std::cout.flush();
        std::cerr.flush();
        std::_Exit(0); // the runtime's worker threads do not all join cleanly yet
    }
    catch (const std::exception &e)
    {
        gow2::platform::showError(std::string("Fatal: ") + e.what());
    }
    catch (...)
    {
        gow2::platform::showError("Fatal: unknown exception");
    }
    std::_Exit(1);
}
