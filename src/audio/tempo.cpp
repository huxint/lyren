#include "audio/tempo.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>

namespace lyren::audio {

    namespace {
        // 8-lane unrolled dot product allows auto-vectorization (SSE/AVX FMA) without -ffast-math.
        float dot_unit(const float *a, const float *b, size_t n) {
            std::array<float, 8> acc{};
            size_t i = 0;
            for (; i + 8 <= n; i += 8) {
                for (size_t u = 0; u < 8; ++u) {
                    acc[u] += a[i + u] * b[i + u];
                }
            }
            float sum = ((acc[0] + acc[1]) + (acc[2] + acc[3])) + ((acc[4] + acc[5]) + (acc[6] + acc[7]));
            for (; i < n; ++i) {
                sum += a[i] * b[i];
            }
            return sum;
        }

        float dot_stride2(const float *a, const float *b, size_t n) {
            std::array<float, 4> acc{};
            size_t i = 0;
            for (; i + 8 <= n; i += 8) {
                acc[0] += a[i] * b[i];
                acc[1] += a[i + 2] * b[i + 2];
                acc[2] += a[i + 4] * b[i + 4];
                acc[3] += a[i + 6] * b[i + 6];
            }
            float sum = (acc[0] + acc[1]) + (acc[2] + acc[3]);
            for (; i < n; i += 2) {
                sum += a[i] * b[i];
            }
            return sum;
        }
    } // namespace

    float clamp_speed(float speed) {
        return std::isfinite(speed) ? std::clamp(speed, min_speed, max_speed) : 1.f;
    }

    void Tempo::configure(uint32_t rate, uint32_t channels, float speed) {
        channels_ = channels;
        speed_ = clamp_speed(speed);
        if (bypass()) {
            release();
        } else {
            reset();
            // 40 ms Hann window, 50% overlap and a +/-10 ms correlation search.
            set_window(std::max<size_t>(128, static_cast<size_t>(rate) * 20 / 1000));
            search_ = std::max<size_t>(32, static_cast<size_t>(rate) * 10 / 1000);
        }
    }

    void Tempo::release() {
        reset();
        half_ = 0;
        search_ = 0;
        window_.clear();
        window_.shrink_to_fit();
        in_.shrink_to_fit();
        prev_tail_.clear();
        prev_tail_.shrink_to_fit();
        analysis_.clear();
        analysis_.shrink_to_fit();
        ref_dec_.clear();
        ref_dec_.shrink_to_fit();
        search_dec_.clear();
        search_dec_.shrink_to_fit();
        prefix_.clear();
        prefix_.shrink_to_fit();
        out_.shrink_to_fit();
    }

    void Tempo::set_window(size_t half) {
        half_ = half;
        if (window_.size() != 2 * half) {
            window_.resize(2 * half);
            for (size_t i = 0; i < window_.size(); ++i) {
                window_[i] = static_cast<float>(0.5 * (1.0 - std::cos(std::numbers::pi * i / half)));
            }
        }
        prev_tail_.resize(half * channels_);
    }

    void Tempo::reset() {
        in_.clear();
        in_head_ = 0;
        in_pos_ = 0.0;
        expected_out_ = 0.0;
        out_produced_ = 0;
        out_pulled_ = 0;
        has_prev_ = false;
        out_.clear();
        out_head_ = 0;
        boundaries_.clear();
    }

    void Tempo::push(const float *samples, size_t frames) {
        if (frames == 0 || channels_ == 0) {
            return;
        }
        if (bypass()) {
            out_.insert(out_.end(), samples, samples + frames * channels_);
            out_produced_ += frames;
            expected_out_ += static_cast<double>(frames);
            return;
        }
        in_.insert(in_.end(), samples, samples + frames * channels_);
        expected_out_ += static_cast<double>(frames) / static_cast<double>(speed_);
        process(false);
    }

    void Tempo::mark_boundary(uint64_t generation, float gain) {
        contract_assert(can_mark_boundary());
        const uint64_t target = bypass() ? out_produced_ : std::max<uint64_t>(out_pulled_, static_cast<uint64_t>(std::max<int64_t>(0, std::llround(expected_out_))));
        boundaries_.push_back({.out_frame = target, .generation = generation, .gain = gain});
    }

    std::optional<Tempo::Boundary> Tempo::pop_boundary() {
        if (!boundary_ready()) {
            return std::nullopt;
        }
        const Boundary b = boundaries_.front();
        boundaries_.erase(boundaries_.begin());
        return b;
    }

