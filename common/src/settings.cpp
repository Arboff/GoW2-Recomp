#include "gow2/settings.h"
#include "gow2/paths.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace gow2
{
    namespace
    {
        constexpr std::array<const char *, size_t(PadInput::Count)> kPadInputNames{
            "up", "down", "left", "right",
            "cross", "circle", "square", "triangle",
            "l1", "r1", "l2", "r2", "l3", "r3",
            "start", "select",
            "lstick_up", "lstick_down", "lstick_left", "lstick_right",
            "rstick_up", "rstick_down", "rstick_left", "rstick_right"};

        // Default keyboard layout, modelled on common PC action-game layouts:
        // WASD moves, IJKL is the right stick (evade), the face buttons sit
        // under the right hand. Values are key names (port/src/keyboard_names.cpp).
        constexpr std::array<const char *, size_t(PadInput::Count)> kDefaultKeys{
            "Up", "Down", "Left", "Right",          // d-pad (magic)
            "Space", "Q", "F", "R",                  // cross=jump, circle=grab, square=light, triangle=heavy
            "Left Shift", "E", "Tab", "C",           // L1 block, R1 magic/context, L2, R2
            "Left Ctrl", "V",                        // L3, R3
            "Return", "Backspace",                   // start, select
            "W", "S", "A", "D",                      // left stick
            "I", "K", "J", "L"};                     // right stick (evade roll)

        std::string trim(std::string s)
        {
            auto notSpace = [](unsigned char c) { return !std::isspace(c); };
            s.erase(s.begin(), std::ranges::find_if(s, notSpace));
            s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
            return s;
        }

        std::string lower(std::string s)
        {
            std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return s;
        }

        bool toBool(const std::string &v)
        {
            const std::string l = lower(v);
            return l == "1" || l == "true" || l == "yes" || l == "on";
        }

        const char *aspectName(AspectMode m)
        {
            switch (m)
            {
            case AspectMode::Stretch: return "stretch";
            case AspectMode::Integer: return "integer";
            default: return "original";
            }
        }

        const char *filterName(UpscaleFilter f)
        {
            switch (f)
            {
            case UpscaleFilter::Nearest: return "nearest";
            case UpscaleFilter::Bilinear: return "bilinear";
            default: return "fsr1";
            }
        }
    }

    const char *padInputName(PadInput input)
    {
        const auto i = size_t(input);
        return i < kPadInputNames.size() ? kPadInputNames[i] : "?";
    }

    Settings::Settings() { resetKeyBindings(); }

    void Settings::resetKeyBindings()
    {
        for (size_t i = 0; i < keyBindings.size(); ++i)
            keyBindings[i] = kDefaultKeys[i];
    }

    bool loadSettings(const std::filesystem::path &file, Settings &s)
    {
        std::ifstream in(file);
        if (!in)
            return false;

        std::string section, line;
        while (std::getline(in, line))
        {
            line = trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#')
                continue;
            if (line.front() == '[' && line.back() == ']')
            {
                section = lower(line.substr(1, line.size() - 2));
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = lower(trim(line.substr(0, eq)));
            const std::string val = trim(line.substr(eq + 1));

            try
            {
                if (section == "paths")
                {
                    if (key == "iso") s.isoPath = fromUtf8(val);
                    else if (key == "game_dir") s.gameDir = fromUtf8(val);
                    else if (key == "boot_elf") s.bootElf = val;
                }
                else if (section == "video")
                {
                    if (key == "window_width") s.windowWidth = std::max(320, std::stoi(val));
                    else if (key == "window_height") s.windowHeight = std::max(240, std::stoi(val));
                    else if (key == "fullscreen") s.fullscreen = toBool(val);
                    else if (key == "vsync") s.vsync = toBool(val);
                    else if (key == "fps_cap") s.fpsCap = std::max(0, std::stoi(val));
                    else if (key == "frame_gen") s.frameGeneration = parseFrameGeneration(val);
                    else if (key == "renderer") s.renderer = lower(val) == "gpu" ? Renderer::Gpu : Renderer::Software;
                    else if (key == "aspect")
                    {
                        const std::string l = lower(val);
                        s.aspect = l == "stretch" ? AspectMode::Stretch : l == "integer" ? AspectMode::Integer : AspectMode::Original;
                    }
                    else if (key == "filter")
                    {
                        const std::string l = lower(val);
                        s.filter = l == "nearest" ? UpscaleFilter::Nearest : l == "bilinear" ? UpscaleFilter::Bilinear : UpscaleFilter::Fsr1;
                    }
                    else if (key == "fsr_sharpness") s.fsrSharpness = std::clamp(std::stof(val), 0.0f, 2.0f);
                    else if (key == "internal_resolution_scale") s.internalResolutionScale = std::clamp(std::stoi(val), 1, 8);
                    else if (key == "widescreen") s.widescreen = toBool(val);
                }
                else if (section == "input")
                {
                    if (key == "stick_deadzone") s.stickDeadzone = std::clamp(std::stof(val), 0.0f, 0.9f);
                    else if (key == "rumble") s.rumble = toBool(val);
                    else if (key == "keyboard") s.keyboardEnabled = toBool(val);
                }
                else if (section == "keyboard")
                {
                    for (size_t i = 0; i < kPadInputNames.size(); ++i)
                        if (key == kPadInputNames[i])
                            s.keyBindings[i] = val;
                }
                else if (section == "audio")
                {
                    if (key == "master_volume") s.masterVolume = std::clamp(std::stof(val), 0.0f, 1.0f);
                    else if (key == "realtime_audio") s.realtimeAudio = toBool(val);
                }
            }
            catch (...)
            {
                // Ignore malformed values; the default stays in place.
            }
        }
        return true;
    }

    int parseFrameGeneration(const std::string &value)
    {
        const std::string l = lower(value);
        if (l == "max")
            return 8;
        if (!l.empty() && (l.front() == '2' || l.front() == '3'))
            return l.front() - '0';
        return 1;
    }

    bool saveSettings(const std::filesystem::path &file, const Settings &s)
    {
        std::ofstream out(file, std::ios::trunc);
        if (!out)
            return false;

        out << "; God of War II PC Recomp settings\n"
               "; Generated by the installer. Edit while the game is closed.\n\n";
        out << "[paths]\n"
            << "iso = " << toUtf8(s.isoPath) << "\n"
            << "game_dir = " << toUtf8(s.gameDir) << "\n"
            << "boot_elf = " << s.bootElf << "\n\n";

        out << "[video]\n"
            << "window_width = " << s.windowWidth << "\n"
            << "window_height = " << s.windowHeight << "\n"
            << "fullscreen = " << (s.fullscreen ? "true" : "false") << "\n"
            << "vsync = " << (s.vsync ? "true" : "false") << "\n"
            << "; Pictures per second on screen. 0 = uncapped. With frame generation this is the output rate, up to\n"
            << "; the monitor's refresh rate (0 = that rate). Game logic still runs at the PS2's 50/60 Hz.\n"
            << "fps_cap = " << s.fpsCap << "\n"
            << "; Frame generation: off | 2x | 3x | max. Makes in-between pictures so a 30 or 20 fps game moves\n"
            << "; smoothly at fps_cap. 2x/3x limit the pictures per game frame; max fills fps_cap (e.g. 144).\n"
            << "; Adds about one game frame of input delay. F4 switches it while playing.\n"
            << "frame_gen = "
            << (s.frameGeneration > 3 ? "max" : s.frameGeneration == 3 ? "3x" : s.frameGeneration == 2 ? "2x" : "off")
            << "\n"
            << "; software | gpu (paraLLEl-GS, in builds that include it)\n"
            << "renderer = " << (s.renderer == Renderer::Gpu ? "gpu" : "software") << "\n"
            << "; original (4:3) | stretch | integer\n"
            << "aspect = " << aspectName(s.aspect) << "\n"
            << "; nearest | bilinear | fsr1\n"
            << "filter = " << filterName(s.filter) << "\n"
            << "; FSR 1 RCAS sharpening, 0.0 = sharpest .. 2.0 = softest\n"
            << "fsr_sharpness = " << s.fsrSharpness << "\n"
            << "; Reserved: higher resolution isn't wired up yet (both renderers draw at native size).\n"
            << "internal_resolution_scale = " << s.internalResolutionScale << "\n"
            << "widescreen = " << (s.widescreen ? "true" : "false") << "\n\n";

        out << "[input]\n"
            << "stick_deadzone = " << s.stickDeadzone << "\n"
            << "rumble = " << (s.rumble ? "true" : "false") << "\n"
            << "keyboard = " << (s.keyboardEnabled ? "true" : "false") << "\n\n";

        out << "[keyboard]\n"
            << "; Key names: A-Z, 0-9, Space, Return, Tab, Backspace, Escape, Up/Down/Left/Right,\n"
            << "; Left Shift, Right Shift, Left Ctrl, Right Ctrl, Left Alt, Keypad 0-9, F1-F12, ...\n";
        for (size_t i = 0; i < s.keyBindings.size(); ++i)
            out << kPadInputNames[i] << " = " << s.keyBindings[i] << "\n";
        out << "\n";

        out << "[audio]\n"
            << "master_volume = " << s.masterVolume << "\n"
            << "; Keep the sound processor at real-time speed even when the game renders slowly.\n"
            << "realtime_audio = " << (s.realtimeAudio ? "true" : "false") << "\n";
        return bool(out);
    }
}
