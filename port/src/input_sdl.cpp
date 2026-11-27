// SDL3 gamepads + raylib keyboard -> PS2 DualShock 2 state.
//
// raylib (GLFW) owns the game window, so SDL is initialised with only the
// gamepad subsystem. SDL's HIDAPI drivers talk to DualSense and DualShock 4
// directly (USB and Bluetooth), which gives correct button layout, rumble and
// lightbar control without Steam Input or DS4Windows.
//
// Threading: update() runs on the main thread (SDL and raylib input are not
// thread-safe); the game thread only reads the latched snapshot.
#include "input.h"
#include "keyboard_names.h"

#include "raylib.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <cstdlib>

namespace gow2::input
{
    namespace
    {
        // libpad button bits (active low in the status block).
        enum : uint16_t
        {
            BTN_SELECT = 1u << 0, BTN_L3 = 1u << 1, BTN_R3 = 1u << 2, BTN_START = 1u << 3,
            BTN_UP = 1u << 4, BTN_RIGHT = 1u << 5, BTN_DOWN = 1u << 6, BTN_LEFT = 1u << 7,
            BTN_L2 = 1u << 8, BTN_R2 = 1u << 9, BTN_L1 = 1u << 10, BTN_R1 = 1u << 11,
            BTN_TRIANGLE = 1u << 12, BTN_CIRCLE = 1u << 13, BTN_CROSS = 1u << 14, BTN_SQUARE = 1u << 15,
        };

        constexpr std::array<uint16_t, 16> kPadInputBits{
            BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT,
            BTN_CROSS, BTN_CIRCLE, BTN_SQUARE, BTN_TRIANGLE,
            BTN_L1, BTN_R1, BTN_L2, BTN_R2, BTN_L3, BTN_R3,
            BTN_START, BTN_SELECT};

        struct PadSnapshot
        {
            uint16_t pressed = 0; // active high here, inverted when written out
            float lx = 0, ly = 0, rx = 0, ry = 0;
        };

        struct State
        {
            Settings settings;
            bool sdlReady = false;
            SDL_Gamepad *gamepad = nullptr;
            std::string deviceName = "Keyboard";
            std::array<int, size_t(PadInput::Count)> keys{};

            std::mutex snapshotMutex;
            PadSnapshot snapshot;

            std::atomic<uint8_t> rumbleSmall{0};
            std::atomic<uint8_t> rumbleLarge{0};
            uint8_t appliedSmall = 0, appliedLarge = 0;
            uint64_t lastRumbleMs = 0;
        };

        State g;

        float applyDeadzone(float x, float y, float &outX, float &outY, float deadzone)
        {
            // Radial deadzone with rescale, so small stick drift never reaches the game
            // but full deflection still reaches 1.0.
            const float mag = std::sqrt(x * x + y * y);
            if (mag <= deadzone)
            {
                outX = outY = 0.0f;
                return 0.0f;
            }
            const float scaled = std::min(1.0f, (mag - deadzone) / (1.0f - deadzone));
            outX = x / mag * scaled;
            outY = y / mag * scaled;
            return scaled;
        }

        uint8_t axisToByte(float v)
        {
            v = std::clamp(v, -1.0f, 1.0f);
            return static_cast<uint8_t>(std::lround((v + 1.0f) * 127.5f));
        }

        void closeGamepad()
        {
            if (g.gamepad)
            {
                SDL_CloseGamepad(g.gamepad);
                g.gamepad = nullptr;
            }
            g.deviceName = "Keyboard";
        }

        const char *typeLabel(SDL_GamepadType type)
        {
            switch (type)
            {
            case SDL_GAMEPAD_TYPE_PS5: return "DualSense";
            case SDL_GAMEPAD_TYPE_PS4: return "DualShock 4";
            case SDL_GAMEPAD_TYPE_PS3: return "DualShock 3";
            default: return nullptr;
            }
        }

