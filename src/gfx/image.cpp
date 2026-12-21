#include "gfx/image.hpp"

#include <gif_lib.h>
#include <jpeglib.h>
#include <png.h>
#include <turbojpeg.h>
#include <webp/decode.h>
#include <webp/demux.h>

#include <csetjmp>
#include <cstring>
#include <algorithm>
#include <array>
#include <cmath>
#include <experimental/scope>
#include <numbers>

namespace lyren::gfx {

    static constexpr uint32_t max_image_dim = 8192;
    static constexpr uint64_t max_image_pixels = 32ull << 20;

    static bool valid_dimensions(int w, int h) {
        return w > 0 && h > 0 && static_cast<uint32_t>(w) <= max_image_dim && static_cast<uint32_t>(h) <= max_image_dim &&
               static_cast<uint64_t>(w) * static_cast<uint64_t>(h) <= max_image_pixels;
    }

    static Image crop_square(Image img) {
        uint32_t s = std::min(img.w, img.h);
        if (img.w == img.h) {
            return img;
        }
        Image out{s, s, std::vector<uint8_t>(static_cast<size_t>(s) * s * 4)};
        uint32_t x0 = (img.w - s) / 2, y0 = (img.h - s) / 2;
        for (uint32_t y = 0; y < s; ++y) {
            std::copy_n(img.px.data() + (static_cast<size_t>(y + y0) * img.w + x0) * 4, static_cast<size_t>(s) * 4, out.px.data() + static_cast<size_t>(y) * s * 4);
        }
        return out;
    }

    namespace {
        struct BoxSpan {
            uint32_t i0 = 0, i1 = 0;
            float w0 = 0, w1 = 0;
        };

        struct TargetBox {
            uint32_t x0 = 0, y0 = 0, cw = 0, ch = 0, out_w = 0, out_h = 0;
        };

        TargetBox compute_target_box(uint32_t w, uint32_t h, uint32_t target, bool whole) {
            const uint32_t cw = whole ? w : std::min(w, h), ch = whole ? h : cw;
            const uint32_t x0 = (w - cw) / 2, y0 = (h - ch) / 2;
            uint32_t out_w = cw, out_h = ch;
            if (!whole && cw > target) {
                out_w = out_h = target;
            } else if (whole && (cw > target || ch > target)) {
                const float k = static_cast<float>(target) / static_cast<float>(std::max(cw, ch));
                out_w = std::max(1u, static_cast<uint32_t>(std::lround(cw * k)));
                out_h = std::max(1u, static_cast<uint32_t>(std::lround(ch * k)));
            }
            return {x0, y0, cw, ch, out_w, out_h};
        }

        std::vector<BoxSpan> build_box_spans(uint32_t src_n, uint32_t dst_n) {
            const double scale = static_cast<double>(src_n) / dst_n;
            std::vector<BoxSpan> spans(src_n);
            for (uint32_t c = 0; c < src_n; ++c) {
                const uint32_t i0 = std::min(dst_n - 1, static_cast<uint32_t>(c / scale));
                const double split = static_cast<double>(i0 + 1) * scale;
                if (i0 + 1 < dst_n && split < c + 1.0) {
                    spans[c] = {i0, i0 + 1, static_cast<float>(split - c), static_cast<float>(c + 1.0 - split)};
                } else {
                    spans[c] = {i0, i0, 1.f, 0.f};
                }
            }
            return spans;
        }

        void add_weighted_pixel(float *r0, float *r1, const BoxSpan &xs, float wy0, float wy1, const uint8_t *p) {
            const float w00 = wy0 * xs.w0;
            for (int c = 0; c < 4; ++c) {
                r0[xs.i0 * 4 + c] += p[c] * w00;
            }
            if (xs.w1 > 0.f) {
                const float w01 = wy0 * xs.w1;
                for (int c = 0; c < 4; ++c) {
                    r0[xs.i1 * 4 + c] += p[c] * w01;
                }
            }
            if (wy1 > 0.f) {
                const float w10 = wy1 * xs.w0;
                for (int c = 0; c < 4; ++c) {
                    r1[xs.i0 * 4 + c] += p[c] * w10;
                }
                if (xs.w1 > 0.f) {
                    const float w11 = wy1 * xs.w1;
                    for (int c = 0; c < 4; ++c) {
                        r1[xs.i1 * 4 + c] += p[c] * w11;
                    }
                }
            }
        }

        auto image_rows(Image &img) {
            return [&img](uint32_t y) {
                return img.px.data() + static_cast<size_t>(y) * img.w * 4;
            };
        }

        // Two-row rolling box accumulator for sequential scanline downscaling (keeps accumulator memory at O(out_w)).
        struct RollingBoxScaler {
            // A destination column covers two weighted edges and a run of whole source pixels.
            struct Columns {
                uint32_t first, last;
                float left, right;
            };
            uint32_t out_w = 0, out_h = 0, cur_j = 0;
            double sy = 1, inv_sy = 1;
            float inv_area = 1;
            std::vector<Columns> columns;
            std::vector<float> row0, row1;

            void reset(uint32_t cw, uint32_t ch, uint32_t ow, uint32_t oh) {
                out_w = ow;
                out_h = oh;
                cur_j = 0;
                sy = static_cast<double>(ch) / oh;
                inv_sy = 1.0 / sy;
                inv_area = static_cast<float>(static_cast<double>(ow) * oh / (static_cast<double>(cw) * ch));
                columns.resize(ow);
                const float inv_ow = 1.f / static_cast<float>(ow);
                for (uint32_t x = 0; x < ow; ++x) {
                    const uint64_t left = static_cast<uint64_t>(x) * cw, right = left + cw - 1;
                    const auto first = static_cast<uint32_t>(left / ow), last = static_cast<uint32_t>(right / ow);
                    columns[x] = {first, last, static_cast<float>(ow - left % ow) * inv_ow, first == last ? 0.f : static_cast<float>(1 + right % ow) * inv_ow};
                }
                row0.assign(static_cast<size_t>(ow) * 4, 0.f);
                row1.assign(static_cast<size_t>(ow) * 4, 0.f);
            }

            RollingBoxScaler() = default;
            RollingBoxScaler(uint32_t cw_in, uint32_t ch_in, uint32_t ow, uint32_t oh) {
                reset(cw_in, ch_in, ow, oh);
            }

