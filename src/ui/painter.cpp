#include "ui/painter.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <inplace_vector>
#include <ranges>

#include "core/utf8.hpp"

namespace lyren::ui {

    namespace {
        // Width byte uses an unsigned e3m5 float (exact 1 px for 0..63, power-of-two steps up to 4032 px);
        // offset byte stores the fraction of that width in 1/256 steps so nested clips match the parent ramp at any scale.
        constexpr float unpack_feather(uint32_t b) {
            const uint32_t e = b >> 5u;
            return static_cast<float>(e > 1u ? ((32u | (b & 31u)) << (e - 1u)) : b);
        }

        uint32_t pack_feather(float px) {
            if (px < 0.5f) {
                return 0u;
            }
            if (px < 63.5f) {
                return static_cast<uint32_t>(std::lround(px));
            }
            const uint32_t v = static_cast<uint32_t>(std::lround(std::min(px, 4032.f)));
            uint32_t e = static_cast<uint32_t>(std::bit_width(v)) - 5u;
            const uint32_t shift = e - 1u;
            uint32_t m = (v + (1u << (shift - 1u))) >> shift;
            if (m >= 64u) {
                if (e == 7u) {
                    return 255u;
                }
                ++e;
                m = 32u;
            }
            return (e << 5u) | (m & 31u);
        }

        uint32_t inherit_edge(uint32_t pair, float shift, uint32_t explicit_code) {
            if (explicit_code > 0u) {
                return explicit_code;
            }
            const uint32_t fb = pair & 0xffu;
            if (fb == 0u) {
                return 0u;
            }
            const float f = unpack_feather(fb);
            const float off = f * (static_cast<float>(pair >> 8u) / 256.f) + shift;
            if (off < 0.f || off >= f) {
                return 0u;
            }
            const long q = std::lround(off / f * 256.f);
            return q >= 0l && q < 256l ? (fb | (static_cast<uint32_t>(q) << 8u)) : 0u;
        }

        // Inherits vertical clip feathering onto a sub-clip so nested clips inside a feather band preserve the exact parent ramp.
        uint32_t inherit_feather(const std::array<float, 4> &parent, uint32_t f, const std::array<float, 4> &sub, uint32_t top = 0u, uint32_t bot = 0u) {
            return inherit_edge(f & 0xffffu, sub[1] - parent[1], top) | (inherit_edge(f >> 16u, parent[3] - sub[3], bot) << 16u);
        }

        uint32_t mask_feather(uint32_t f, float top_end, float bot_start, float min_y, float max_y) {
            if (min_y >= top_end) {
                f &= 0xffff0000u;
            }
            if (max_y <= bot_start) {
                f &= 0x0000ffffu;
            }
            return f;
        }
    } // namespace

    void Painter::premul(std::array<float, 4> &out, Color c) const {
        float a = c.a * alpha_;
        out = {c.r * a, c.g * a, c.b * a, a};
    }

    gfx::Readback Painter::render_offscreen(gfx::Renderer &renderer, uint32_t width, uint32_t height, float scale, std::function_ref<void(Painter &)> paint) {
        if (!atlas_) {
            return {};
        }
        for (int pass = 0; pass < 3; ++pass) {
            atlas_->begin_frame();
            begin(scale, 0, 0);
            paint(*this);
            if (!atlas_->reset()) {
                return renderer.render_offscreen(width, height, prims_);
            }
        }
        return {};
    }

    void Painter::capture(std::vector<gfx::Prim> &dest, float scale, std::function_ref<void(Painter &)> paint) {
        Painter sub(shaper_, fonts_);
        sub.atlas_ = atlas_;
        sub.prims_ = std::move(dest);
        sub.begin(scale, 0, 0);
        paint(sub);
        dest = std::move(sub.prims_);
    }

    void Painter::begin(float scale, float origin_x, float origin_y) {
        prims_.clear();
        deferred_.clear();
        deferring_ = false;
        clips_.clear();
        feathers_.clear();
        clip_ = {0, 0, 1e9f, 1e9f};
        feather_ = 0;
        sync_feather_bounds();
        scale_ = scale, ox_ = origin_x, oy_ = origin_y, alpha_ = 1;
        zoom_ = 1;
        wipe_.reset();
        lifts_ = {};
        runs_.clear();
    }

    float Painter::snap(float v) const {
        return std::round(v * scale_);
    }

    bool Painter::clipped_out(float x0, float y0, float x1, float y1, float pad) const {
        const auto &c = clip_;
        return x1 + pad <= c[0] || y1 + pad <= c[1] || x0 - pad >= c[2] || y0 - pad >= c[3];
    }

    bool Painter::clipped_out_rotated(float x0, float y0, float x1, float y1, float angle, float pad) const {
        if (angle == 0.f) {
            return clipped_out(x0, y0, x1, y1, pad);
        }
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        const float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        const float ca = std::abs(std::cos(angle)), sa = std::abs(std::sin(angle));
        const float rx = ca * hx + sa * hy, ry = sa * hx + ca * hy;
        return clipped_out(cx - rx, cy - ry, cx + rx, cy + ry, pad);
    }

