#include "audio/tempo.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>

namespace lyren::audio {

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
        if (boundaries_.size() == boundaries_.capacity()) {
            return;
        }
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

        // Signed squared normalized correlation: dot*|dot| / power preserves exact cosine ordering with zero sqrt calls.
        double ref_energy = 0.0;
        for (size_t i = 0; i < half_; i += coarse) {
            ref_energy += static_cast<double>(ref[i]) * ref[i];
        }
        size_t best = std::clamp(center, lo, hi);
        if (ref_energy <= 1e-18) {
            return best;
        }
        auto coarse_score = [&](size_t start) {
            const float *samples = search.data() + (start - lo);
            float dot = 0.f, power = 0.f;
            for (size_t i = 0; i < half_; i += coarse) {
                dot += ref[i] * samples[i];
                power += samples[i] * samples[i];
            }
            return power > 1e-12f ? (static_cast<double>(dot) * std::abs(static_cast<double>(dot))) / static_cast<double>(power) : -1e30;
        };
        double best_score = coarse_score(best);
        for (size_t pos = lo; pos <= hi; pos += coarse) {
            const double s = coarse_score(pos);
            if (s > best_score) {
                best_score = s;
                best = pos;
            }
        }
        if (best_score <= -1e29) {
            return std::clamp(center, lo, hi);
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
            for (size_t i = 0; i < half_; i += fine) {
                dot += ref[i] * samples[i];
            }
            return (static_cast<double>(dot) * std::abs(static_cast<double>(dot))) / power;
        };
        best_score = fine_score(best);
        for (size_t pos = fine_lo; pos <= fine_hi; ++pos) {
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
            for (size_t i = 0; i < half_; ++i) {
                const float w_out = window_[half_ + i], w_in = window_[i];
                for (size_t c = 0; c < ch; ++c) {
                    const size_t k = i * ch + c;
                    out_[base + k] = prev_tail_[k] * w_out + grain[k] * w_in;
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
