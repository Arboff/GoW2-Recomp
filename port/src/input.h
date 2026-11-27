// Host input for the PS2 pad: SDL3 gamepads (DualSense, DualShock 4,
// DualShock 3, Xbox, Switch Pro, ...) plus a rebindable keyboard layout.
#pragma once

#include "gow2/settings.h"

#include <cstddef>
#include <cstdint>

namespace gow2::input
{
    bool initialize(const Settings &settings);
    void shutdown();

    // Main thread, once per host frame: polls devices and latches a pad snapshot.
    void update();

    // Game thread: copies the latest snapshot into a libpad 32-byte block.
    bool readPad(int port, int slot, uint8_t *data, size_t size, void *user);
    void setRumble(int port, uint8_t smallMotor, uint8_t largeMotor, void *user);

    // Name of the active controller, for the window title/OSD.
    const char *activeDeviceName();
}