            template <bool TwoRows>
            // GCC instruments target_clones IFUNC resolvers under TSan, crashing in ld.so before libtsan initializes.
#if defined(__x86_64__) && !defined(__AVX2__) && !defined(__SANITIZE_THREAD__)
            [[gnu::target_clones("default", "arch=x86-64-v3")]]
#endif
            static void accum_row(float *__restrict r0, float *__restrict r1, const Columns *__restrict cols, uint32_t out_w, const uint8_t *__restrict src, float wy0, float wy1) {
                for (uint32_t x = 0; x < out_w; ++x) {
                    const auto [first, last, left, right] = cols[x];
                    uint32_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
                    for (uint32_t sx = first + 1; sx < last; ++sx) {
                        const uint8_t *p = src + static_cast<size_t>(sx) * 4;
                        s0 += p[0];
                        s1 += p[1];
                        s2 += p[2];
                        s3 += p[3];
                    }
                    const uint8_t *pf = src + static_cast<size_t>(first) * 4;
                    const uint8_t *pl = src + static_cast<size_t>(last) * 4;
                    const float v0 = static_cast<float>(s0) + left * pf[0] + right * pl[0];
                    const float v1 = static_cast<float>(s1) + left * pf[1] + right * pl[1];
                    const float v2 = static_cast<float>(s2) + left * pf[2] + right * pl[2];
                    const float v3 = static_cast<float>(s3) + left * pf[3] + right * pl[3];
                    const size_t o = static_cast<size_t>(x) * 4;
                    r0[o + 0] += v0 * wy0;
                    r0[o + 1] += v1 * wy0;
                    r0[o + 2] += v2 * wy0;
                    r0[o + 3] += v3 * wy0;
                    if constexpr (TwoRows) {
                        r1[o + 0] += v0 * wy1;
                        r1[o + 1] += v1 * wy1;
                        r1[o + 2] += v2 * wy1;
                        r1[o + 3] += v3 * wy1;
                    }
                }
            }

            template <class RowFn>
            void flush_row(RowFn &&dst, uint32_t j) {
                uint8_t *__restrict out = dst(j);
                const float *__restrict src = row0.data();
                const size_t n = row0.size();
                const float scale = inv_area;
                for (size_t i = 0; i < n; ++i) {
                    out[i] = static_cast<uint8_t>(std::clamp(src[i] * scale, 0.f, 255.f) + 0.5f);
                }
            }

            template <class RowFn>
            void advance_to(RowFn &&dst, uint32_t target_j) {
                while (cur_j < target_j) {
                    flush_row(dst, cur_j);
                    row0.swap(row1);
                    std::ranges::fill(row1, 0.f);
                    ++cur_j;
                }
            }

            template <class RowFn>
            void add_row(RowFn &&dst, uint32_t cy, const uint8_t *src_rgba) {
                const uint32_t j0 = std::min(out_h - 1, static_cast<uint32_t>(cy * inv_sy));
                advance_to(dst, j0);
                const double ysplit = static_cast<double>(j0 + 1) * sy;
                float wy0 = 1.f, wy1 = 0.f;
                if (j0 + 1 < out_h && ysplit < cy + 1.0) {
                    wy0 = static_cast<float>(ysplit - cy);
                    wy1 = static_cast<float>(cy + 1.0 - ysplit);
                }
                if (wy1 > 0.f) {
                    accum_row<true>(row0.data(), row1.data(), columns.data(), out_w, src_rgba, wy0, wy1);
                } else {
                    accum_row<false>(row0.data(), nullptr, columns.data(), out_w, src_rgba, wy0, 0.f);
                }
            }

            template <class RowFn>
            void finish(RowFn &&dst) {
                advance_to(dst, out_h - 1);
                flush_row(dst, out_h - 1);
            }
        };

        // JPEG output is consumed in scanline order, including the final box filter between native DCT scales.
        struct JpegRows {
            struct Error : jpeg_error_mgr {
                std::jmp_buf jump;
                std::string *message;
            } err{};
            jpeg_decompress_struct dec{};
            TargetBox box;
            std::vector<uint8_t> scan;
            RollingBoxScaler scaler;
            bool partial = false;

            JpegRows() = default;
            JpegRows(const JpegRows &) = delete;
            JpegRows &operator=(const JpegRows &) = delete;
            ~JpegRows() {
                jpeg_destroy_decompress(&dec);
            }

            bool open(std::span<const uint8_t> data, uint32_t size, bool whole, std::string &error) {
                dec.err = jpeg_std_error(&err);
                err.message = &error;
                err.output_message = [](j_common_ptr) {};
                err.error_exit = [](j_common_ptr c) {
                    auto &e = *static_cast<Error *>(c->err);
                    std::array<char, JMSG_LENGTH_MAX> msg;
                    e.format_message(c, msg.data());
                    *e.message = msg.data();
                    std::longjmp(e.jump, 1);
                };
                if (setjmp(err.jump)) {
                    return false;
                }
                jpeg_create_decompress(&dec);
                jpeg_mem_src(&dec, data.data(), data.size());
                jpeg_read_header(&dec, TRUE);
                if (!valid_dimensions(dec.image_width, dec.image_height)) {
                    error = "Image dimensions are too large";
                    return false;
                }
                // Only DCT streams support native scaling and cropping. Lossless JPEG uses predictor parameters in SOS.
                partial = dec.progressive_mode || dec.Se == DCTSIZE2 - 1;
                tjscalingfactor scale{1, 1};
                if (partial) {
                    const auto side = whole ? std::max(dec.image_width, dec.image_height) : std::min(dec.image_width, dec.image_height);
                    int n = 0;
                    const auto *factors = tj3GetScalingFactors(&n);
                    for (const auto f : std::span(factors, static_cast<size_t>(n))) {
                        const auto scaled_side = TJSCALED(side, f);
                        if (scaled_side >= size && scaled_side < TJSCALED(side, scale)) {
                            scale = f;
                        }
                    }
                    dec.scale_num = scale.num;
                    dec.scale_denom = scale.denom;
                }
                dec.out_color_space = JCS_EXT_RGBA;
                jpeg_start_decompress(&dec);
                box = compute_target_box(dec.output_width, dec.output_height, std::max(1u, size), whole);
                if (partial && box.cw < dec.output_width) {
                    // Keep chroma neighbours on both edges. libjpeg rounds the left edge down to an MCU boundary.
                    const auto pad = static_cast<JDIMENSION>(TJSCALED(dec.max_h_samp_factor * DCTSIZE, scale));
                    JDIMENSION left = box.x0 - std::min(box.x0, pad);
                    JDIMENSION width = std::min(dec.output_width, box.x0 + box.cw + pad) - left;
                    jpeg_crop_scanline(&dec, &left, &width);
                    box.x0 -= left;
                }
                if (partial && box.y0) {
                    jpeg_skip_scanlines(&dec, box.y0);
                }
                if (box.cw != box.out_w || box.ch != box.out_h) {
                    scaler.reset(box.cw, box.ch, box.out_w, box.out_h);
                }
                if (scaler.out_w || dec.output_width != box.cw) {
                    scan.resize(static_cast<size_t>(dec.output_width) * 4);
                }
                return true;
            }

            void read_row(uint32_t y, std::span<uint8_t> out) {
                auto dest = [&](uint32_t) {
                    return out.data();
                };
                while (dec.output_scanline < box.y0 + box.ch) {
                    const uint32_t sy = dec.output_scanline;
                    auto *row = scan.empty() ? out.data() : scan.data();
                    jpeg_read_scanlines(&dec, &row, 1);
                    if (sy < box.y0) {
                        continue;
                    }
                    const auto *crop = row + static_cast<size_t>(box.x0) * 4;
                    if (!scaler.out_w) {
                        if (!scan.empty()) {
                            std::copy_n(crop, out.size(), out.data());
                        }
                        return;
                    }
                    scaler.add_row(dest, sy - box.y0, crop);
                    if (scaler.cur_j > y) {
                        return;
                    }
                }
                scaler.finish(dest);
            }