    void Painter::sync_feather_bounds() {
        const float ft = unpack_feather(feather_ & 0xffu);
        const float fb = unpack_feather((feather_ >> 16u) & 0xffu);
        feather_top_end_ = ft > 0.f ? (clip_[1] + ft * (1.f - static_cast<float>((feather_ >> 8u) & 0xffu) / 256.f)) : -1e9f;
        feather_bot_start_ = fb > 0.f ? (clip_[3] - fb * (1.f - static_cast<float>(feather_ >> 24u) / 256.f)) : 1e9f;
    }

    uint32_t Painter::clip_feather(float min_y, float max_y) const {
        return feather_ == 0u ? 0u : mask_feather(feather_, feather_top_end_, feather_bot_start_, min_y, max_y);
    }

    uint32_t Painter::clip_feather_rotated(float x0, float y0, float x1, float y1, float angle, float pad) const {
        if (feather_ == 0u) {
            return 0u;
        }
        if (angle == 0.f) {
            return clip_feather(y0 - pad, y1 + pad);
        }
        const float cy = (y0 + y1) * 0.5f;
        const float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        const float ry = std::abs(std::sin(angle)) * hx + std::abs(std::cos(angle)) * hy + pad;
        return clip_feather(cy - ry, cy + ry);
    }

    gfx::Prim &Painter::emit(gfx::Kind kind, float x0, float y0, float x1, float y1) {
        gfx::Prim &p = (deferring_ ? deferred_ : prims_).emplace_back();
        p.rect[0] = x0, p.rect[1] = y0, p.rect[2] = x1 - x0, p.rect[3] = y1 - y0;
        p.clip = clip_;
        p.info[0] = static_cast<uint32_t>(kind);
        p.info[3] = clip_feather(y0 - 1.f, y1 + 1.f);
        return p;
    }

    void Painter::emit_gradient(Rect r, Color a, Color b, float radius, uint32_t flag, float angle) {
        if (r.w <= 0 || r.h <= 0 || std::max(a.a, b.a) * alpha_ <= 1.f / 512.f) {
            return;
        }
        const float x0 = (r.x + ox_) * scale_, y0 = (r.y + oy_) * scale_, x1 = (r.right() + ox_) * scale_, y1 = (r.bottom() + oy_) * scale_;
        if (clipped_out_rotated(x0, y0, x1, y1, angle)) {
            return;
        }
        auto &p = emit(gfx::Kind::rect, x0, y0, x1, y1);
        if (angle != 0.f) {
            p.info[3] = clip_feather_rotated(x0, y0, x1, y1, angle);
        }
        premul(p.color, a);
        premul(p.color2, b);
        p.radii.fill(radius * scale_);
        p.params[3] = angle;
        p.info[2] = flag;
    }

    gfx::Prim &Painter::emit_zoomed(gfx::Kind kind, float x0, float y0, float w, float h) {
        if (zoom_ == 1) {
            return emit(kind, x0, y0, x0 + w, y0 + h);
        }
        x0 = zx_ + (x0 - zx_) * zoom_, y0 = zy_ + (y0 - zy_) * zoom_;
        return emit(kind, x0, y0, x0 + w * zoom_, y0 + h * zoom_);
    }

    void Painter::rect(Rect r, Color fill, float radius) {
        rect(r, fill, radius, {}, 0);
    }

    void Painter::rect(Rect r, Color fill, float radius, Color border, float border_width, float angle) {
        if (r.w <= 0 || r.h <= 0 || (fill.a * alpha_ <= 1.f / 512.f && (border_width <= 0 || border.a * alpha_ <= 1.f / 512.f))) {
            return;
        }
        float x0 = (r.x + ox_) * scale_, y0 = (r.y + oy_) * scale_;
        float x1 = (r.right() + ox_) * scale_, y1 = (r.bottom() + oy_) * scale_;
        // Keep 1px hairlines crisp on physical pixel rows/columns while letting surfaces and controls glide smoothly.
        if (radius == 0 && border_width == 0 && angle == 0) {
            if (r.h <= 1.f && r.w > 2.f) {
                y0 = snap(r.y + oy_);
                y1 = y0 + std::max(1.f, std::round(r.h * scale_));
            } else if (r.w <= 1.f && r.h > 2.f) {
                x0 = snap(r.x + ox_);
                x1 = x0 + std::max(1.f, std::round(r.w * scale_));
            }
        }
        if (clipped_out_rotated(x0, y0, x1, y1, angle)) {
            return;
        }
        auto &p = emit(gfx::Kind::rect, x0, y0, x1, y1);
        if (angle != 0.f) {
            p.info[3] = clip_feather_rotated(x0, y0, x1, y1, angle);
        }
        premul(p.color, fill);
        premul(p.color2, border);
        p.radii.fill(radius * scale_);
        p.params[0] = border_width > 0 ? std::max(1.f, border_width * scale_) : 0;
        p.params[3] = angle;
    }

