#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace screen_ink {

// Writes top-down RGBA pixels to a PNG file. `path` is UTF-8.
bool write_png(const std::string& path, const std::vector<std::uint8_t>& rgba, int width, int height);

} // namespace screen_ink
