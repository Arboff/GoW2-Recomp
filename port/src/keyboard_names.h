// Human-readable key names for [keyboard] bindings, mapped to raylib keys.
#pragma once

#include <string_view>

namespace gow2::input
{
    // Returns a raylib KeyboardKey value, or 0 (KEY_NULL) if the name is unknown.
    int keyFromName(std::string_view name);
}
