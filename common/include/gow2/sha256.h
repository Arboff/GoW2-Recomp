#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace gow2
{
    std::string sha256Hex(const void *data, size_t size);
}