        void openFirstGamepad()
        {
            int count = 0;
            SDL_JoystickID *ids = SDL_GetGamepads(&count);
            if (!ids)
                return;

            // Prefer PlayStation controllers when several are connected.
            SDL_JoystickID pick = 0;
            for (int i = 0; i < count && !pick; ++i)
            {
                const SDL_GamepadType t = SDL_GetGamepadTypeForID(ids[i]);
                if (t == SDL_GAMEPAD_TYPE_PS5 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS3)
                    pick = ids[i];
            }
            if (!pick && count > 0)
                pick = ids[0];
            SDL_free(ids);
            if (!pick)
                return;

            g.gamepad = SDL_OpenGamepad(pick);
            if (!g.gamepad)
                return;

            const SDL_GamepadType type = SDL_GetGamepadType(g.gamepad);
            const char *label = typeLabel(type);
            const char *name = SDL_GetGamepadName(g.gamepad);
            g.deviceName = label ? label : (name ? name : "Gamepad");

            // A small touch for PlayStation pads: Spartan red lightbar.
            if (type == SDL_GAMEPAD_TYPE_PS5 || type == SDL_GAMEPAD_TYPE_PS4)
                SDL_SetGamepadLED(g.gamepad, 0xB0, 0x10, 0x08);

            TraceLog(LOG_INFO, "GOW2: using controller '%s'", g.deviceName.c_str());
        }

        void pollSdlEvents()
        {
            SDL_Event ev;
            while (SDL_PollEvent(&ev))
            {
                if (ev.type == SDL_EVENT_GAMEPAD_ADDED && !g.gamepad)
                    openFirstGamepad();
                else if (ev.type == SDL_EVENT_GAMEPAD_REMOVED && g.gamepad &&
                         ev.gdevice.which == SDL_GetGamepadID(g.gamepad))
                {
                    closeGamepad();
                    openFirstGamepad(); // fall over to another pad if one is connected
                }
            }
        }