    void Painter::rect(Rect r, Color fill, const std::array<float, 4> &radii) {
        if (r.w <= 0 || r.h <= 0 || fill.a * alpha_ <= 1.f / 512.f) {
            return;
        }
        const float x0 = (r.x + ox_) * scale_, y0 = (r.y + oy_) * scale_, x1 = (r.right() + ox_) * scale_, y1 = (r.bottom() + oy_) * scale_;
        if (clipped_out(x0, y0, x1, y1)) {
            return;
        }
        auto &p = emit(gfx::Kind::rect, x0, y0, x1, y1);
        premul(p.color, fill);
        std::ranges::transform(radii, p.radii.begin(), [this](float radius) {
            return radius * scale_;
        });
    }

    void Painter::gradient(Rect r, Color top, Color bottom, float radius, float angle) {
        emit_gradient(r, top, bottom, radius, gfx::flag_gradient, angle);
    }

    void Painter::hgradient(Rect r, Color left, Color right, float radius) {
        emit_gradient(r, left, right, radius, gfx::flag_hgradient);
    }

    void Painter::shimmer(Rect r, Color base, Color highlight, float radius, Shimmer band) {
        if (r.w <= 0 || r.h <= 0 || std::max(base.a, highlight.a) * alpha_ <= 1.f / 512.f || band.half_width <= 0.f) {
            return;
        }
        const float x0 = (r.x + ox_) * scale_, y0 = (r.y + oy_) * scale_, x1 = (r.right() + ox_) * scale_, y1 = (r.bottom() + oy_) * scale_;
        if (clipped_out(x0, y0, x1, y1)) {
            return;
        }
        auto &p = emit(gfx::Kind::rect, x0, y0, x1, y1);
        premul(p.color, base);
        premul(p.color2, highlight);
        p.radii.fill(radius * scale_);
        const float inv = 1.f / (band.half_width * scale_);
        p.params = {band.dx * inv, band.dy * inv, (band.at + ox_ * band.dx + oy_ * band.dy) / band.half_width, 0};
        p.info[2] = gfx::flag_shimmer;
    }

    void Painter::shadow(Rect r, float radius, float blur, Color color, bool cutout, std::optional<Rect> hole, float angle) {
        if (r.w <= 0 || r.h <= 0 || color.a * alpha_ <= 1.f / 512.f) {
            return;
        }
        const float sigma = std::max(0.5f, blur * 0.5f * scale_);
        const float pad = 3.f * sigma;
        const float x0 = (r.x + ox_) * scale_, y0 = (r.y + oy_) * scale_, x1 = (r.right() + ox_) * scale_, y1 = (r.bottom() + oy_) * scale_;
        if (clipped_out_rotated(x0, y0, x1, y1, angle, pad)) {
            return;
        }
        const float cy = (y0 + y1) * 0.5f;
        const float hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f;
        const float rad = std::clamp(radius * scale_, 0.f, std::min(hx, hy));
        const float rot_ry = angle == 0.f ? hy : (std::abs(std::sin(angle)) * hx + std::abs(std::cos(angle)) * hy);
        const float sh_min_y = cy - rot_ry - pad, sh_max_y = cy + rot_ry + pad;
        auto emit_strip = [&](const std::array<float, 4> &clip) {
            if (clip[2] <= clip[0] || clip[3] <= clip[1]) {
                return;
            }
            if (angle == 0.f && (x1 + pad <= clip[0] || y1 + pad <= clip[1] || x0 - pad >= clip[2] || y0 - pad >= clip[3])) {
                return;
            }
            auto &p = emit(gfx::Kind::shadow, x0, y0, x1, y1);
            p.clip = clip;
            p.info[3] = feather_ == 0u
                            ? 0u
                            : mask_feather(inherit_feather(clip_, feather_, clip), feather_top_end_, feather_bot_start_, std::max(sh_min_y, clip[1]), std::min(sh_max_y, clip[3]));
            premul(p.color, color);
            p.radii.fill(rad);
            p.params[1] = sigma;
            p.params[3] = angle;
            if (cutout) {
                p.info[2] = gfx::flag_cutout;
            }
        };
        auto split_around = [&](float ix0, float iy0, float ix1, float iy1) {
            if (ix1 <= ix0 || iy1 <= iy0) {
                return false;
            }
            const auto &c = clip_;
            const float mid_y0 = std::max(c[1], iy0), mid_y1 = std::min(c[3], iy1);
            emit_strip({c[0], c[1], c[2], std::min(c[3], iy0)});
            emit_strip({c[0], std::max(c[1], iy1), c[2], c[3]});
            emit_strip({c[0], mid_y0, std::min(c[2], ix0), mid_y1});
            emit_strip({std::max(c[0], ix1), mid_y0, c[2], mid_y1});
            return true;
        };
        if (angle == 0.f && cutout) {
            // Skip rasterizing the opaque interior masked out by FLAG_CUTOUT by splitting into 4 disjoint strips.
            if (split_around(std::ceil(x0 + rad + 1.f), std::ceil(y0 + rad + 1.f), std::floor(x1 - rad - 1.f), std::floor(y1 - rad - 1.f))) {
                return;
            }
        } else if (angle == 0.f && hole && hole->w > 0 && hole->h > 0) {
            if (split_around(std::ceil((hole->x + ox_) * scale_), std::ceil((hole->y + oy_) * scale_), std::floor((hole->right() + ox_) * scale_),
                             std::floor((hole->bottom() + oy_) * scale_))) {
                return;
            }
        }
        emit_strip(clip_);
    }

