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
        // Fold the front channels once per hop. Opposite-phase stereo needs a single channel for correlation.
        analysis_.resize(2 * half_ + hi - lo);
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
        project(search, in_.data() + lo * ch, stereo);

        auto energy = [&](size_t step) {
            double sum = 0;
            for (size_t i = 0; i < half_; i += step) {
                sum += static_cast<double>(ref[i]) * ref[i];
            }
            return sum;
        };
        auto score_at = [&](size_t start, size_t step, double ref_energy) {
            const float *samples = search.data() + (start - lo);
            double dot = 0, power = 0;
            for (size_t i = 0; i < half_; i += step) {
                dot += static_cast<double>(ref[i]) * samples[i];
                power += static_cast<double>(samples[i]) * samples[i];
            }
            const double denom = std::sqrt(ref_energy * power);
            return denom > 1e-9 ? dot / denom : -2.0;
        };
        // Coarse pass (4-frame stride) followed by fine pass (+/-3 frames) for low CPU cost and sample-exact phase lock.
        size_t best = std::clamp(center, lo, hi);
        const double coarse_energy = energy(4);
        if (coarse_energy == 0.0) {
            return best;
        }
        double best_score = score_at(best, 4, coarse_energy);
        for (size_t pos = lo; pos <= hi; pos += 4) {
            const double s = score_at(pos, 4, coarse_energy);
            if (s > best_score) {
                best_score = s;
                best = pos;
            }
        }
        if (best_score < -1.5) {
            return std::clamp(center, lo, hi);
        }
        const size_t fine_lo = best > lo + 3 ? best - 3 : lo;
        const size_t fine_hi = std::min(hi, best + 3);
        const double fine_energy = energy(2);
        best_score = score_at(best, 2, fine_energy);
        for (size_t pos = fine_lo; pos <= fine_hi; ++pos) {
            const double s = score_at(pos, 2, fine_energy);
            if (s > best_score) {
                best_score = s;
                best = pos;
            }
        }
        return best;
    }

    void Tempo::process(bool final) {
        const size_t ch = channels_;
        const size_t frames = in_.size() / ch;
        const auto target = static_cast<uint64_t>(std::llround(expected_out_));
        if (final) {
            if (frames == 0) {
                return;
            }
            if (!has_prev_ && frames < window_.size()) {
                set_window(std::max<size_t>(1, frames / 4));
                search_ = std::min(search_, half_ / 2);
            }
            in_.resize((frames + window_.size()) * ch, 0.f);
        }
        const double hop = static_cast<double>(half_) * speed_;
        if (!has_prev_) {
            if (!final && frames < window_.size()) {
                return;
            }
            // Emit the first half unwindowed to preserve the attack.
            out_.append_range(std::span(in_).first(half_ * ch));
            std::copy_n(in_.data() + half_ * ch, half_ * ch, prev_tail_.data());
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
            const float *grain = in_.data() + best * ch;
            const size_t base = out_.size();
            out_.resize(base + half_ * ch);
            for (size_t i = 0; i < half_; ++i) {
                for (size_t c = 0; c < ch; ++c) {
                    const size_t k = i * ch + c;
                    out_[base + k] = prev_tail_[k] * window_[half_ + i] + grain[k] * window_[i];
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
        } else if (in_pos_ > search_ + window_.size()) {
            const size_t drop = static_cast<size_t>(in_pos_) - search_;
            in_.erase(in_.begin(), in_.begin() + static_cast<ptrdiff_t>(drop * ch));
            in_pos_ -= static_cast<double>(drop);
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