    size_t Tempo::find_best_offset(size_t center, size_t max_start) {
        const size_t lo = center > search_ ? center - search_ : 0;
        const size_t hi = std::min(max_start, center + search_);
        if (lo >= hi) {
            return std::min(center, max_start);
        }
        const size_t ch = channels_;
        const float *in_base = in_.data() + in_head_;
        // Fold the front channels once per hop. Opposite-phase stereo needs a single channel for correlation.
        const size_t search_len = half_ + hi - lo;
        analysis_.resize(half_ + search_len);
        auto ref = std::span(analysis_).first(half_);
        auto search = std::span(analysis_).subspan(half_);
        auto project = [ch](std::span<float> dst, const float *src, bool stereo) {
            for (size_t i = 0; i < dst.size(); ++i) {
                dst[i] = stereo ? src[i * ch] + src[i * ch + 1] : src[i * ch];
            }
        };
        bool stereo = ch >= 2;
        project(ref, prev_tail_.data(), stereo);
        if (stereo && std::ranges::all_of(ref, [](float v) {
                return v == 0.f;
            })) {
            stereo = false;
            project(ref, prev_tail_.data(), false);
        }
        project(search, in_base + lo * ch, stereo);

        // Scale coarse stride with sample rate so high-rate streams stay O(rate) (~240 coarse taps / hop).
        const size_t coarse = std::max<size_t>(4, half_ / 240);
        const size_t fine = std::max<size_t>(2, coarse / 2);

        // Decimate ref and search onto contiguous unit-stride buffers aligned with center so the coarse
        // sweep compiles to SIMD FMA dot products and O(1) prefix-sum energy lookups.
        const size_t clamped_center = std::clamp(center, lo, hi);
        const size_t phase = (clamped_center - lo) % coarse;
        const size_t coarse_lo = lo + phase;
        const size_t taps = (half_ + coarse - 1) / coarse;
        ref_dec_.resize(taps);
        double ref_energy = 0.0;
        for (size_t j = 0; j < taps; ++j) {
            const float v = ref[j * coarse];
            ref_dec_[j] = v;
            ref_energy += static_cast<double>(v) * v;
        }
        size_t best = clamped_center;
        if (ref_energy <= 1e-18) {
            return best;
        }
        const size_t steps = (hi - coarse_lo) / coarse + 1;
        const size_t dec_len = steps + taps - 1;
        search_dec_.resize(dec_len);
        prefix_.resize(dec_len + 1);
        prefix_[0] = 0.0;
        for (size_t j = 0; j < dec_len; ++j) {
            const float v = search[phase + j * coarse];
            search_dec_[j] = v;
            prefix_[j + 1] = prefix_[j] + static_cast<double>(v) * v;
        }
        const float *ref_d = ref_dec_.data();
        const float *search_d = search_dec_.data();
        double best_score = -1e30;
        for (size_t k = 0; k < steps; ++k) {
            const double power = prefix_[k + taps] - prefix_[k];
            if (power <= 1e-12) {
                continue;
            }
            const float *s_d = search_d + k;
            const float dot = dot_unit(ref_d, s_d, taps);
            const double score = (static_cast<double>(dot) * std::abs(static_cast<double>(dot))) / power;
            if (score > best_score) {
                best_score = score;
                best = coarse_lo + k * coarse;
            }
        }
        if (best_score <= -1e29) {
            return clamped_center;
        }

        // Prefix sum gives O(1) exact window energy for fine refinement around the coarse peak.
        const size_t fine_span = coarse - 1;
        const size_t fine_lo = best > lo + fine_span ? best - fine_span : lo;
        const size_t fine_hi = std::min(hi, best + fine_span);
        const size_t sub_begin = fine_lo - lo;
        const size_t sub_end = (fine_hi - lo) + half_;
        prefix_.resize(sub_end - sub_begin + 1);
        prefix_[0] = 0.0;
        for (size_t i = sub_begin; i < sub_end; ++i) {
            const double v = static_cast<double>(search[i]);
            prefix_[i - sub_begin + 1] = prefix_[i - sub_begin] + v * v;
        }
        auto fine_score = [&](size_t start) {
            const size_t off = start - fine_lo;
            const double power = prefix_[off + half_] - prefix_[off];
            if (power <= 1e-12) {
                return -1e30;
            }
            const float *samples = search.data() + (start - lo);
            float dot = 0.f;
            if (fine == 2) {
                dot = dot_stride2(ref.data(), samples, half_);
            } else {
                for (size_t i = 0; i < half_; i += fine) {
                    dot += ref[i] * samples[i];
                }
            }
            return (static_cast<double>(dot) * std::abs(static_cast<double>(dot))) / power;
        };
        const size_t coarse_best = best;
        best_score = fine_score(best);
        for (size_t pos = fine_lo; pos <= fine_hi; ++pos) {
            if (pos == coarse_best) {
                continue;
            }
            const double s = fine_score(pos);
            if (s > best_score) {
                best_score = s;
                best = pos;
            }
        }
        return best;
    }