            // A texture supplies its whole destination. A PNG supplies one reusable row.
            bool read(uint32_t first, std::span<uint8_t> pixels) {
                if (setjmp(err.jump)) {
                    return false;
                }
                const size_t stride = static_cast<size_t>(box.out_w) * 4;
                for (size_t offset = 0; offset < pixels.size(); offset += stride) {
                    read_row(first + static_cast<uint32_t>(offset / stride), pixels.subspan(offset, stride));
                }
                return true;
            }

            bool finish() {
                if (setjmp(err.jump)) {
                    return false;
                }
                if (partial && dec.output_scanline < dec.output_height) {
                    jpeg_skip_scanlines(&dec, dec.output_height - dec.output_scanline);
                }
                if (dec.output_scanline < dec.output_height) {
                    scan.resize(static_cast<size_t>(dec.output_width) * 4);
                    while (dec.output_scanline < dec.output_height) {
                        auto *row = scan.data();
                        jpeg_read_scanlines(&dec, &row, 1);
                    }
                }
                return jpeg_finish_decompress(&dec);
            }
        };

        Image decode_jpeg(std::span<const uint8_t> data, uint32_t size, bool whole, std::string &error) {
            JpegRows rows;
            if (!rows.open(data, size, whole, error)) {
                return {};
            }
            const auto &box = rows.box;
            Image img{box.out_w, box.out_h, std::vector<uint8_t>(static_cast<size_t>(box.out_w) * box.out_h * 4)};
            return rows.read(0, img.px) && rows.finish() ? std::move(img) : Image{};
        }

        struct PngState {
            std::span<const uint8_t> data;
            size_t at = 0;
            uint32_t target = 1;
            bool whole = false;
            Image img;
            std::string error;
            std::vector<uint8_t> row;
            std::vector<float> acc;
            std::vector<BoxSpan> xspans, yspans;
            RollingBoxScaler scaler;
        };

        void premultiply_rgba(uint8_t *__restrict px, size_t count) {
            for (size_t i = 0; i < count; i += 4) {
                const uint32_t a = px[i + 3];
                const uint32_t t0 = px[i + 0] * a + 128u;
                const uint32_t t1 = px[i + 1] * a + 128u;
                const uint32_t t2 = px[i + 2] * a + 128u;
                px[i + 0] = static_cast<uint8_t>((t0 + (t0 >> 8)) >> 8);
                px[i + 1] = static_cast<uint8_t>((t1 + (t1 >> 8)) >> 8);
                px[i + 2] = static_cast<uint8_t>((t2 + (t2 >> 8)) >> 8);
            }
        }

        void read_png_stream(png_structp png, png_infop info, PngState &st) {
            png_set_read_fn(png, &st, [](png_structp p, png_bytep out, png_size_t n) {
                auto &s = *static_cast<PngState *>(png_get_io_ptr(p));
                if (s.data.size() - s.at < n) {
                    png_error(p, "Truncated PNG image");
                }
                std::memcpy(out, s.data.data() + s.at, n);
                s.at += n;
            });
            png_set_alpha_mode(png, PNG_ALPHA_PNG, PNG_DEFAULT_sRGB);
            png_read_info(png, info);
            const uint32_t w = png_get_image_width(png, info), h = png_get_image_height(png, info);
            if (!valid_dimensions(static_cast<int>(w), static_cast<int>(h))) {
                png_error(png, "Image dimensions are too large");
            }
            const bool has_alpha = (png_get_color_type(png, info) & PNG_COLOR_MASK_ALPHA) != 0 || png_get_valid(png, info, PNG_INFO_tRNS) != 0;
            png_set_expand(png);
            png_set_strip_16(png);
            png_set_gray_to_rgb(png);
            png_set_add_alpha(png, 0xff, PNG_FILLER_AFTER);
            const int passes = png_set_interlace_handling(png);
            png_read_update_info(png, info);

            const TargetBox tb = compute_target_box(w, h, st.target, st.whole);
            st.row.resize(static_cast<size_t>(w) * 4);
            st.img = {tb.out_w, tb.out_h, std::vector<uint8_t>(static_cast<size_t>(tb.out_w) * tb.out_h * 4)};

            if (passes > 1) {
                // Adam7 partitions every 8x8 block into 7 disjoint pixel sets; accumulate each pass's own pixels directly
                // into the target-sized output without ever allocating a full w*h canvas.
                static constexpr std::array<uint32_t, 7> px0{0, 4, 0, 2, 0, 1, 0}, pdx{8, 8, 4, 4, 2, 2, 1};
                static constexpr std::array<uint32_t, 7> py0{0, 0, 4, 0, 2, 0, 1}, pdy{8, 8, 8, 4, 4, 2, 2};
                const bool direct = tb.out_w == tb.cw && tb.out_h == tb.ch;
                if (!direct) {
                    st.xspans = build_box_spans(tb.cw, tb.out_w);
                    st.yspans = build_box_spans(tb.ch, tb.out_h);
                    st.acc.assign(static_cast<size_t>(tb.out_w) * tb.out_h * 4, 0.f);
                }
                for (int pass = 0; pass < passes; ++pass) {
                    const uint32_t x_init = px0[static_cast<size_t>(pass)], dx = pdx[static_cast<size_t>(pass)];
                    const uint32_t y_init = py0[static_cast<size_t>(pass)], dy = pdy[static_cast<size_t>(pass)];
                    for (uint32_t y = 0; y < h; ++y) {
                        png_read_row(png, st.row.data(), nullptr);
                        if (w <= x_init || y < y_init || (y - y_init) % dy != 0 || y < tb.y0 || y >= tb.y0 + tb.ch) {
                            continue;
                        }
                        const uint32_t cy = y - tb.y0;
                        uint32_t x = x_init;
                        if (x < tb.x0) {
                            x += ((tb.x0 - x + dx - 1) / dx) * dx;
                        }
                        if (direct) {
                            uint8_t *dst_row = st.img.px.data() + static_cast<size_t>(cy) * tb.out_w * 4;
                            for (; x < tb.x0 + tb.cw; x += dx) {
                                uint8_t *p = st.row.data() + static_cast<size_t>(x) * 4;
                                if (has_alpha) {
                                    premultiply_rgba(p, 4);
                                }
                                std::copy_n(p, 4, dst_row + static_cast<size_t>(x - tb.x0) * 4);
                            }
                        } else {
                            const auto &ys = st.yspans[cy];
                            float *r0 = st.acc.data() + static_cast<size_t>(ys.i0) * tb.out_w * 4;
                            float *r1 = st.acc.data() + static_cast<size_t>(ys.i1) * tb.out_w * 4;
                            for (; x < tb.x0 + tb.cw; x += dx) {
                                uint8_t *p = st.row.data() + static_cast<size_t>(x) * 4;
                                if (has_alpha) {
                                    premultiply_rgba(p, 4);
                                }
                                add_weighted_pixel(r0, r1, st.xspans[x - tb.x0], ys.w0, ys.w1, p);
                            }
                        }
                    }
                }
                if (!direct) {
                    const float inv_area = static_cast<float>(static_cast<double>(tb.out_w) * tb.out_h / (static_cast<double>(tb.cw) * tb.ch));
                    for (size_t i = 0; i < st.acc.size(); ++i) {
                        st.img.px[i] = static_cast<uint8_t>(std::clamp(st.acc[i] * inv_area, 0.f, 255.f) + 0.5f);
                    }
                }
                return;
            }

            // Stream non-interlaced PNGs one scanline at a time directly into the cropped & 2-row rolling box-downsampled target.
            if (tb.out_w == tb.cw && tb.out_h == tb.ch) {
                for (uint32_t y = 0; y < tb.y0 + tb.ch; ++y) {
                    png_read_row(png, st.row.data(), nullptr);
                    if (y < tb.y0) {
                        continue;
                    }
                    uint8_t *src = st.row.data() + static_cast<size_t>(tb.x0) * 4;
                    if (has_alpha) {
                        premultiply_rgba(src, static_cast<size_t>(tb.cw) * 4);
                    }
                    std::copy_n(src, static_cast<size_t>(tb.cw) * 4, st.img.px.data() + static_cast<size_t>(y - tb.y0) * tb.out_w * 4);
                }
                return;
            }

            st.scaler.reset(tb.cw, tb.ch, tb.out_w, tb.out_h);
            auto rows = image_rows(st.img);
            for (uint32_t y = 0; y < tb.y0 + tb.ch; ++y) {
                png_read_row(png, st.row.data(), nullptr);
                if (y < tb.y0) {
                    continue;
                }
                uint8_t *src = st.row.data() + static_cast<size_t>(tb.x0) * 4;
                if (has_alpha) {
                    premultiply_rgba(src, static_cast<size_t>(tb.cw) * 4);
                }
                st.scaler.add_row(rows, y - tb.y0, src);
            }
            st.scaler.finish(rows);
        }

