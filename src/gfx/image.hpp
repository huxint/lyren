#pragma once
#include <algorithm>
#include <cstdint>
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

    // Encodes a premultiplied RGBA8 image to PNG bytes in memory (empty on error).
    std::string encode_png(const Image &img);
    // File extension (without dot) inferred from raw image magic bytes ("png", "jpg", "webp", "gif").
    std::string_view image_extension(std::span<const uint8_t> data);

} // namespace lyren::gfx
