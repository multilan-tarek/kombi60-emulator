#ifndef CLUSTER_EMU_BITMAP_H
#define CLUSTER_EMU_BITMAP_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace cluster {

enum class PixelLayout { ROW_MSB, ROW_LSB, COLUMN_MSB, COLUMN_LSB, PAGE_LSB, PAGE_MSB };

struct BitmapSettings {
    size_t offset = 0;
    int width = 128;
    int height = 64;
    size_t stride = 0;
    PixelLayout layout = PixelLayout::ROW_MSB;
    bool invert = false;
    bool flip_x = false;
    bool flip_y = false;
    uint8_t bits_per_pixel = 1;
};

struct Bitmap {
    int width;
    int height;
    std::vector<uint8_t> pixels;
    size_t missing_bytes;
    uint8_t max_value = 1;
};

size_t bitmap_byte_count(const BitmapSettings &settings);

Bitmap decode_bitmap(std::span<const uint8_t> source, const BitmapSettings &settings);

void save_pbm(const Bitmap &bitmap, const std::filesystem::path &path);

} // namespace cluster

#endif // CLUSTER_EMU_BITMAP_H