        bool run_png(png_structp png, png_infop info, PngState *st) {
            if (setjmp(png_jmpbuf(png))) {
                return false;
            }
            read_png_stream(png, info, *st);
            return true;
        }
    } // namespace

    static Image decode_png(std::span<const uint8_t> data, uint32_t size, bool whole, std::string &error) {
        PngState st{.data = data, .target = std::max(size, 1u), .whole = whole};
        png_structp png = png_create_read_struct(
            PNG_LIBPNG_VER_STRING, &st,
            [](png_structp p, png_const_charp msg) {
                auto *s = static_cast<PngState *>(png_get_error_ptr(p));
                if (s && s->error.empty() && msg) {
                    s->error = msg;
                }
                longjmp(png_jmpbuf(p), 1);
            },
            [](png_structp, png_const_charp) {});
        if (!png) {
            error = "Out of memory";
            return {};
        }
        png_infop info = png_create_info_struct(png);
        if (!info) {
            png_destroy_read_struct(&png, nullptr, nullptr);
            error = "Out of memory";
            return {};
        }
        const bool ok = run_png(png, info, &st);
        png_destroy_read_struct(&png, &info, nullptr);
        if (!ok) {
            error = st.error.empty() ? "Invalid PNG image" : std::move(st.error);
            return {};
        }
        return std::move(st.img);
    }

    static Image decode_webp_frame(std::span<const uint8_t> data, int src_w, int src_h, uint32_t size, bool whole, std::string &error) {
        WebPDecoderConfig config;
        if (!WebPInitDecoderConfig(&config)) {
            error = "Invalid WebP image";
            return {};
        }
        int out_w = src_w, out_h = src_h;
        const int side = whole ? std::max(out_w, out_h) : std::min(out_w, out_h);
        const int target = static_cast<int>(std::max(size, 1u));
        if (side > std::max(target, 256)) {
            if (!whole && out_w != out_h) {
                const int s = std::min(out_w, out_h);
                config.options.use_cropping = 1;
                config.options.crop_left = (out_w - s) / 2;
                config.options.crop_top = (out_h - s) / 2;
                config.options.crop_width = s;
                config.options.crop_height = s;
                out_w = out_h = target;
            } else {
                const double k = static_cast<double>(target) / side;
                out_w = std::max(1, static_cast<int>(std::lround(out_w * k)));
                out_h = std::max(1, static_cast<int>(std::lround(out_h * k)));
            }
            config.options.use_scaling = 1;
            config.options.scaled_width = out_w;
            config.options.scaled_height = out_h;
        }
        Image img{static_cast<uint32_t>(out_w), static_cast<uint32_t>(out_h), std::vector<uint8_t>(static_cast<size_t>(out_w) * out_h * 4)};
        config.output.colorspace = MODE_rgbA;
        config.output.u.RGBA.rgba = img.px.data();
        config.output.u.RGBA.stride = out_w * 4;
        config.output.u.RGBA.size = img.px.size();
        config.output.is_external_memory = 1;
        const VP8StatusCode status = WebPDecode(data.data(), data.size(), &config);
        WebPFreeDecBuffer(&config.output);
        if (status != VP8_STATUS_OK) {
            error = "Failed to decode WebP image";
            return {};
        }
        return img;
    }

    static Image decode_webp(std::span<const uint8_t> data, uint32_t size, bool whole, std::string &error) {
        WebPBitstreamFeatures features{};
        if (WebPGetFeatures(data.data(), data.size(), &features) != VP8_STATUS_OK) {
            error = "Invalid WebP image";
            return {};
        }
        if (!valid_dimensions(features.width, features.height)) {
            error = "Image dimensions are too large";
            return {};
        }
        if (!features.has_animation) {
            return decode_webp_frame(data, features.width, features.height, size, whole, error);
        }

        // Extract only the first frame via WebPDemux so large animated WebP covers can prescale directly instead of
        // allocating full-resolution animation canvases.
        const WebPData source{data.data(), data.size()};
        WebPDemuxer *demux = WebPDemux(&source);
        if (!demux) {
            error = "Invalid WebP image";
            return {};
        }
        const int cw = static_cast<int>(WebPDemuxGetI(demux, WEBP_FF_CANVAS_WIDTH));
        const int ch = static_cast<int>(WebPDemuxGetI(demux, WEBP_FF_CANVAS_HEIGHT));
        Image img;
        if (!valid_dimensions(cw, ch)) {
            error = "Image dimensions are too large";
            WebPDemuxDelete(demux);
            return img;
        }
        WebPIterator iter{};
        if (WebPDemuxGetFrame(demux, 1, &iter)) {
            const std::span<const uint8_t> frag{iter.fragment.bytes, iter.fragment.size};
            if (iter.x_offset == 0 && iter.y_offset == 0 && iter.width == cw && iter.height == ch) {
                img = decode_webp_frame(frag, cw, ch, size, whole, error);
            } else if (iter.width > 0 && iter.height > 0 && iter.x_offset >= 0 && iter.y_offset >= 0 && iter.x_offset + iter.width <= cw && iter.y_offset + iter.height <= ch) {
                const int side = whole ? std::max(cw, ch) : std::min(cw, ch);
                const int target = static_cast<int>(std::max(size, 1u)) * 2;
                const double k = side > std::max(target, 256) ? static_cast<double>(target) / side : 1.0;
                const int out_cw = std::max(1, static_cast<int>(std::lround(cw * k)));
                const int out_ch = std::max(1, static_cast<int>(std::lround(ch * k)));
                const int fw = std::max(1, static_cast<int>(std::lround(iter.width * k)));
                const int fh = std::max(1, static_cast<int>(std::lround(iter.height * k)));
                const int fx = std::clamp(static_cast<int>(std::lround(iter.x_offset * k)), 0, out_cw - 1);
                const int fy = std::clamp(static_cast<int>(std::lround(iter.y_offset * k)), 0, out_ch - 1);
                WebPDecoderConfig config;
                if (WebPInitDecoderConfig(&config)) {
                    if (fw != iter.width || fh != iter.height) {
                        config.options.use_scaling = 1;
                        config.options.scaled_width = fw;
                        config.options.scaled_height = fh;
                    }
                    std::vector<uint8_t> sub(static_cast<size_t>(fw) * fh * 4);
                    config.output.colorspace = MODE_rgbA;
                    config.output.u.RGBA.rgba = sub.data();
                    config.output.u.RGBA.stride = fw * 4;
                    config.output.u.RGBA.size = sub.size();
                    config.output.is_external_memory = 1;
                    const VP8StatusCode st = WebPDecode(frag.data(), frag.size(), &config);
                    WebPFreeDecBuffer(&config.output);
                    if (st == VP8_STATUS_OK) {
                        img = {static_cast<uint32_t>(out_cw), static_cast<uint32_t>(out_ch), std::vector<uint8_t>(static_cast<size_t>(out_cw) * out_ch * 4, 0)};
                        const int copy_w = std::min(fw, out_cw - fx), copy_h = std::min(fh, out_ch - fy);
                        for (int r = 0; r < copy_h; ++r) {
                            std::copy_n(sub.data() + static_cast<size_t>(r) * fw * 4, static_cast<size_t>(copy_w) * 4,
                                        img.px.data() + (static_cast<size_t>(fy + r) * out_cw + fx) * 4);
                        }
                    } else {
                        error = "Failed to decode WebP image";
                    }
                }
            } else {
                error = "Invalid WebP frame bounds";
            }
            WebPDemuxReleaseIterator(&iter);
        } else {
            error = "Failed to decode WebP image";
        }
        WebPDemuxDelete(demux);
        return img;
    }