    void Painter::icon(std::string_view name, Rect r, Color color) {
        if (color.a * alpha_ <= 1.f / 512.f) {
            return;
        }
        int size = static_cast<int>(std::lround(std::min(r.w, r.h) * scale_));
        if (size <= 0) {
            return;
        }
        const float fsize = static_cast<float>(size);
        const float px_x0 = (r.x + ox_) * scale_ + (r.w * scale_ - fsize) * 0.5f;
        const float px_y0 = (r.y + oy_) * scale_ + (r.h * scale_ - fsize) * 0.5f;
        const float raw_x0 = zoom_ == 1 ? std::round(px_x0) : px_x0;
        const float raw_y0 = zoom_ == 1 ? std::round(px_y0) : px_y0;
        const float zx0 = zoom_ == 1 ? raw_x0 : zx_ + (raw_x0 - zx_) * zoom_;
        const float zy0 = zoom_ == 1 ? raw_y0 : zy_ + (raw_y0 - zy_) * zoom_;
        const float zsz = fsize * zoom_;
        if (!recording_ && clipped_out(zx0, zy0, zx0 + zsz, zy0 + zsz, 0.f)) {
            return;
        }
        if (atlas_) {
            const auto &e = atlas_->icon(name, size);
            if (!e.w) {
                return;
            }
            if (!clipped_out(zx0, zy0, zx0 + e.w * zoom_, zy0 + e.h * zoom_, 0.f)) {
                auto &p = emit_zoomed(gfx::Kind::glyph, raw_x0, raw_y0, e.w, e.h);
                premul(p.color, color);
                const float inv = atlas_->inv_size();
                p.uv[0] = e.x * inv, p.uv[1] = e.y * inv, p.uv[2] = (e.x + e.w) * inv, p.uv[3] = (e.y + e.h) * inv;
                p.info[1] = atlas_->texture();
            }
        }
        if (recording_) {
            note(name, r, color.a * alpha_, false, true);
        }
    }

    void Painter::image(Rect r, gfx::TextureId tex, float radius, Color tint, Rect uv, bool dither, float angle) {
        if (r.w <= 0 || r.h <= 0 || tint.a * alpha_ <= 1.f / 512.f) {
            return;
        }
        const float x0 = (r.x + ox_) * scale_, y0 = (r.y + oy_) * scale_, x1 = (r.right() + ox_) * scale_, y1 = (r.bottom() + oy_) * scale_;
        if (clipped_out_rotated(x0, y0, x1, y1, angle)) {
            return;
        }
        auto &p = emit(gfx::Kind::image, x0, y0, x1, y1);
        if (angle != 0.f) {
            p.info[3] = clip_feather_rotated(x0, y0, x1, y1, angle);
        }
        premul(p.color, tint);
        p.radii.fill(radius * scale_);
        p.uv[0] = uv.x, p.uv[1] = uv.y, p.uv[2] = uv.right(), p.uv[3] = uv.bottom();
        p.params[3] = angle;
        p.info[1] = tex;
        if (dither) {
            p.info[2] = gfx::flag_gradient;
        }
    }

    void Painter::arc(Rect r, float thickness, float start, float sweep, Color color) {
        if (r.w <= 0 || r.h <= 0 || sweep <= 0 || color.a * alpha_ <= 1.f / 512.f) {
            return;
        }
        const float x0 = (r.x + ox_) * scale_, y0 = (r.y + oy_) * scale_, x1 = (r.right() + ox_) * scale_, y1 = (r.bottom() + oy_) * scale_;
        if (clipped_out(x0, y0, x1, y1)) {
            return;
        }
        auto &p = emit(gfx::Kind::arc, x0, y0, x1, y1);
        premul(p.color, color);
        p.params[0] = thickness * scale_, p.params[1] = start, p.params[2] = sweep;
    }

    void Painter::wave(Rect r, float filled, float amplitude, float wavelength, float phase, Color color, Color rest, Pluck pluck, float from, float to) {
        if (r.w <= 0 || r.h <= 0 || std::max(color.a, rest.a) * alpha_ <= 1.f / 512.f) {
            return;
        }
        const float y = r.y + r.h / 2, h = amplitude + std::abs(pluck.lift) + r.h;
        const float x0 = (r.x + ox_) * scale_, y0 = (y + oy_ - h) * scale_, x1 = (r.right() + ox_) * scale_, y1 = (y + oy_ + h) * scale_;
        const bool sub = to > from;
        const float cx0 = sub ? std::max(clip_[0], x0 + from * scale_ - 1.f) : clip_[0];
        const float cx1 = sub ? std::min(clip_[2], x0 + to * scale_ + 1.f) : clip_[2];
        if (clipped_out(x0, y0, x1, y1) || (sub && cx1 <= cx0)) {
            return;
        }
        auto &p = emit(gfx::Kind::wave, x0, y0, x1, y1);
        if (sub) {
            p.clip[0] = cx0;
            p.clip[2] = cx1;
            p.uv[1] = from * scale_;
            p.uv[2] = to * scale_;
        }
        premul(p.color, color);
        premul(p.color2, rest);
        p.uv[0] = filled * scale_;
        p.params[0] = r.h * scale_, p.params[1] = amplitude * scale_, p.params[2] = wavelength * scale_, p.params[3] = phase;
        p.radii = {pluck.at * scale_, pluck.lift * scale_, std::max(pluck.spread, 1.f) * scale_, 0};
    }

