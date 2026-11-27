// Frame presentation: aspect handling and spatial upscaling (FSR 1).
#pragma once

#include "gow2/settings.h"

#include "raylib.h"

namespace gow2::video
{
    void configure(const Settings &settings);
    void onWindowCreated(void *user);
    bool present(const Texture2D &frame, float srcWidth, float srcHeight, void *user);
    void onShutdown(void *user);
}
