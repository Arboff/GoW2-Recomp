#include "keyboard_names.h"

#include "raylib.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <utility>

namespace gow2::input
{
    namespace
    {
        std::string normalize(std::string_view s)
        {
            std::string out;
            for (char c : s)
                if (!std::isspace(static_cast<unsigned char>(c)) && c != '_' && c != '-')
                    out.push_back(char(std::tolower(static_cast<unsigned char>(c))));
            return out;
        }

        constexpr std::pair<std::string_view, int> kNamed[] = {
            {"space", KEY_SPACE}, {"return", KEY_ENTER}, {"enter", KEY_ENTER}, {"escape", KEY_ESCAPE},
            {"esc", KEY_ESCAPE}, {"tab", KEY_TAB}, {"backspace", KEY_BACKSPACE}, {"insert", KEY_INSERT},
            {"delete", KEY_DELETE}, {"home", KEY_HOME}, {"end", KEY_END}, {"pageup", KEY_PAGE_UP},
            {"pagedown", KEY_PAGE_DOWN}, {"up", KEY_UP}, {"down", KEY_DOWN}, {"left", KEY_LEFT},
            {"right", KEY_RIGHT}, {"leftshift", KEY_LEFT_SHIFT}, {"rightshift", KEY_RIGHT_SHIFT},
            {"leftctrl", KEY_LEFT_CONTROL}, {"rightctrl", KEY_RIGHT_CONTROL}, {"leftalt", KEY_LEFT_ALT},
            {"rightalt", KEY_RIGHT_ALT}, {"capslock", KEY_CAPS_LOCK}, {"grave", KEY_GRAVE},
            {"`", KEY_GRAVE}, {"minus", KEY_MINUS}, {"equals", KEY_EQUAL}, {"leftbracket", KEY_LEFT_BRACKET},
            {"rightbracket", KEY_RIGHT_BRACKET}, {"backslash", KEY_BACKSLASH}, {"semicolon", KEY_SEMICOLON},
            {"apostrophe", KEY_APOSTROPHE}, {"comma", KEY_COMMA}, {"period", KEY_PERIOD}, {"slash", KEY_SLASH},
            {"keypad0", KEY_KP_0}, {"keypad1", KEY_KP_1}, {"keypad2", KEY_KP_2}, {"keypad3", KEY_KP_3},
            {"keypad4", KEY_KP_4}, {"keypad5", KEY_KP_5}, {"keypad6", KEY_KP_6}, {"keypad7", KEY_KP_7},
            {"keypad8", KEY_KP_8}, {"keypad9", KEY_KP_9}, {"keypadenter", KEY_KP_ENTER},
            {"keypadplus", KEY_KP_ADD}, {"keypadminus", KEY_KP_SUBTRACT}, {"keypadperiod", KEY_KP_DECIMAL},
            {"f1", KEY_F1}, {"f2", KEY_F2}, {"f3", KEY_F3}, {"f4", KEY_F4}, {"f5", KEY_F5}, {"f6", KEY_F6},
            {"f7", KEY_F7}, {"f8", KEY_F8}, {"f9", KEY_F9}, {"f10", KEY_F10}, {"f11", KEY_F11}, {"f12", KEY_F12},
        };
    }

    int keyFromName(std::string_view name)
    {
        const std::string n = normalize(name);
        if (n.size() == 1)
        {
            const char c = n[0];
            if (c >= 'a' && c <= 'z')
                return KEY_A + (c - 'a');
            if (c >= '0' && c <= '9')
                return KEY_ZERO + (c - '0');
        }
        for (const auto &[key, value] : kNamed)
            if (n == key)
                return value;
        return KEY_NULL;
    }
}
