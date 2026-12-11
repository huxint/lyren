#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace lyren::gfx {

    // Premultiplied RGBA8.
    struct Image {
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> px;
    };

    // Convert complete premultiplied pixels to straight RGBA8 in place for external consumers.
    inline void unpremultiply_rgba(std::span<uint8_t> rgba) {
        for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
            if (const uint32_t a = rgba[i + 3]; a > 0 && a < 255) {
                for (int c = 0; c < 3; ++c) {
                    rgba[i + c] = static_cast<uint8_t>(std::min<uint32_t>(255, (rgba[i + c] * 255 + a / 2) / a));
                }
            }
        }
    }

    // Decodes JPEG, PNG, WebP or GIF (its first frame) into a square of at most size×size: the centre is cropped, JPEGs are
    // scaled while decoding.
    Image decode_square(std::span<const uint8_t> data, uint32_t size, std::string &error);
    // The same, keeping the whole picture: its longer side is at most size.
    Image decode_fit(std::span<const uint8_t> data, uint32_t size, std::string &error);
    // Area-averaged downscale.
    Image downscale(const Image &src, uint32_t w, uint32_t h);
    // Three box passes approximating a Gaussian, edges clamped.
    void blur(Image &img, int radius);

    // The cover's most prominent hue (0..1), or a negative value for a colourless image.
    float dominant_hue(const Image &img);

    struct Rgb {
        float r = 0, g = 0, b = 0;
    };
    struct Palette {
        std::array<Rgb, 3> colors{}; // [0] base wash, [1] primary accent cloud, [2] secondary accent cloud
        float luma = 0.3f;           // mean perceived brightness 0..1 for backdrop gain calibration
        float colourful = 0;         // how much of the cover carries colour, 0..1: a white field with a small spot is low
        bool valid = false;
    };
    // Extracts 3 representative cover colours and average brightness for the stage backdrop.
    Palette extract_palette(const Image &img);

    // Encode premultiplied RGBA8, converting the supplied pixels to straight alpha in place. Empty on error.
    std::string encode_png(uint32_t w, uint32_t h, std::span<uint8_t> pixels);
    // Rows are requested once in order and converted to straight alpha in place. An empty row aborts the encode.
    std::string encode_png(uint32_t w, uint32_t h, std::function_ref<std::span<uint8_t>(uint32_t)> next);
    // Preserve PNG clipboard data and fit other image formats within the requested size.
    std::string clipboard_png(std::string data, uint32_t size);
    // File extension (without dot) inferred from raw image magic bytes ("png", "jpg", "webp", "gif").
    std::string_view image_extension(std::span<const uint8_t> data);

} // namespace lyren::gfx
