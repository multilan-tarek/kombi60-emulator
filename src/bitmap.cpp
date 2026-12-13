#include "bitmap.h"

#include <fstream>
#include <set>
#include <stdexcept>
#include <utility>

namespace cluster {

static void validate_settings(const BitmapSettings &settings) {
    if (settings.width < 1 || settings.height < 1 || settings.width > 2048 || settings.height > 2048) {
        throw std::invalid_argument("Bitmap dimensions must be between 1 and 2048 pixels");
    }
    if (settings.stride > 65536) {
        throw std::invalid_argument("Bitmap stride exceeds 65536 bytes");
    }
    if (settings.bits_per_pixel != 1 && settings.bits_per_pixel != 2) {
        throw std::invalid_argument("Bitmap depth must be 1 or 2 bits per pixel");
    }
    if (settings.bits_per_pixel != 1 &&
        (settings.layout == PixelLayout::PAGE_LSB || settings.layout == PixelLayout::PAGE_MSB)) {
        throw std::invalid_argument("8-pixel page layouts require 1 bit per pixel");
    }
}

static std::pair<size_t, unsigned> pixel_position(const BitmapSettings &settings, int x, int y) {
    switch (settings.layout) {
        case PixelLayout::ROW_MSB:
        case PixelLayout::ROW_LSB: {
            const size_t stride =
                settings.stride ? settings.stride : (settings.width * settings.bits_per_pixel + 7) / 8;
            const unsigned bit = static_cast<unsigned>(x) * settings.bits_per_pixel;
            return {static_cast<size_t>(y) * stride + bit / 8, bit % 8};
        }
        case PixelLayout::COLUMN_MSB:
        case PixelLayout::COLUMN_LSB: {
            const size_t stride =
                settings.stride ? settings.stride : (settings.height * settings.bits_per_pixel + 7) / 8;
            const unsigned bit = static_cast<unsigned>(y) * settings.bits_per_pixel;
            return {static_cast<size_t>(x) * stride + bit / 8, bit % 8};
        }
        case PixelLayout::PAGE_LSB:
        case PixelLayout::PAGE_MSB: {
            const size_t stride = settings.stride ? settings.stride : settings.width;
            return {static_cast<size_t>(y / 8) * stride + x, static_cast<unsigned>(y % 8)};
        }
    }
    throw std::invalid_argument("Unknown pixel layout");
}

size_t bitmap_byte_count(const BitmapSettings &settings) {
    validate_settings(settings);
    return pixel_position(settings, settings.width - 1, settings.height - 1).first + 1;
}

Bitmap decode_bitmap(std::span<const uint8_t> source, const BitmapSettings &settings) {
    validate_settings(settings);
    Bitmap bitmap{settings.width, settings.height, {}, 0};
    bitmap.max_value = static_cast<uint8_t>((1U << settings.bits_per_pixel) - 1);
    bitmap.pixels.resize(static_cast<size_t>(settings.width) * settings.height);
    std::set<size_t> missing;
    for (int y = 0; y < settings.height; ++y) {
        for (int x = 0; x < settings.width; ++x) {
            const auto [byte, bit] = pixel_position(settings, x, y);
            const bool available = settings.offset <= source.size() && byte < source.size() - settings.offset;
            if (!available) {
                missing.insert(byte);
            }
            const bool msb = settings.layout == PixelLayout::ROW_MSB || settings.layout == PixelLayout::COLUMN_MSB ||
                             settings.layout == PixelLayout::PAGE_MSB;
            const unsigned shift = msb ? 8 - settings.bits_per_pixel - bit : bit;
            const uint8_t level = available ? (source[settings.offset + byte] >> shift) & bitmap.max_value : 0;
            const int target_x = settings.flip_x ? settings.width - 1 - x : x;
            const int target_y = settings.flip_y ? settings.height - 1 - y : y;
            bitmap.pixels[static_cast<size_t>(target_y) * settings.width + target_x] =
                available ? (settings.invert ? bitmap.max_value - level : level) : 0;
        }
    }
    bitmap.missing_bytes = missing.size();
    return bitmap;
}

void save_pbm(const Bitmap &bitmap, const std::filesystem::path &path) {
    if (bitmap.width < 1 || bitmap.height < 1 ||
        bitmap.pixels.size() != static_cast<size_t>(bitmap.width) * bitmap.height) {
        throw std::invalid_argument("Invalid bitmap");
    }
    std::ofstream output(path, std::ios::binary);
    if (!output) {
        throw std::runtime_error("Cannot create bitmap file");
    }
    output << "P4\n" << bitmap.width << ' ' << bitmap.height << '\n';
    for (int y = 0; y < bitmap.height; ++y) {
        for (int x = 0; x < bitmap.width; x += 8) {
            uint8_t byte = 0;
            for (int bit = 0; bit < 8 && x + bit < bitmap.width; ++bit) {
                if (bitmap.pixels[static_cast<size_t>(y) * bitmap.width + x + bit]) {
                    byte |= 0x80 >> bit;
                }
            }
            output.put(static_cast<char>(byte));
        }
    }
    if (!output) {
        throw std::runtime_error("Cannot write complete bitmap");
    }
}

} // namespace cluster