    void Painter::glyphs(const text::Shaped &shaped, size_t count, float x, float baseline, const TextStyle &style) {
        const Color color = style.color;
        if (!atlas_ || count == 0 || zoom_ <= 0.f || std::max(color.a, wipe_ ? wipe_->rest.a : 0.f) * alpha_ == 0) {
            return;
        }
        const float px = style.size * scale_;
        const float bx = (x + ox_) * scale_, by = snap(baseline + oy_);
        const auto &c = clip_;
        if (zoom_ == 1.f && lifts_.empty() && (by - px * 1.6f >= c[3] || by + px * 0.8f <= c[1])) {
            return;
        }
        const bool subpixel = zoom_ == 1.f && px < 24.f;
        const uint32_t q = text::Atlas::quantize_size(px);
        std::array<float, 4> fg_premul{};
        premul(fg_premul, color);
        std::array<float, 4> wipe_premul{};
        float wipe_x = 0.f, wipe_half = 0.f;
        const bool has_wipe = wipe_.has_value();
        if (has_wipe) {
            premul(wipe_premul, wipe_->rest);
            wipe_x = zx_ + ((wipe_->at + ox_) * scale_ - zx_) * zoom_;
            wipe_half = std::max(0.5f, wipe_->soft * scale_ * zoom_ * 0.5f);
        }
        const float outline = style.outline * scale_ * zoom_;
        auto &dest = deferring_ ? deferred_ : prims_;
        // Cull against the unscaled clip before touching the atlas, including during zoom transitions.
        const float left = (zoom_ == 1.f ? c[0] : zx_ + (c[0] - zx_) / zoom_) - px * 2.5f;
        const float right = (zoom_ == 1.f ? c[2] : zx_ + (c[2] - zx_) / zoom_) + px * 1.5f;
        const bool has_lifts = !lifts_.empty();
        size_t lift_idx = 0;
        uint32_t prev_cluster = 0;
        for (size_t i = 0; i < count; ++i) {
            const auto &g = shaped.glyphs[i];
            const float pen = bx + g.x * px;
            if (pen < left || pen > right) {
                continue;
            }
            const float whole = std::floor(pen);
            const int sub = subpixel ? std::min(3, static_cast<int>((pen - whole) * 4.f)) : 0;
            const auto &e = atlas_->glyph_q(g.face, g.gid, q, sub);
            if (!e.w || (e.color && outline > 0)) {
                continue;
            }
            float x0 = whole + e.left;
            float y0 = (g.y == 0.f ? by : by - std::round(g.y * px)) - e.top;
            float gw = e.w, gh = e.h;
            if (has_lifts) {
                if (g.cluster < prev_cluster) {
                    lift_idx = static_cast<size_t>(std::ranges::upper_bound(lifts_, g.cluster, {}, &Lift::from) - lifts_.begin());
                } else {
                    while (lift_idx < lifts_.size() && lifts_[lift_idx].from <= g.cluster) {
                        ++lift_idx;
                    }
                }
                prev_cluster = g.cluster;
                if (lift_idx > 0) {
                    const auto &l = lifts_[lift_idx - 1];
                    y0 -= l.dy * scale_;
                    if (float swell = l.scale; swell != 1.f) {
                        // The glyph keeps its raster and swells about its centre and the baseline.
                        gw *= swell, gh *= swell;
                        x0 += (e.w - gw) * 0.5f, y0 = by + (y0 - by) * swell;
                    }
                }
            }
            const float zx0 = zoom_ == 1.f ? x0 : zx_ + (x0 - zx_) * zoom_;
            const float zy0 = zoom_ == 1.f ? y0 : zy_ + (y0 - zy_) * zoom_;
            const float zw = gw * zoom_, zh = gh * zoom_;
            if (clipped_out(zx0, zy0, zx0 + zw, zy0 + zh, e.color || outline > 0 ? outline + 1.f : 0.f)) {
                continue;
            }
            if (e.color) {
                // Emoji keep their own colours and take only the text's alpha.
                auto &p = dest.emplace_back();
                p.rect = {zx0, zy0, zw, zh};
                p.clip = clip_;
                premul(p.color, {1, 1, 1, color.a});
                const float cinv = atlas_->color_inv_size();
                p.uv = {e.x * cinv, e.y * cinv, (e.x + e.w) * cinv, (e.y + e.h) * cinv};
                p.info[0] = static_cast<uint32_t>(gfx::Kind::image);
                p.info[1] = atlas_->color_texture();
                p.info[3] = clip_feather(zy0 - 1.f, zy0 + zh + 1.f);
                continue;
            }
            const float inv = atlas_->inv_size();
            auto &p = dest.emplace_back();
            p.rect = {zx0, zy0, zw, zh};
            p.clip = clip_;
            p.uv = {e.x * inv, e.y * inv, (e.x + e.w) * inv, (e.y + e.h) * inv};
            p.color = fg_premul;
            p.info[0] = static_cast<uint32_t>(gfx::Kind::glyph);
            p.info[1] = atlas_->texture();
            p.info[3] = clip_feather(zy0 - outline, zy0 + zh + outline);
            if (outline > 0) {
                p.params[2] = outline;
                p.info[2] = gfx::flag_outline;
            }
            if (has_wipe) {
                p.color2 = wipe_premul;
                p.params[0] = wipe_x;
                p.params[1] = wipe_half;
                p.info[2] |= gfx::flag_gradient;
            }
        }
    }

