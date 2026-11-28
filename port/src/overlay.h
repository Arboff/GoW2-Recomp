// In-game performance monitor, toggled with F3: game FPS and frame times, emulated vblank rate, CPU load per
// thread, RAM and GPU memory. GOW2_OVERLAY=1 starts with it visible.
#pragma once

#include <atomic>
#include <cstdint>

namespace gow2::overlay
{
    // The emulated GS vblank counter, for the vblank rate.
    void setVSyncCounter(const std::atomic<uint64_t> *counter);
    // Called on the game thread each time the game presents a new frame.
    void frameFlipped();
    // The GS renderer in use, shown in the monitor. Defaults to the software renderer.
    void setRendererName(const char *name);

    void toggle();
    // Draws over the current raylib frame (main thread, between BeginDrawing and EndDrawing).
    void draw();
}