        void readGamepad(PadSnapshot &s)
        {
            SDL_Gamepad *gp = g.gamepad;
            if (!gp)
                return;

            auto btn = [gp](SDL_GamepadButton b) { return SDL_GetGamepadButton(gp, b); };
            auto set = [&s](uint16_t bit, bool on) { if (on) s.pressed |= bit; };

            // SDL uses positional names: SOUTH = Cross, EAST = Circle, WEST = Square, NORTH = Triangle.
            set(BTN_CROSS, btn(SDL_GAMEPAD_BUTTON_SOUTH));
            set(BTN_CIRCLE, btn(SDL_GAMEPAD_BUTTON_EAST));
            set(BTN_SQUARE, btn(SDL_GAMEPAD_BUTTON_WEST));
            set(BTN_TRIANGLE, btn(SDL_GAMEPAD_BUTTON_NORTH));
            set(BTN_UP, btn(SDL_GAMEPAD_BUTTON_DPAD_UP));
            set(BTN_DOWN, btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN));
            set(BTN_LEFT, btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT));
            set(BTN_RIGHT, btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT));
            set(BTN_L1, btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER));
            set(BTN_R1, btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER));
            set(BTN_L3, btn(SDL_GAMEPAD_BUTTON_LEFT_STICK));
            set(BTN_R3, btn(SDL_GAMEPAD_BUTTON_RIGHT_STICK));
            set(BTN_START, btn(SDL_GAMEPAD_BUTTON_START));
            // Share/Create/Back act as Select; the DualSense touchpad click does too,
            // since it is the most reachable "select" on that pad.
            set(BTN_SELECT, btn(SDL_GAMEPAD_BUTTON_BACK) || btn(SDL_GAMEPAD_BUTTON_TOUCHPAD));

            // Analog triggers -> digital L2/R2 (the game reads them as buttons).
            constexpr Sint16 kTriggerThreshold = 8000;
            set(BTN_L2, SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > kTriggerThreshold);
            set(BTN_R2, SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > kTriggerThreshold);

            auto axis = [gp](SDL_GamepadAxis a) { return std::max(-1.0f, SDL_GetGamepadAxis(gp, a) / 32767.0f); };
            float x, y;
            applyDeadzone(axis(SDL_GAMEPAD_AXIS_LEFTX), axis(SDL_GAMEPAD_AXIS_LEFTY), x, y, g.settings.stickDeadzone);
            s.lx = x; s.ly = y;
            applyDeadzone(axis(SDL_GAMEPAD_AXIS_RIGHTX), axis(SDL_GAMEPAD_AXIS_RIGHTY), x, y, g.settings.stickDeadzone);
            s.rx = x; s.ry = y;
        }

        void readKeyboard(PadSnapshot &s)
        {
            if (!g.settings.keyboardEnabled || !IsWindowReady())
                return;

            auto down = [](int key) { return key != KEY_NULL && IsKeyDown(key); };
            for (size_t i = 0; i < kPadInputBits.size(); ++i)
                if (down(g.keys[i]))
                    s.pressed |= kPadInputBits[i];

            auto stick = [&](PadInput up, PadInput dn, PadInput lf, PadInput rt, float &ox, float &oy)
            {
                float x = 0, y = 0;
                if (down(g.keys[size_t(rt)])) x += 1;
                if (down(g.keys[size_t(lf)])) x -= 1;
                if (down(g.keys[size_t(dn)])) y += 1;
                if (down(g.keys[size_t(up)])) y -= 1;
                if (x != 0 || y != 0)
                {
                    const float inv = 1.0f / std::sqrt(x * x + y * y); // diagonals are not faster
                    ox = x * inv;
                    oy = y * inv;
                }
            };
            stick(PadInput::LStickUp, PadInput::LStickDown, PadInput::LStickLeft, PadInput::LStickRight, s.lx, s.ly);
            stick(PadInput::RStickUp, PadInput::RStickDown, PadInput::RStickLeft, PadInput::RStickRight, s.rx, s.ry);
        }

        // GOW2_AUTOPRESS=cross@8,start@12.5 holds a button for 0.25 s at the
        // given seconds after launch. Bring-up/testing aid for unattended runs.
        // GOW2_AUTOPRESS=cross@8,start@12.5: from the given seconds after launch, hold the button until
        // the game has read the pad 6 times, then release it. Counting game reads (not wall time)
        // keeps presses reliable when the game runs at a few frames per second. Testing aid.
        struct AutoPress
        {
            uint16_t bit;
            double at;
            int reads;
        };

        std::vector<AutoPress> &autoPresses()
        {
            static std::vector<AutoPress> s_presses = []
            {
                std::vector<AutoPress> out;
                const char *env = std::getenv("GOW2_AUTOPRESS");
                if (!env)
                    return out;
                const std::pair<const char *, uint16_t> names[] = {
                    {"cross", BTN_CROSS}, {"circle", BTN_CIRCLE}, {"square", BTN_SQUARE}, {"triangle", BTN_TRIANGLE},
                    {"start", BTN_START}, {"select", BTN_SELECT}, {"up", BTN_UP}, {"down", BTN_DOWN},
                    {"left", BTN_LEFT}, {"right", BTN_RIGHT}, {"l1", BTN_L1}, {"r1", BTN_R1},
                    {"l2", BTN_L2}, {"r2", BTN_R2}};
                std::string list(env);
                size_t pos = 0;
                while (pos < list.size())
                {
                    const size_t comma = list.find(',', pos);
                    const std::string item = list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    pos = comma == std::string::npos ? list.size() : comma + 1;
                    const size_t at = item.find('@');
                    if (at == std::string::npos)
                        continue;
                    const std::string name = item.substr(0, at);
                    for (const auto &[n, bit] : names)
                        if (name == n)
                            out.push_back({bit, std::atof(item.c_str() + at + 1), 0});
                }
                return out;
            }();
            return s_presses;
        }

        // Called from readPad on the game thread: one call per game pad read.
        void applyAutoPress(PadSnapshot &s)
        {
            std::vector<AutoPress> &presses = autoPresses();
            if (presses.empty())
                return;
            constexpr int kHeldReads = 6;
            const double now = GetTime();
            for (AutoPress &p : presses)
            {
                if (now >= p.at && p.reads < kHeldReads)
                {
                    s.pressed |= p.bit;
                    ++p.reads;
                }
            }
        }

        void applyRumble()
        {
            if (!g.gamepad)
                return;
            const uint8_t small = g.settings.rumble ? g.rumbleSmall.load() : 0;
            const uint8_t large = g.settings.rumble ? g.rumbleLarge.load() : 0;
            const uint64_t now = SDL_GetTicks();
            // SDL rumble times out on its own; refresh it while the game keeps a motor on.
            if (small == g.appliedSmall && large == g.appliedLarge && (now - g.lastRumbleMs) < 100)
                return;
            // PS2 large motor = low-frequency rumble; small motor = high-frequency buzz.
            SDL_RumbleGamepad(g.gamepad, Uint16(large * 257), Uint16(small * 257), 250);
            g.appliedSmall = small;
            g.appliedLarge = large;
            g.lastRumbleMs = now;
        }
    }

    bool initialize(const Settings &settings)
    {
        g.settings = settings;
        for (size_t i = 0; i < g.keys.size(); ++i)
        {
            g.keys[i] = keyFromName(settings.keyBindings[i]);
            if (g.keys[i] == KEY_NULL && !settings.keyBindings[i].empty())
                TraceLog(LOG_WARNING, "GOW2: unknown key name '%s' for %s", settings.keyBindings[i].c_str(),
                         padInputName(PadInput(i)));
        }

        // SDL has no window of its own here, so it must accept input while the
        // raylib window has focus.
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        g.sdlReady = SDL_Init(SDL_INIT_GAMEPAD);
        if (!g.sdlReady)
        {
            TraceLog(LOG_WARNING, "GOW2: SDL gamepad init failed: %s (keyboard only)", SDL_GetError());
            return false;
        }
        openFirstGamepad();
        return true;
    }

    void shutdown()
    {
        if (!g.sdlReady)
            return;
        if (g.gamepad)
            SDL_RumbleGamepad(g.gamepad, 0, 0, 0);
        closeGamepad();
        SDL_Quit();
        g.sdlReady = false;
    }

    void update()
    {
        PadSnapshot s;
        if (g.sdlReady)
        {
            pollSdlEvents();
            readGamepad(s);
            applyRumble();
        }
        // Keyboard and controller work at the same time; keys only override a
        // stick axis while they are held.
        readKeyboard(s);
        std::lock_guard lock(g.snapshotMutex);
        g.snapshot = s;
    }

    bool readPad(int port, int /*slot*/, uint8_t *data, size_t size, void * /*user*/)
    {
        if (!data || size < 32)
            return false;

        PadSnapshot s;
        if (port == 0)
        {
            std::lock_guard lock(g.snapshotMutex);
            s = g.snapshot;
        }
        // Port 1 reports a connected, idle pad.
        if (port == 0)
            applyAutoPress(s);

        static const bool s_log = std::getenv("GOW2_INPUT_LOG") != nullptr;
        static uint16_t s_lastLogged = 0;
        if (s_log && port == 0 && s.pressed != s_lastLogged)
        {
            std::fprintf(stderr, "[input] port0 buttons=0x%04x t=%.2f\n", s.pressed, GetTime());
            s_lastLogged = s.pressed;
        }

        std::memset(data, 0, 32);
        data[0] = 0x00;
        data[1] = 0x73; // DualShock 2, analog mode
        const uint16_t activeLow = static_cast<uint16_t>(~s.pressed);
        data[2] = static_cast<uint8_t>(activeLow & 0xFF);
        data[3] = static_cast<uint8_t>(activeLow >> 8);
        data[4] = axisToByte(s.rx);
        data[5] = axisToByte(s.ry);
        data[6] = axisToByte(s.lx);
        data[7] = axisToByte(s.ly);
        return true;
    }

    void setRumble(int port, uint8_t smallMotor, uint8_t largeMotor, void * /*user*/)
    {
        if (port != 0)
            return;
        g.rumbleSmall.store(smallMotor);
        g.rumbleLarge.store(largeMotor);
    }

    const char *activeDeviceName() { return g.deviceName.c_str(); }
}