    void Painter::note(std::string_view s, float x, float baseline, float width, const TextStyle &style, bool ellipsized) {
        const float a = ascent(style.size);
        note(s, {x, baseline - a, width, a + descent(style.size)}, std::max(style.color.a, wipe_ ? wipe_->rest.a : 0.f) * alpha_, ellipsized, false);
    }

    void Painter::note(std::string_view s, Rect box, float alpha, bool ellipsized, bool icon) {
        if (s.empty() || alpha <= 0) {
            return;
        }
        // As drawn: zoomed about its centre, then cut by the clip.
        const float cx = zx_ / scale_ - ox_, cy = zy_ / scale_ - oy_;
        const float x0 = cx + (box.x - cx) * zoom_, y0 = cy + (box.y - cy) * zoom_;
        const float x1 = x0 + box.w * zoom_, y1 = y0 + box.h * zoom_;
        const auto &c = clip_;
        const float left = std::max(x0, c[0] / scale_ - ox_), top = std::max(y0, c[1] / scale_ - oy_);
        const float right = std::min(x1, c[2] / scale_ - ox_), bottom = std::min(y1, c[3] / scale_ - oy_);
        if (right <= left || bottom <= top) {
            return;
        }
        const bool clipped = right - left < (x1 - x0) - 0.75f || bottom - top < (y1 - y0) - 0.75f;
        runs_.push_back({std::string(s), {left, top, right - left, bottom - top}, alpha, ellipsized || clipped, icon});
    }

    float Painter::text_shaped(float x, float baseline, std::string_view s, const text::Shaped &shaped, const TextStyle &style, float max_width) {
        float width = shaped.width * style.size;
        if (width <= max_width) {
            glyphs(shaped, shaped.glyphs.size(), x, baseline, style);
            if (recording_) {
                note(s, x, baseline, width, style, false);
            }
            return width;
        }
        // Keep whole clusters that fit before the ellipsis.
        const auto &dots = shaper_.shape("…", style.features & (text::medium | text::semibold | text::lyrics), style.face);
        if (max_width < dots.width * style.size) {
            return 0.f;
        }
        const float limit = (max_width - dots.width * style.size) / style.size;
        size_t n = 0;
        while (n < shaped.glyphs.size()) {
            float end = n + 1 < shaped.glyphs.size() ? shaped.glyphs[n + 1].x : shaped.width;
            if (end > limit) {
                break;
            }
            ++n;
        }
        // A cluster may span several glyphs (marks); cut at its first glyph.
        while (n > 0 && n < shaped.glyphs.size() && shaped.glyphs[n].cluster == shaped.glyphs[n - 1].cluster) {
            --n;
        }
        float cut = n < shaped.glyphs.size() ? shaped.glyphs[n].x : shaped.width;
        glyphs(shaped, n, x, baseline, style);
        glyphs(dots, dots.glyphs.size(), x + cut * style.size, baseline, style);
        if (recording_) {
            note(s, x, baseline, (cut + dots.width) * style.size, style, true);
        }
        return (cut + dots.width) * style.size;
    }

    float Painter::text(float x, float baseline, std::string_view s, const TextStyle &style, float max_width) {
        if (s.empty() || max_width <= 0.f) {
            return 0.f;
        }
        if (!recording_ && zoom_ == 1.f && lifts_.empty()) {
            const float px = style.size * scale_;
            const float by = snap(baseline + oy_);
            const auto &c = clip_;
            if (by - px * 1.6f >= c[3] || by + px * 0.8f <= c[1]) {
                return 0.f;
            }
            if (std::max(style.color.a, wipe_ ? wipe_->rest.a : 0.f) * alpha_ == 0.f) {
                return 0.f;
            }
        }
        return text_shaped(x, baseline, s, shaper_.shape(s, style.features, style.face), style, max_width);
    }

    float Painter::text_in_shaped(Rect r, std::string_view s, const text::Shaped &shaped, const TextStyle &style, Align align) {
        float x = r.x;
        float max_w = r.w;
        if (align != Align::left) {
            const float measured = shaped.width * style.size;
            if (measured <= r.w) {
                x += align == Align::center ? (r.w - measured) / 2 : r.w - measured;
                max_w = measured + 0.5f;
            }
        }
        const float a = ascent(style.size), d = descent(style.size);
        return text_shaped(x, r.y + (r.h - a - d) / 2 + a, s, shaped, style, max_w);
    }