    void Tempo::process(bool final) {
        const size_t ch = channels_;
        const size_t frames = (in_.size() - in_head_) / ch;
        const auto target = static_cast<uint64_t>(std::llround(expected_out_));
        if (final) {
            if (frames == 0) {
                return;
            }
            if (!has_prev_ && frames < window_.size()) {
                set_window(std::max<size_t>(1, frames / 4));
                search_ = std::min(search_, half_ / 2);
            }
            in_.resize(in_head_ + (frames + window_.size()) * ch, 0.f);
        }
        const float *in_base = in_.data() + in_head_;
        const double hop = static_cast<double>(half_) * speed_;
        if (!has_prev_) {
            if (!final && frames < window_.size()) {
                return;
            }
            // Emit the first half unwindowed to preserve the attack.
            out_.append_range(std::span(in_base, half_ * ch));
            std::copy_n(in_base + half_ * ch, half_ * ch, prev_tail_.data());
            out_produced_ += half_;
            in_pos_ = hop;
            has_prev_ = true;
        }

        for (;;) {
            const auto center = static_cast<size_t>(std::llround(in_pos_));
            if (final ? out_produced_ >= target : center + search_ + window_.size() > frames) {
                break;
            }
            const size_t max_start = final ? frames - 1 : frames - window_.size();
            const size_t best = find_best_offset(std::min(center, max_start), max_start);
            const float *grain = in_base + best * ch;
            const size_t base = out_.size();
            out_.resize(base + half_ * ch);
            float *dst = out_.data() + base;
            const float *prev = prev_tail_.data();
            const float *w_in_p = window_.data();
            const float *w_out_p = window_.data() + half_;
            if (ch == 2) {
                for (size_t i = 0; i < half_; ++i) {
                    const float w_out = w_out_p[i], w_in = w_in_p[i];
                    dst[i * 2] = prev[i * 2] * w_out + grain[i * 2] * w_in;
                    dst[i * 2 + 1] = prev[i * 2 + 1] * w_out + grain[i * 2 + 1] * w_in;
                }
            } else {
                for (size_t i = 0; i < half_; ++i) {
                    const float w_out = w_out_p[i], w_in = w_in_p[i];
                    for (size_t c = 0; c < ch; ++c) {
                        const size_t k = i * ch + c;
                        dst[k] = prev[k] * w_out + grain[k] * w_in;
                    }
                }
            }
            std::copy_n(grain + half_ * ch, half_ * ch, prev_tail_.data());
            out_produced_ += half_;
            in_pos_ += hop;
        }
        if (final) {
            out_.resize(out_.size() - (out_produced_ - target) * ch);
            out_produced_ = target;
            in_.clear();
            in_head_ = 0;
        } else if (in_pos_ > search_ + window_.size()) {
            const size_t drop = static_cast<size_t>(in_pos_) - search_;
            in_head_ += drop * ch;
            in_pos_ -= static_cast<double>(drop);
            if (in_head_ == in_.size()) {
                in_.clear();
                in_head_ = 0;
            } else if (in_head_ >= 16384 * ch) {
                in_.erase(in_.begin(), in_.begin() + static_cast<ptrdiff_t>(in_head_));
                in_head_ = 0;
            }
        }
    }

    void Tempo::finish() {
        if (!bypass() && channels_) {
            process(true);
        }
    }

    size_t Tempo::read(float *out, size_t max_frames) {
        if (channels_ == 0 || out_head_ >= out_.size() || max_frames == 0) {
            return 0;
        }
        size_t limit = max_frames;
        if (!boundaries_.empty()) {
            const uint64_t b = boundaries_.front().out_frame;
            if (out_pulled_ >= b) {
                return 0;
            }
            limit = std::min<size_t>(limit, static_cast<size_t>(b - out_pulled_));
        }
        const size_t avail = (out_.size() - out_head_) / channels_;
        const size_t take = std::min(limit, avail);
        std::copy_n(out_.data() + out_head_, take * channels_, out);
        out_head_ += take * channels_;
        out_pulled_ += take;
        if (out_head_ == out_.size()) {
            out_.clear();
            out_head_ = 0;
        } else if (out_head_ >= 16384 * channels_) {
            out_.erase(out_.begin(), out_.begin() + static_cast<ptrdiff_t>(out_head_));
            out_head_ = 0;
        }
        return take;
    }

} // namespace lyren::audio