    // The first frame on the logical screen, streamed directly into the cropped & box-downsampled target.
    static Image decode_gif(std::span<const uint8_t> data, uint32_t size, bool whole, std::string &error) {
        struct Reader {
            std::span<const uint8_t> data;
            size_t at = 0;
        } reader{data};
        int code = 0;
        GifFileType *gif = DGifOpen(
            &reader,
            [](GifFileType *g, GifByteType *out, int n) {
                auto &r = *static_cast<Reader *>(g->UserData);
                size_t take = std::min(static_cast<size_t>(n), r.data.size() - r.at);
                std::copy_n(r.data.data() + r.at, take, out);
                r.at += take;
                return static_cast<int>(take);
            },
            &code);
        Image img;
        if (!gif) {
            error = GifErrorString(code);
            return img;
        }
        if (!valid_dimensions(gif->SWidth, gif->SHeight)) {
            error = "Image dimensions are too large";
            DGifCloseFile(gif, &code);
            return img;
        }
        const TargetBox tb = compute_target_box(static_cast<uint32_t>(gif->SWidth), static_cast<uint32_t>(gif->SHeight), std::max(size, 1u), whole);
        GraphicsControlBlock gcb{.TransparentColor = NO_TRANSPARENT_COLOR};
        bool got_frame = false;
        GifRecordType rec = TERMINATE_RECORD_TYPE;
        while (DGifGetRecordType(gif, &rec) != GIF_ERROR && rec != TERMINATE_RECORD_TYPE) {
            if (rec == EXTENSION_RECORD_TYPE) {
                int ext_code = 0;
                GifByteType *ext = nullptr;
                if (DGifGetExtension(gif, &ext_code, &ext) == GIF_ERROR) {
                    break;
                }
                while (ext) {
                    if (ext_code == GRAPHICS_EXT_FUNC_CODE) {
                        DGifExtensionToGCB(ext[0], ext + 1, &gcb);
                    }
                    if (DGifGetExtensionNext(gif, &ext) == GIF_ERROR) {
                        break;
                    }
                }
            } else if (rec == IMAGE_DESC_RECORD_TYPE) {
                if (DGifGetImageDesc(gif) == GIF_ERROR) {
                    break;
                }
                const GifImageDesc &d = gif->Image;
                if (d.Width <= 0 || d.Height <= 0 || static_cast<uint32_t>(d.Width) > max_image_dim || static_cast<uint32_t>(d.Height) > max_image_dim) {
                    error = "Invalid GIF frame";
                    break;
                }
                const ColorMapObject *map = d.ColorMap ? d.ColorMap : gif->SColorMap;
                const bool direct = tb.out_w == tb.cw && tb.out_h == tb.ch;
                img = {tb.out_w, tb.out_h, std::vector<uint8_t>(static_cast<size_t>(tb.out_w) * tb.out_h * 4, 0)};
                std::vector<GifPixelType> line(static_cast<size_t>(d.Width));
                std::vector<uint8_t> rgba_row(direct ? 0 : static_cast<size_t>(tb.cw) * 4);
                auto expand_crop_row = [&](uint8_t *dst) {
                    std::fill_n(dst, static_cast<size_t>(tb.cw) * 4, uint8_t{0});
                    if (!map) {
                        return;
                    }
                    const int x_begin = std::max(0, static_cast<int>(tb.x0) - d.Left);
                    const int x_end = std::min(d.Width, static_cast<int>(tb.x0 + tb.cw) - d.Left);
                    for (int x = x_begin; x < x_end; ++x) {
                        const int index = line[static_cast<size_t>(x)];
                        if (index == gcb.TransparentColor || index >= map->ColorCount) {
                            continue;
                        }
                        const auto cx = static_cast<size_t>(d.Left + x - static_cast<int>(tb.x0));
                        uint8_t *o = dst + cx * 4;
                        const GifColorType &c = map->Colors[index];
                        o[0] = c.Red, o[1] = c.Green, o[2] = c.Blue, o[3] = 255;
                    }
                };
                bool line_ok = false;
                if (d.Interlace) {
                    std::vector<BoxSpan> xspans, yspans;
                    std::vector<float> acc;
                    if (!direct) {
                        xspans = build_box_spans(tb.cw, tb.out_w);
                        yspans = build_box_spans(tb.ch, tb.out_h);
                        acc.assign(static_cast<size_t>(tb.out_w) * tb.out_h * 4, 0.f);
                    }
                    constexpr std::array<int, 4> starts{0, 4, 2, 1}, steps{8, 8, 4, 2};
                    for (int pass = 0; pass < 4; ++pass) {
                        for (int y = starts[pass]; y < d.Height; y += steps[pass]) {
                            if (DGifGetLine(gif, line.data(), d.Width) == GIF_ERROR) {
                                pass = 4;
                                break;
                            }
                            line_ok = true;
                            const int sy = d.Top + y;
                            if (sy < static_cast<int>(tb.y0) || sy >= static_cast<int>(tb.y0 + tb.ch)) {
                                continue;
                            }
                            const uint32_t cy = static_cast<uint32_t>(sy) - tb.y0;
                            if (direct) {
                                expand_crop_row(img.px.data() + static_cast<size_t>(cy) * tb.out_w * 4);
                            } else {
                                expand_crop_row(rgba_row.data());
                                const auto &ys = yspans[cy];
                                float *r0 = acc.data() + static_cast<size_t>(ys.i0) * tb.out_w * 4;
                                float *r1 = acc.data() + static_cast<size_t>(ys.i1) * tb.out_w * 4;
                                for (uint32_t cx = 0; cx < tb.cw; ++cx) {
                                    const uint8_t *p = rgba_row.data() + static_cast<size_t>(cx) * 4;
                                    if (!p[3]) {
                                        continue;
                                    }
                                    add_weighted_pixel(r0, r1, xspans[cx], ys.w0, ys.w1, p);
                                }
                            }
                        }
                    }
                    if (line_ok && !direct) {
                        const float inv_area = static_cast<float>(static_cast<double>(tb.out_w) * tb.out_h / (static_cast<double>(tb.cw) * tb.ch));
                        for (size_t i = 0; i < acc.size(); ++i) {
                            img.px[i] = static_cast<uint8_t>(std::clamp(std::lround(acc[i] * inv_area), 0l, 255l));
                        }
                    }
                } else {
                    RollingBoxScaler scaler;
                    if (!direct) {
                        scaler = RollingBoxScaler(tb.cw, tb.ch, tb.out_w, tb.out_h);
                    }
                    for (int y = 0; y < d.Height; ++y) {
                        if (DGifGetLine(gif, line.data(), d.Width) == GIF_ERROR) {
                            break;
                        }
                        line_ok = true;
                        const int sy = d.Top + y;
                        if (sy < static_cast<int>(tb.y0) || sy >= static_cast<int>(tb.y0 + tb.ch)) {
                            continue;
                        }
                        const uint32_t cy = static_cast<uint32_t>(sy) - tb.y0;
                        if (direct) {
                            expand_crop_row(img.px.data() + static_cast<size_t>(cy) * tb.out_w * 4);
                        } else {
                            expand_crop_row(rgba_row.data());
                            scaler.add_row(image_rows(img), cy, rgba_row.data());
                        }
                    }
                    if (line_ok && !direct) {
                        scaler.finish(image_rows(img));
                    }
                }
                if (line_ok) {
                    got_frame = true;
                } else {
                    img = {};
                }
                break;
            }
        }
        if (!got_frame && error.empty()) {
            error = gif->Error ? GifErrorString(gif->Error) : "Empty GIF image";
        }
        DGifCloseFile(gif, &code);
        return img;
    }

