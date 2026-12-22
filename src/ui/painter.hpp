#pragma once
#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "gfx/renderer.hpp"
#include "text/atlas.hpp"
#include "text/shaper.hpp"
#include "ui/theme.hpp"

namespace lyren::ui {

    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        float right() const {
            return x + w;
        }
        float bottom() const {
            return y + h;
        }
        bool contains(float px, float py) const {
            return px >= x && py >= y && px < x + w && py < y + h;
        }
        Rect inset(float d) const {
            return {x + d, y + d, w - 2 * d, h - 2 * d};
        }
        Rect inset(float dx, float dy) const {
            return {x + dx, y + dy, w - 2 * dx, h - 2 * dy};
        }
    };

    enum class Align : uint8_t {
        left,
        center,
        right
    };

    // A local displacement of a progress string, in logical pixels.
    struct Pluck {
        float at = 0, lift = 0, spread = 1;
    };

    // A sheen band in window coordinates (logical pixels), projected along unit axis (dx, dy).
    struct Shimmer {
        float dx = 1, dy = 0, at = 0, half_width = 1;
    };

    // Turns logical-pixel drawing calls into renderer primitives in buffer pixels. Rectangle edges and text
    // baselines snap to whole buffer pixels so edges stay sharp at fractional scales.
    class Painter {
    public:
        Painter(text::Atlas &atlas, text::Shaper &shaper, text::Fonts &fonts)
        : atlas_(&atlas),
          shaper_(shaper),
          fonts_(fonts) {}
        Painter(text::Shaper &shaper, text::Fonts &fonts)
        : shaper_(shaper),
          fonts_(fonts) {}

        void begin(float scale, float origin_x, float origin_y);
        // Called between UI frames. Retry if rasterizing the scene replaces a glyph atlas.
        gfx::Readback render_offscreen(gfx::Renderer &renderer, uint32_t width, uint32_t height, float scale, std::function_ref<void(Painter &)> paint);
        // Captures primitives for a low-res sub-pass without disturbing the current frame.
        void capture(std::vector<gfx::Prim> &dest, float scale, std::function_ref<void(Painter &)> paint);
        std::span<const gfx::Prim> prims() const {
            return prims_;
        }
        float scale() const {
            return scale_;
        }

        void rect(Rect r, Color fill, float radius = 0);
        void rect(Rect r, Color fill, float radius, Color border, float border_width, float angle = 0);
        void rect(Rect r, Color fill, const std::array<float, 4> &radii);
        void gradient(Rect r, Color top, Color bottom, float radius = 0, float angle = 0);
        void hgradient(Rect r, Color left, Color right, float radius = 0);
        void shimmer(Rect r, Color base, Color highlight, float radius, Shimmer band);
        void shadow(Rect r, float radius, float blur, Color color, bool cutout = false, std::optional<Rect> hole = std::nullopt, float angle = 0);
        void icon(std::string_view name, Rect r, Color color);
        // uv selects the part of the texture that fills r. dither breaks 8-bit banding on smooth low-res layers.
        void image(Rect r, gfx::TextureId tex, float radius, Color tint = {1, 1, 1, 1}, Rect uv = {0, 0, 1, 1}, bool dither = false, float angle = 0);
        // Arc inscribed in r; angles in radians, clockwise from 12 o'clock.
        void arc(Rect r, float thickness, float start, float sweep, Color color);
        // One progress stroke in r: a tapered sine in the played part and a flat tail. phase is in radians.
        // Optional [from, to) offsets from r.x restrict drawing to a sub-span along the same curve.
        void wave(Rect r, float filled, float amplitude, float wavelength, float phase, Color color, Color rest, Pluck pluck = {}, float from = 0, float to = 0);

        // Draws one line with its baseline at y, ellipsized to max_width. Returns the drawn width.
        float text(float x, float baseline, std::string_view s, const TextStyle &style, float max_width = std::numeric_limits<float>::infinity());
        // Draws one already-shaped line with its baseline at y, ellipsized to max_width.
        float text_shaped(float x, float baseline, std::string_view s, const text::Shaped &shaped, const TextStyle &style,
                          float max_width = std::numeric_limits<float>::infinity());
        // Draws text vertically centred in r, aligned horizontally within it.
        float text_in(Rect r, std::string_view s, const TextStyle &style, Align align = Align::left);
        float text_in_shaped(Rect r, std::string_view s, const text::Shaped &shaped, const TextStyle &style, Align align = Align::left);
        float measure(std::string_view s, const TextStyle &style);
        // Display text wraps at word and CJK boundaries; returned views borrow s. features: as in the style it is
        // drawn with, since a heavier weight is wider.
        void wrap_into(std::vector<std::string_view> &out, std::string_view s, float size, float width, uint8_t features = 0, bool balanced = false);
        // Explicit line breaks and blank lines stay.
        void wrap_lines_into(std::vector<std::string_view> &out, std::string_view s, float size, float width, uint8_t features = 0, bool balanced = false);
        std::vector<std::string_view> wrap_lines(std::string_view s, float size, float width, uint8_t features = 0, bool balanced = false);
        const text::Shaped &shape(std::string_view s, const TextStyle &style) {
            return shaper_.shape(s, style.features, style.face);
        }
        uint16_t preview_face(const std::string &path, int index) {
            return fonts_.preview_face(path, index);
        }
        float ascent(float size) {
            return fonts_.face(0).ascender * size;
        }
        float descent(float size) {
            return fonts_.face(0).descender * size;
        }

        // For tests: the text and icons drawn since begin(), where they landed and how much of them showed. Off unless
        // asked for.
        struct Run {
            std::string text; // an icon's name, for an icon
            Rect box;         // what the clip left of it, logical pixels
            float alpha = 1;  // as drawn, fades included
            bool cut = false; // ellipsized, or partly outside its clip
            bool icon = false;
        };
        void record(bool on) {
            recording_ = on;
        }
        std::span<const Run> runs() const {
            return runs_;
        }

        // Primitives drawn while deferring are held back until draw_deferred(), so they land above what is drawn in
        // between while their widgets still take input first (the title bar over the now-playing stage).
        void defer(bool on) {
            deferring_ = on;
        }
        void draw_deferred() {
            prims_.insert(prims_.end(), deferred_.begin(), deferred_.end());
            deferred_.clear();
        }

        // Where the next primitive goes, and moving the ones drawn since a mark above everything drawn after them: for
        // a floating layer laid out before what it covers, so that it takes input first, and painted over it.
        size_t mark() const {
            return prims_.size();
        }
        void raise(size_t from, size_t to) {
            std::rotate(prims_.begin() + static_cast<std::ptrdiff_t>(from), prims_.begin() + static_cast<std::ptrdiff_t>(to), prims_.end());
        }

        void push_clip(Rect r, float feather_top = 0.f, float feather_bottom = 0.f);
        void pop_clip();
        // Multiplies the alpha of everything drawn afterwards (fades of popups and toasts).
        void set_alpha(float a) {
            alpha_ = a;
        }
        float alpha() const {
            return alpha_;
        }
        // Text drawn afterwards keeps its colour left of x = at and turns into `rest` right of it, blending across
        // `soft` px (the sung and unsung parts of a lyric line).
        void set_wipe(float at, float soft, Color rest) {
            wipe_ = Wipe{at, soft, rest};
        }
        void clear_wipe() {
            wipe_.reset();
        }
        // Text and icons drawn afterwards are scaled by s about (x, y), coordinates given to them and to set_wipe
        // included. They keep the raster of their unscaled size and skip pixel snapping, so text that resizes over a
        // few frames does not rasterize new glyphs every frame. 1 turns it off.
        void set_zoom(float s, float x = 0, float y = 0) {
            zoom_ = s, zx_ = (x + ox_) * scale_, zy_ = (y + oy_) * scale_;
        }
        // Glyphs of text drawn afterwards rise by the dy of the last entry whose byte offset in that text they have
        // reached (lyric words lifting as they are sung). Entries are in text order; the span must outlive the drawing.
        struct Lift {
            uint32_t from;
            float dy;
            float scale = 1; // and the glyph swells by this much about its own centre and the baseline
        };
        void set_lifts(std::span<const Lift> lifts) {
            lifts_ = lifts;
        }

    private:
        void premul(std::array<float, 4> &out, Color c) const;
        bool clipped_out(float x0, float y0, float x1, float y1, float pad = 1.f) const;
        bool clipped_out_rotated(float x0, float y0, float x1, float y1, float angle, float pad = 1.f) const;
        gfx::Prim &emit(gfx::Kind kind, float x0, float y0, float x1, float y1);
        uint32_t clip_feather(float min_y, float max_y) const;
        uint32_t clip_feather_rotated(float x0, float y0, float x1, float y1, float angle, float pad = 1.f) const;
        void sync_feather_bounds();
        void emit_gradient(Rect r, Color a, Color b, float radius, uint32_t flag, float angle = 0);
        gfx::Prim &emit_zoomed(gfx::Kind kind, float x0, float y0, float w, float h);
        float snap(float v) const;
        void glyphs(const text::Shaped &shaped, size_t count, float x, float baseline, const TextStyle &style);
        void note(std::string_view s, float x, float baseline, float width, const TextStyle &style, bool ellipsized);
        // box: as given to the drawing call, before zoom and clipping.
        void note(std::string_view s, Rect box, float alpha, bool ellipsized, bool icon);

        text::Atlas *atlas_ = nullptr;
        text::Shaper &shaper_;
        text::Fonts &fonts_;
        std::array<float, 4> clip_{};
        uint32_t feather_ = 0;
        float feather_top_end_ = -1e9f, feather_bot_start_ = 1e9f;
        float scale_ = 1, ox_ = 0, oy_ = 0, alpha_ = 1;
        float zoom_ = 1, zx_ = 0, zy_ = 0; // zx_, zy_ in buffer pixels
        bool deferring_ = false;
        bool recording_ = false;
        std::vector<gfx::Prim> prims_, deferred_;
        std::vector<std::array<float, 4>> clips_;
        std::vector<uint32_t> feathers_;
        struct Wipe {
            float at, soft;
            Color rest;
        };
        std::optional<Wipe> wipe_;
        std::span<const Lift> lifts_;
        std::vector<Run> runs_;
    };

} // namespace lyren::ui
