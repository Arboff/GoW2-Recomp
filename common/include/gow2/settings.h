// User settings, stored in gow2recomp.ini next to the executable.
//
// The installer writes the [paths] section; everything else has defaults and
// can be edited by hand (an in-game menu comes later).
#pragma once

#include <array>
#include <filesystem>
#include <map>
#include <string>

namespace gow2
{
    enum class AspectMode
    {
        Original,  // 4:3 pillarboxed, what the PS2 outputs
        Stretch,   // fill the window
        Integer,   // largest integer multiple of the source size
    };

    enum class Renderer
    {
        Software,  // the runtime's CPU rasterizer
        Gpu,       // paraLLEl-GS, in builds configured with GOW2_PARALLEL_GS
    };

    enum class UpscaleFilter
    {
        Nearest,
        Bilinear,
        Fsr1,      // AMD FidelityFX Super Resolution 1.0 (EASU + RCAS) on the final frame
    };

    // PS2 pad inputs, in the order used by the binding tables.
    enum class PadInput : int
    {
        Up, Down, Left, Right,
        Cross, Circle, Square, Triangle,
        L1, R1, L2, R2, L3, R3,
        Start, Select,
        LStickUp, LStickDown, LStickLeft, LStickRight,
        RStickUp, RStickDown, RStickLeft, RStickRight,
        Count
    };

    const char *padInputName(PadInput input);
    // "off", "2x", "3x" (also "2", "3") or "max" -> 1, 2, 3 or 8.
    int parseFrameGeneration(const std::string &value);

    struct Settings
    {
        // [paths]
        std::filesystem::path isoPath;
        std::filesystem::path gameDir;   // extracted boot ELF + IOP modules
        std::string bootElf;             // "SCES_542.06"

        // [video]
        int windowWidth = 1920;
        int windowHeight = 1080;
        bool fullscreen = false;
        bool vsync = true;
        // Pictures per second on screen; 0 = uncapped (with frame generation: the monitor's refresh rate).
        int fpsCap = 60;
        // Most pictures per game frame: 1 = off, 2, 3, or 8 = "max" (as many as fps_cap takes).
        int frameGeneration = 1;
        // The GPU renderer; a build or GPU without it falls back to software. GOW2_RENDERER overrides it.
        Renderer renderer = Renderer::Gpu;
        AspectMode aspect = AspectMode::Original;
        UpscaleFilter filter = UpscaleFilter::Fsr1;
        float fsrSharpness = 0.25f;      // RCAS: 0 = sharpest, 2 = softest
        // Reserved for the GPU GS renderer (see docs/ROADMAP.md). Has no effect
        // with the current CPU rasterizer, which always renders at native size.
        int internalResolutionScale = 1;
        bool widescreen = false;         // game-side 16:9/21:9 patch (not implemented yet)

        // [input]
        float stickDeadzone = 0.15f;
        bool rumble = true;
        bool keyboardEnabled = true;
        // Keyboard bindings by key name ("W", "Space", "Left Shift", ...), see port/src/keyboard_names.cpp.
        std::array<std::string, size_t(PadInput::Count)> keyBindings{};

        // [audio]
        float masterVolume = 1.0f;
        // Run the IOP (sound driver, SPU2, streaming) at least in real time even when the EE emulation is
        // slower, so music and effects play at the right speed instead of crawling with the frame rate.
        bool realtimeAudio = false; // experimental: overshoots when the EE runs faster than real time

        Settings();
        void resetKeyBindings();
    };

    bool loadSettings(const std::filesystem::path &file, Settings &out);
    bool saveSettings(const std::filesystem::path &file, const Settings &s);
}