    static Image decode(std::span<const uint8_t> data, uint32_t size, bool whole, std::string &error) {
        bool png = data.size() > 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G';
        bool webp = data.size() >= 12 && std::equal(data.begin(), data.begin() + 4, "RIFF") && std::equal(data.begin() + 8, data.begin() + 12, "WEBP");
        bool gif = data.size() >= 6 && std::equal(data.begin(), data.begin() + 3, "GIF");
        return png    ? decode_png(data, size, whole, error)
               : webp ? decode_webp(data, size, whole, error)
               : gif  ? decode_gif(data, size, whole, error)
                      : decode_jpeg(data, size, whole, error);
    }

    Image decode_square(std::span<const uint8_t> data, uint32_t size, std::string &error) {
        size = std::max(1u, size);
        Image img = decode(data, size, false, error);
        if (!img.w) {
            return img;
        }
        img = crop_square(std::move(img));
        if (img.w > size) {
            img = downscale(img, size, size);
        }
        return img;
    }

    Image decode_fit(std::span<const uint8_t> data, uint32_t size, std::string &error) {
        Image img = decode(data, size, true, error);
        if (img.w > size || img.h > size) {
            float k = static_cast<float>(size) / static_cast<float>(std::max(img.w, img.h));
            img = downscale(img, std::max(1u, static_cast<uint32_t>(std::lround(img.w * k))), std::max(1u, static_cast<uint32_t>(std::lround(img.h * k))));
        }
        return img;
    }