    float Painter::text_in(Rect r, std::string_view s, const TextStyle &style, Align align) {
        if (s.empty() || r.w <= 0.f) {
            return 0.f;
        }
        if (!recording_ && zoom_ == 1.f && lifts_.empty()) {
            const float px = style.size * scale_;
            const float a = ascent(style.size), d = descent(style.size);
            const float by = snap(r.y + (r.h - a - d) / 2 + a + oy_);
            const auto &c = clip_;
            if (by - px * 1.6f >= c[3] || by + px * 0.8f <= c[1]) {
                return 0.f;
            }
            if (std::max(style.color.a, wipe_ ? wipe_->rest.a : 0.f) * alpha_ == 0.f) {
                return 0.f;
            }
        }
        return text_in_shaped(r, s, shaper_.shape(s, style.features, style.face), style, align);
    }

    float Painter::measure(std::string_view s, const TextStyle &style) {
        return shaper_.shape(s, style.features, style.face).width * style.size;
    }

    void Painter::push_clip(Rect r, float feather_top, float feather_bottom) {
        clips_.push_back(clip_);
        feathers_.push_back(feather_);
        const std::array<float, 4> next{std::max(clip_[0], snap(r.x + ox_)), std::max(clip_[1], snap(r.y + oy_)), std::min(clip_[2], snap(r.right() + ox_)),
                                        std::min(clip_[3], snap(r.bottom() + oy_))};
        const uint32_t exp_top = feather_top > 0.f ? pack_feather(feather_top * scale_) : 0u;
        const uint32_t exp_bot = feather_bottom > 0.f ? pack_feather(feather_bottom * scale_) : 0u;
        feather_ = inherit_feather(clip_, feather_, next, exp_top, exp_bot);
        clip_ = next;
        sync_feather_bounds();
    }

    void Painter::pop_clip() {
        clip_ = clips_.back();
        clips_.pop_back();
        feather_ = feathers_.back();
        feathers_.pop_back();
        sync_feather_bounds();
    }

