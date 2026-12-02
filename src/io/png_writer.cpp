#include "io/png_writer.hpp"

#include <fstream>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO // we write the bytes ourselves (UTF-8 paths on Windows)
#include <stb_image_write.h>

#include <filesystem>

namespace screen_ink {

bool write_png(const std::string& path, const std::vector<std::uint8_t>& rgba, int width, int height) {
    if (width <= 0 || height <= 0 ||
        rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u) {
        return false;
    }
    const std::u8string u8(path.begin(), path.end());
    std::ofstream out(std::filesystem::path(u8), std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    auto sink = [](void* ctx, void* data, int size) {
        static_cast<std::ofstream*>(ctx)->write(static_cast<const char*>(data), size);
    };
    const int ok = stbi_write_png_to_func(sink, &out, width, height, 4, rgba.data(), width * 4);
    out.close();
    return ok != 0 && !out.fail();
}

} // namespace screen_ink