    Image downscale(const Image &src, uint32_t w, uint32_t h) {
        if (w == src.w && h == src.h) {
            return src;
        }
        Image out{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4)};
        if (w <= src.w && h <= src.h) {
            RollingBoxScaler scaler(src.w, src.h, w, h);
            auto rows = image_rows(out);
            for (uint32_t y = 0; y < src.h; ++y) {
                scaler.add_row(rows, y, src.px.data() + static_cast<size_t>(y) * src.w * 4);
            }
            scaler.finish(rows);
            return out;
        }
        const double sx = static_cast<double>(src.w) / w, sy = static_cast<double>(src.h) / h;
        for (uint32_t y = 0; y < h; ++y) {
            const double y0 = y * sy, y1 = y0 + sy;
            for (uint32_t x = 0; x < w; ++x) {
                const double x0 = x * sx, x1 = x0 + sx;
                std::array<double, 4> acc{};
                double area = 0;
                for (uint32_t yy = static_cast<uint32_t>(y0); yy < std::min<uint32_t>(src.h, static_cast<uint32_t>(std::ceil(y1))); ++yy) {
                    const double wy = std::min(y1, yy + 1.0) - std::max(y0, static_cast<double>(yy));
                    for (uint32_t xx = static_cast<uint32_t>(x0); xx < std::min<uint32_t>(src.w, static_cast<uint32_t>(std::ceil(x1))); ++xx) {
                        const double wgt = wy * (std::min(x1, xx + 1.0) - std::max(x0, static_cast<double>(xx)));
                        const uint8_t *p = &src.px[(static_cast<size_t>(yy) * src.w + xx) * 4];
                        for (size_t c = 0; c < 4; ++c) {
                            acc[c] += p[c] * wgt;
                        }
                        area += wgt;
                    }
                }
                uint8_t *o = &out.px[(static_cast<size_t>(y) * w + x) * 4];
                for (size_t c = 0; c < 4; ++c) {
                    o[c] = static_cast<uint8_t>(std::lround(acc[c] / area));
                }
            }
        }
        return out;
    }

    namespace {
        // Horizontal sliding box pass reading src and writing dst with zero per-row copy.
#if defined(__x86_64__) && !defined(__AVX2__) && !defined(__SANITIZE_THREAD__)
        [[gnu::target_clones("default", "arch=x86-64-v3")]]
#endif
        void blur_horizontal(const float *__restrict src, float *__restrict dst, int w, int h, int radius, float inv) {
            const size_t row_floats = static_cast<size_t>(w) * 4;
            for (int y = 0; y < h; ++y) {
                const float *__restrict s = src + static_cast<size_t>(y) * row_floats;
                float *__restrict d = dst + static_cast<size_t>(y) * row_floats;
                float a0 = 0.f, a1 = 0.f, a2 = 0.f, a3 = 0.f;
                for (int k = -radius; k <= radius; ++k) {
                    const size_t idx = static_cast<size_t>(std::clamp(k, 0, w - 1)) * 4;
                    a0 += s[idx + 0];
                    a1 += s[idx + 1];
                    a2 += s[idx + 2];
                    a3 += s[idx + 3];
                }
                for (int x = 0; x < w; ++x) {
                    const size_t o = static_cast<size_t>(x) * 4;
                    const size_t lv = static_cast<size_t>(std::max(0, x - radius)) * 4;
                    const size_t en = static_cast<size_t>(std::min(w - 1, x + radius + 1)) * 4;
                    d[o + 0] = a0 * inv;
                    d[o + 1] = a1 * inv;
                    d[o + 2] = a2 * inv;
                    d[o + 3] = a3 * inv;
                    a0 += s[en + 0] - s[lv + 0];
                    a1 += s[en + 1] - s[lv + 1];
                    a2 += s[en + 2] - s[lv + 2];
                    a3 += s[en + 3] - s[lv + 3];
                }
            }
        }

        // Row-major vertical sliding box pass: 100% unit-stride sequential reads/writes with zero power-of-2 cache conflicts.
#if defined(__x86_64__) && !defined(__AVX2__) && !defined(__SANITIZE_THREAD__)
        [[gnu::target_clones("default", "arch=x86-64-v3")]]
#endif
        void blur_vertical(const float *__restrict src, float *__restrict dst, float *__restrict acc, int w, int h, int radius, float inv) {
            const size_t row_floats = static_cast<size_t>(w) * 4;
            std::fill_n(acc, row_floats, 0.f);
            for (int k = -radius; k <= radius; ++k) {
                const float *__restrict row = src + static_cast<size_t>(std::clamp(k, 0, h - 1)) * row_floats;
                for (size_t x = 0; x < row_floats; ++x) {
                    acc[x] += row[x];
                }
            }
            for (int y = 0; y < h; ++y) {
                float *__restrict out = dst + static_cast<size_t>(y) * row_floats;
                const float *__restrict lv = src + static_cast<size_t>(std::clamp(y - radius, 0, h - 1)) * row_floats;
                const float *__restrict en = src + static_cast<size_t>(std::clamp(y + radius + 1, 0, h - 1)) * row_floats;
                for (size_t x = 0; x < row_floats; ++x) {
                    out[x] = acc[x] * inv;
                    acc[x] += en[x] - lv[x];
                }
            }
        }
    } // namespace

    void blur(Image &img, int radius) {
        if (!img.w || !img.h || radius <= 0 || img.px.size() < static_cast<size_t>(img.w) * img.h * 4) {
            return;
        }
        const int w = static_cast<int>(img.w), h = static_cast<int>(img.h);
        const size_t n = static_cast<size_t>(w) * h * 4;
        std::vector<float> a(n), b(n), row_acc(static_cast<size_t>(w) * 4);
        const uint8_t *__restrict px = img.px.data();
        float *__restrict ap = a.data();
        for (size_t i = 0; i < n; ++i) {
            ap[i] = static_cast<float>(px[i]);
        }
        const float inv = 1.f / static_cast<float>(2 * radius + 1);
        for (int k = 0; k < 3; ++k) {
            blur_horizontal(a.data(), b.data(), w, h, radius, inv);
            blur_vertical(b.data(), a.data(), row_acc.data(), w, h, radius, inv);
        }
        uint8_t *__restrict dst = img.px.data();
        for (size_t i = 0; i < n; ++i) {
            dst[i] = static_cast<uint8_t>(ap[i] + 0.5f);
        }
    }

    float dominant_hue(const Image &img) {
        if (!img.w || !img.h || img.px.size() < static_cast<size_t>(img.w) * img.h * 4) {
            return -1;
        }
        // Hue histogram weighted by saturation and brightness, so grey and dark areas count little.
        // Strided sampling directly over img avoids allocating a temporary downscaled buffer.
        constexpr int bins = 36;
        std::array<double, bins> weight{}, wh{};
        double total = 0;
        const uint32_t sx = std::max(1u, img.w / 48u), sy = std::max(1u, img.h / 48u);
        size_t sampled = 0;
        for (uint32_t y = 0; y < img.h; y += sy) {
            const uint8_t *row = img.px.data() + static_cast<size_t>(y) * img.w * 4;
            for (uint32_t x = 0; x < img.w; x += sx) {
                ++sampled;
                const uint8_t *p = row + static_cast<size_t>(x) * 4;
                const float r = p[0] * (1.f / 255.f), g = p[1] * (1.f / 255.f), b = p[2] * (1.f / 255.f);
                const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
                if (d < 1e-3f) {
                    continue;
                }
                float h = mx == r ? (g - b) / d : mx == g ? (b - r) / d + 2.f : (r - g) / d + 4.f;
                if (h < 0.f) {
                    h += 6.f;
                }
                h *= (1.f / 6.f);
                const double wgt = static_cast<double>(d) * mx;
                const int bin = std::min(bins - 1, static_cast<int>(h * bins));
                weight[bin] += wgt;
                wh[bin] += wgt * h;
                total += wgt;
            }
        }
        if (total < 0.04 * static_cast<double>(sampled)) {
            return -1;
        }
        // The heaviest bin with its neighbours.
        const int best = static_cast<int>(std::ranges::max_element(weight) - weight.begin());
        double x = 0, y = 0;
        for (int k = -1; k <= 1; ++k) {
            const int b = (best + k + bins) % bins;
            if (weight[b] > 0) {
                const double angle = (wh[b] / weight[b]) * (2 * std::numbers::pi);
                x += weight[b] * std::cos(angle);
                y += weight[b] * std::sin(angle);
            }
        }
        const double h = std::atan2(y, x) / (2 * std::numbers::pi);
        return static_cast<float>(h < 0 ? h + 1 : h);
    }

    Palette extract_palette(const Image &img) {
        Palette out;
        if (!img.w || !img.h || img.px.size() < static_cast<size_t>(img.w) * img.h * 4) {
            return out;
        }
        constexpr int hue_bins = 12;
        struct Bucket {
            double w = 0, r = 0, g = 0, b = 0, chroma_w = 0;
        };
        std::array<Bucket, hue_bins> buckets{};
        Bucket neutral{};
        double all_r = 0, all_g = 0, all_b = 0, all_luma = 0;
        size_t count = 0;
        const uint32_t sx = std::max(1u, img.w / 24u), sy = std::max(1u, img.h / 24u);
        for (uint32_t y = 0; y < img.h; y += sy) {
            const uint8_t *row = img.px.data() + static_cast<size_t>(y) * img.w * 4;
            for (uint32_t x = 0; x < img.w; x += sx) {
                const uint8_t *p = row + static_cast<size_t>(x) * 4;
                if (p[3] < 16) {
                    continue;
                }
                const float inv_a = p[3] < 255 ? 1.f / static_cast<float>(p[3]) : (1.f / 255.f);
                const float r = std::clamp(p[0] * inv_a, 0.f, 1.f);
                const float g = std::clamp(p[1] * inv_a, 0.f, 1.f);
                const float b = std::clamp(p[2] * inv_a, 0.f, 1.f);
                all_r += r;
                all_g += g;
                all_b += b;
                all_luma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                ++count;
                const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
                if (d < 0.06f) {
                    neutral.w += 1.0;
                    neutral.r += r;
                    neutral.g += g;
                    neutral.b += b;
                    continue;
                }
                float h = mx == r ? (g - b) / d : mx == g ? (b - r) / d + 2.f : (r - g) / d + 4.f;
                if (h < 0.f) {
                    h += 6.f;
                }
                const int bin = std::min(hue_bins - 1, static_cast<int>(h * (hue_bins / 6.f)));
                // Combine area presence with chroma so large pastel backgrounds win the base while vivid accents shine.
                const double w = 0.35 + 1.65 * static_cast<double>(d) * (0.35 + 0.65 * mx);
                auto &bk = buckets[static_cast<size_t>(bin)];
                bk.w += w;
                bk.r += w * r;
                bk.g += w * g;
                bk.b += w * b;
                bk.chroma_w += w * d;
            }
        }
        if (count == 0) {
            return out;
        }
        const Rgb mean{static_cast<float>(all_r / count), static_cast<float>(all_g / count), static_cast<float>(all_b / count)};
        out.luma = static_cast<float>(all_luma / count);
        out.valid = true;

        auto cluster_rgb = [&](int center) -> Rgb {
            double w = 0, r = 0, g = 0, b = 0;
            for (int k = -1; k <= 1; ++k) {
                const auto &bk = buckets[static_cast<size_t>((center + k + hue_bins) % hue_bins)];
                w += bk.w;
                r += bk.r;
                g += bk.g;
                b += bk.b;
            }
            return w > 1e-6 ? Rgb{static_cast<float>(r / w), static_cast<float>(g / w), static_cast<float>(b / w)} : mean;
        };
        auto bin_dist = [](int a, int b) {
            const int d = std::abs(a - b);
            return std::min(d, hue_bins - d);
        };

        double hue_total = 0, chroma_total = 0;
        int best0 = -1;
        double best0_score = 0;
        for (int i = 0; i < hue_bins; ++i) {
            hue_total += buckets[static_cast<size_t>(i)].w;
            chroma_total += buckets[static_cast<size_t>(i)].chroma_w;
            const double score =
                buckets[static_cast<size_t>((i + hue_bins - 1) % hue_bins)].w * 0.5 + buckets[static_cast<size_t>(i)].w + buckets[static_cast<size_t>((i + 1) % hue_bins)].w * 0.5;
            if (score > best0_score) {
                best0_score = score;
                best0 = i;
            }
        }
        const double total_w = hue_total + neutral.w;
        out.colourful = static_cast<float>(hue_total / total_w);
        // Only a cover with next to no colour stays neutral. A small vivid element on a large white or grey field still
        // gives the backdrop its hue instead of letting the field's average wash it into grey.
        const bool colourless = best0 < 0 || chroma_total < 0.012 * static_cast<double>(count);
        out.colors[0] = colourless ? mean : cluster_rgb(best0);

        auto pick_accent = [&](int avoid_a, int avoid_b) -> int {
            int best = -1;
            double best_s = 0;
            for (int i = 0; i < hue_bins; ++i) {
                if ((avoid_a >= 0 && bin_dist(i, avoid_a) <= 1) || (avoid_b >= 0 && bin_dist(i, avoid_b) <= 1)) {
                    continue;
                }
                const double s = buckets[static_cast<size_t>(i)].chroma_w;
                if (s > best_s) {
                    best_s = s;
                    best = i;
                }
            }
            return best_s > 0.008 * total_w ? best : -1;
        };
        const int best1 = colourless ? -1 : pick_accent(best0, -1);
        const int best2 = colourless ? -1 : pick_accent(best0, best1);
        out.colors[1] = best1 >= 0 ? cluster_rgb(best1) : out.colors[0];
        out.colors[2] = best2 >= 0 ? cluster_rgb(best2)
                                   : Rgb{(out.colors[0].r + out.colors[1].r) * 0.5f, (out.colors[0].g + out.colors[1].g) * 0.5f, (out.colors[0].b + out.colors[1].b) * 0.5f};
        return out;
    }

    namespace {
        void unpremultiply_rgba(std::span<uint8_t> rgba) {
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

        bool write_png_rows(png_structp png, png_infop info, uint32_t w, uint32_t h, std::function_ref<std::span<uint8_t>(uint32_t)> next) {
            if (setjmp(png_jmpbuf(png))) {
                return false;
            }
            png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
            png_write_info(png, info);
            for (uint32_t y = 0; y < h; ++y) {
                auto row = next(y);
                if (row.size() != static_cast<size_t>(w) * 4) {
                    return false;
                }
                unpremultiply_rgba(row);
                png_write_row(png, row.data());
            }
            png_write_end(png, info);
            return true;
        }
    } // namespace

    std::string encode_png(uint32_t w, uint32_t h, std::function_ref<std::span<uint8_t>(uint32_t)> next) {
        if (!w || !h) {
            return {};
        }
        png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        if (!png) {
            return {};
        }
        png_infop info = png_create_info_struct(png);
        std::experimental::scope_exit release([&] {
            png_destroy_write_struct(&png, &info);
        });
        if (!info) {
            return {};
        }
        std::string out;
        out.reserve(static_cast<size_t>(w) * h);
        png_set_write_fn(
            png, &out,
            [](png_structp p, png_bytep data, png_size_t len) {
                static_cast<std::string *>(png_get_io_ptr(p))->append(reinterpret_cast<const char *>(data), len);
            },
            nullptr);
        return write_png_rows(png, info, w, h, next) ? std::move(out) : std::string{};
    }

    std::string encode_png(uint32_t w, uint32_t h, std::span<uint8_t> pixels) {
        const size_t stride = static_cast<size_t>(w) * 4;
        if (!stride || h > pixels.size() / stride) {
            return {};
        }
        return encode_png(w, h, [&](uint32_t y) {
            return pixels.subspan(static_cast<size_t>(y) * stride, stride);
        });
    }

    std::string clipboard_png(std::string data, uint32_t size) {
        const std::span raw{reinterpret_cast<const uint8_t *>(data.data()), data.size()};
        const auto ext = image_extension(raw);
        if (ext == "png") {
            return data;
        }
        std::string error;
        if (ext == "jpg") {
            JpegRows rows;
            if (!rows.open(raw, size, true, error)) {
                return {};
            }
            std::vector<uint8_t> row(static_cast<size_t>(rows.box.out_w) * 4);
            auto png = encode_png(rows.box.out_w, rows.box.out_h, [&](uint32_t y) {
                return rows.read(y, row) ? std::span(row) : std::span<uint8_t>{};
            });
            return !png.empty() && rows.finish() ? std::move(png) : std::string{};
        }
        auto img = decode_fit(raw, size, error);
        std::string{}.swap(data);
        return encode_png(img.w, img.h, img.px);
    }

    std::string_view image_extension(std::span<const uint8_t> data) {
        if (data.size() >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
            return "png";
        }
        if (data.size() >= 12 && std::equal(data.begin(), data.begin() + 4, "RIFF") && std::equal(data.begin() + 8, data.begin() + 12, "WEBP")) {
            return "webp";
        }
        if (data.size() >= 6 && std::equal(data.begin(), data.begin() + 3, "GIF")) {
            return "gif";
        }
        return "jpg";
    }

} // namespace lyren::gfx
