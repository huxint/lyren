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
        static constexpr auto recip = [] {
            std::array<uint32_t, 256> t{};
            for (uint32_t a = 1; a < 255; ++a) {
                t[a] = ((255u << 16) + a - 1) / a;
            }
            return t;
        }();
        uint8_t *__restrict p = rgba.data();
        const size_t n = rgba.size() & ~size_t{3};
        for (size_t i = 0; i < n; i += 4) {
            if (const uint32_t a = p[i + 3]; a > 0 && a < 255) {
                const uint32_t k = recip[a];
                p[i + 0] = static_cast<uint8_t>(std::min<uint32_t>(255u, (p[i + 0] * k + 0x8000u) >> 16));
                p[i + 1] = static_cast<uint8_t>(std::min<uint32_t>(255u, (p[i + 1] * k + 0x8000u) >> 16));
                p[i + 2] = static_cast<uint8_t>(std::min<uint32_t>(255u, (p[i + 2] * k + 0x8000u) >> 16));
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
