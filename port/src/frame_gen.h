// Frame generation: pictures in between the game's frames, estimated on the GPU from the frames themselves,
// so a game running at 30 or 20 frames a second moves smoothly at 60 on screen, or up to the monitor's
// refresh rate (video fps_cap sets the output rate).
//
// The in-between pictures are made from the finished PS2 frames alone (there are no motion vectors in a PS2
// game), so fast motion and edges that appear or disappear can smear. The screen follows the game about one
// game frame behind, which adds that much input delay.
#pragma once

#include "raylib.h"

#include <string>

namespace gow2::framegen
{
    constexpr int kOff = 1;
    constexpr int kMaxMultiplier = 8; // "max": as many pictures per game frame as the output rate takes

    // Most pictures per game frame: kOff, 2, 3 or kMaxMultiplier.
    void setMultiplier(int multiplier);
    int multiplier();
    const char *multiplierName(int multiplier); // "off", "2x", "3x", "max"
    // off -> 2x -> 3x -> max -> off (F4).
    void cycleMultiplier();
    // Pictures per second on screen (video fps_cap; 0 = the monitor's rate). While frame generation is off it
    // is raylib's frame limit.
    void setFpsCap(int fps);

    // Game thread: the display buffer now holds a new game frame.
    void gameFramePresented();

    // VideoHooks::pacePresent (main thread, before the PS2 frame is uploaded). Waits until there is a new game
    // frame to take in or a picture to make. Returns 1 to upload the new game frame, 0 to keep the last upload,
    // -1 to leave it to the runtime.
    int pacePresent(void *user);

    // Main thread, inside the present hook, each host frame: waits for the picture's slot and returns the
    // picture to put on screen. `latched` is the uploaded PS2 frame, whose top-left width x height texels are
    // valid; the result has the same layout and is exactly width x height when it isn't `latched`.
    const Texture2D &frameToShow(const Texture2D &latched, int width, int height);

    // One line for the F3 monitor.
    std::string status();

    void shutdown();
}