    // Line breaking at spaces and around CJK characters, from a single shaping pass. The lines point into s.
    void Painter::wrap_into(std::vector<std::string_view> &out, std::string_view s, float size, float width, uint8_t features, bool balanced) {
        const text::Shaped &sh = shape(s, {.size = size, .features = features});
        if (sh.width * size <= width || sh.glyphs.size() < 2) {
            out.push_back(s);
            return;
        }
        auto at = [&](size_t byte) -> char32_t {
            if (byte >= s.size()) {
                return 0;
            }
            size_t i = byte;
            return utf8::decode(s, i);
        };
        auto is_opening = [](char32_t cp) {
            if (cp < 0x80) {
                return cp == '(' || cp == '[' || cp == '{';
            }
            return std::u32string_view(U"（｛〈《\u300c\u300e【〔〖〘〚“‘").contains(cp);
        };
        auto is_closing = [](char32_t cp) {
            if (cp < 0x80) {
                return cp == ')' || cp == ']' || cp == '}';
            }
            return std::u32string_view(U"，。、；：？！）｝\u300d\u300f》〉】〕〗〙〛”’…").contains(cp);
        };
        auto emit = [&](size_t from, size_t to) {
            if (to <= from || from >= s.size()) {
                return;
            }
            std::string_view v = s.substr(from, std::min(to, s.size()) - from);
            while (v.ends_with(' ')) {
                v.remove_suffix(1);
            }
            while (v.starts_with(' ')) {
                v.remove_prefix(1);
            }
            if (!v.empty()) {
                out.push_back(v);
            }
        };
        const auto &g = sh.glyphs;
        auto is_space_glyph = [&](size_t idx) {
            const uint32_t cb = g[idx].cluster;
            return cb < s.size() && s[cb] == ' ';
        };
        auto span_width = [&](size_t a, size_t b) {
            while (a < b && is_space_glyph(a)) {
                ++a;
            }
            while (b > a && is_space_glyph(b - 1)) {
                --b;
            }
            return a < b ? ((b < g.size() ? g[b].x : sh.width) - g[a].x) * size : 0.f;
        };

        bool monotonic = true;
        for (size_t i = 1; i < g.size(); ++i) {
            if (g[i].cluster < g[i - 1].cluster) {
                monotonic = false;
                break;
            }
        }
        if (!monotonic) {
            // HarfBuzz emits RTL runs in visual order (descending clusters); wrap in logical byte order so lines aren't dropped.
            struct Cluster {
                uint32_t byte;
                float width;
            };
            std::vector<Cluster> clusters;
            clusters.reserve(g.size());
            for (size_t i = 0; i < g.size();) {
                size_t next = i + 1;
                while (next < g.size() && g[next].cluster == g[i].cluster) {
                    ++next;
                }
                const float right = next < g.size() ? g[next].x : sh.width;
                clusters.push_back({g[i].cluster, (right - g[i].x) * size});
                i = next;
            }
            std::ranges::sort(clusters, {}, &Cluster::byte);
            size_t start = 0, candidate = 0;
            float used = 0.f;
            char32_t prev_cp = at(clusters[0].byte);
            bool prev_wide = prev_cp >= 0x2e80;
            for (size_t i = 0; i < clusters.size(); ++i) {
                if (i > 0) {
                    const uint32_t c = clusters[i].byte;
                    const char32_t cp = at(c);
                    const bool cur_wide = cp >= 0x2e80;
                    if (c > 0 && c < s.size() && (s[c - 1] == ' ' || cur_wide || prev_wide) && !is_closing(cp) && !is_opening(prev_cp)) {
                        candidate = i;
                    }
                    prev_cp = cp;
                    prev_wide = cur_wide;
                }
                used += clusters[i].width;
                if (i > start && used > width && candidate > start) {
                    emit(start == 0 ? 0 : clusters[start].byte, clusters[candidate].byte);
                    while (start < candidate) {
                        used -= clusters[start++].width;
                    }
                }
            }
            emit(start == 0 ? 0 : clusters[start].byte, s.size());
            return;
        }

        std::inplace_vector<size_t, 256> cands;
        bool can_balance = balanced && width > 0.f;
        if (can_balance) {
            cands.push_back(0);
        }

        const size_t base_out = out.size();
        size_t start = 0, candidate = 0;
        uint32_t prev_cluster = g[0].cluster;
        char32_t prev_cp = at(prev_cluster);
        bool prev_wide = prev_cp >= 0x2e80;
        for (size_t i = 1; i < g.size(); ++i) {
            const uint32_t c = g[i].cluster;
            if (c != prev_cluster) {
                const char32_t cp = at(c);
                const bool cur_wide = cp >= 0x2e80;
                if (c > 0 && c < s.size() && (s[c - 1] == ' ' || cur_wide || prev_wide) && !is_closing(cp) && !is_opening(prev_cp)) {
                    candidate = i;
                    if (can_balance) {
                        if (span_width(cands.back(), i) <= 0.f) {
                            cands.back() = i;
                        } else if (cands.size() < cands.capacity() - 1) {
                            cands.push_back(i);
                        } else {
                            can_balance = false;
                        }
                    }
                }
                prev_cluster = c;
                prev_cp = cp;
                prev_wide = cur_wide;
            }
            float end = (i + 1 < g.size() ? g[i + 1].x : sh.width) - g[start].x;
            if (end * size > width && candidate > start) {
                emit(g[start].cluster, g[candidate].cluster);
                start = candidate;
            }
        }
        emit(g[start].cluster, s.size());

        const size_t line_count = out.size() - base_out;
        if (can_balance && line_count >= 2 && line_count <= 4) {
            if (span_width(cands.back(), g.size()) <= 0.f) {
                cands.back() = g.size();
            } else {
                cands.push_back(g.size());
            }
            const size_t m = cands.size() - 1;
            if (m >= line_count) {
                constexpr float inf = std::numeric_limits<float>::infinity();
                std::array<std::array<float, 256>, 5> dp;
                std::array<std::array<uint16_t, 256>, 5> prev;
                for (size_t l = 0; l <= line_count; ++l) {
                    std::fill_n(dp[l].begin(), m + 1, inf);
                }
                dp[0][0] = 0.f;
                const float avg = span_width(cands.front(), cands.back()) / static_cast<float>(line_count);
                for (size_t l = 1; l <= line_count; ++l) {
                    const float target = avg * (1.f + 0.01f * (0.5f * static_cast<float>(line_count - 1) - static_cast<float>(l - 1)));
                    const size_t max_q = m - (line_count - l);
                    for (size_t q = l; q <= max_q; ++q) {
                        for (size_t p = q; p-- > l - 1;) {
                            const float w = span_width(cands[p], cands[q]);
                            if (q > p + 1 && w > width + 1e-3f) {
                                break;
                            }
                            if (dp[l - 1][p] < inf) {
                                const float d = w - target;
                                const float cost = dp[l - 1][p] + d * d;
                                if (cost < dp[l][q]) {
                                    dp[l][q] = cost;
                                    prev[l][q] = static_cast<uint16_t>(p);
                                }
                            }
                        }
                    }
                }
                if (dp[line_count][m] < inf) {
                    std::array<size_t, 5> idx{};
                    idx[line_count] = m;
                    for (size_t l = line_count; l > 0; --l) {
                        idx[l - 1] = prev[l][idx[l]];
                    }
                    out.resize(base_out);
                    for (size_t l = 0; l < line_count; ++l) {
                        const size_t a = cands[idx[l]], b = cands[idx[l + 1]];
                        emit(a < g.size() ? g[a].cluster : s.size(), b < g.size() ? g[b].cluster : s.size());
                    }
                }
            }
        }
    }

    void Painter::wrap_lines_into(std::vector<std::string_view> &out, std::string_view s, float size, float width, uint8_t features, bool balanced) {
        out.clear();
        for (auto part : std::views::split(s, '\n')) {
            wrap_into(out, std::string_view(part.begin(), part.end()), size, width, features, balanced);
        }
    }

    std::vector<std::string_view> Painter::wrap_lines(std::string_view s, float size, float width, uint8_t features, bool balanced) {
        std::vector<std::string_view> out;
        wrap_lines_into(out, s, size, width, features, balanced);
        return out;
    }

} // namespace lyren::ui
