#include "audio/eq.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace lyren::audio {

    namespace {
        constexpr std::array<EqPreset, 9> presets{{
            {"flat", "Flat", {}},
            {"bass", "Bass boost", {5.f, 4.f, 3.f, 1.5f, 0.f, 0.f, 0.f, 0.f, 0.5f, 1.f}},
            {"vocal", "Vocal", {-2.f, -1.5f, -0.5f, 1.f, 2.5f, 3.5f, 3.f, 1.5f, 0.f, -1.f}},
            {"bright", "Treble boost", {0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 2.f, 3.f, 4.f, 4.5f}},
            {"electronic", "Electronic", {4.f, 3.5f, 1.5f, 0.f, -1.5f, 1.f, 0.5f, 1.5f, 3.5f, 4.f}},
            {"rock", "Rock", {3.5f, 2.5f, 1.f, -1.f, -1.5f, 0.5f, 2.f, 3.f, 3.5f, 3.f}},
            {"classical", "Classical", {2.f, 1.5f, 0.5f, 0.f, 0.f, 0.f, -0.5f, 1.f, 2.f, 2.5f}},
            {"acoustic", "Acoustic", {2.f, 1.5f, 1.f, 0.5f, 1.5f, 1.5f, 2.f, 2.f, 1.5f, 1.f}},
            {"late_night", "Late night", {-3.f, -2.f, 0.f, 1.5f, 2.f, 2.f, 1.f, 0.f, -1.5f, -2.5f}},
        }};

        float clamp_db(float v) {
            return std::isfinite(v) ? std::clamp(v, eq_min_db, eq_max_db) : 0.f;
        }
    } // namespace

    std::span<const EqPreset> eq_presets() {
        return presets;
    }

    const EqPreset *find_eq_preset(std::string_view id) {
        const auto it = std::ranges::find(presets, id, &EqPreset::id);
        return it == presets.end() ? nullptr : &*it;
    }

    const EqPreset *match_eq_preset(std::span<const float, eq_band_count> bands) {
        for (const auto &preset : presets) {
            if (std::ranges::equal(preset.bands, bands, [](float a, float b) {
                    return std::abs(a - b) <= 0.05f;
                })) {
                return &preset;
            }
        }
        return nullptr;
    }

    void EqProcessor::prepare(uint32_t rate, uint32_t channels) {
        rate_ = rate;
        channels_ = channels;
        const uint32_t ramp_frames = std::max<uint32_t>(1, rate_ * 5 / 1000);
        wet_step_ = 1.0 / static_cast<double>(ramp_frames);
        z1_.assign(eq_band_count * channels_, 0.0);
        z2_.assign(eq_band_count * channels_, 0.0);
        has_processed_ = false;
        wet_mix_ = 0.0;
        wet_target_ = 0.0;
        recompute();
    }

    void EqProcessor::configure(const EqSettings &settings) {
        settings_.enabled = settings.enabled;
        settings_.preamp = clamp_db(settings.preamp);
        for (size_t i = 0; i < eq_band_count; ++i) {
            settings_.bands[i] = clamp_db(settings.bands[i]);
        }
        recompute();
    }

    void EqProcessor::reset() {
        std::ranges::fill(z1_, 0.0);
        std::ranges::fill(z2_, 0.0);
        has_processed_ = false;
        wet_mix_ = active_ ? 1.0 : 0.0;
        wet_target_ = wet_mix_;
        if (!active_) {
            clear_all_filters();
        }
    }

    void EqProcessor::clear_band_state(size_t band) {
        if (channels_ == 0) {
            return;
        }
        std::fill_n(z1_.data() + band * channels_, channels_, 0.0);
        std::fill_n(z2_.data() + band * channels_, channels_, 0.0);
    }

    void EqProcessor::clear_all_filters() {
        for (auto &f : filters_) {
            f = {};
        }
        preamp_linear_ = 1.0;
        std::ranges::fill(z1_, 0.0);
        std::ranges::fill(z2_, 0.0);
    }

    void EqProcessor::recompute() {
        const bool was_active = active_;
        bool next_active = false;
        double next_preamp = 1.0;
        std::array<Biquad, eq_band_count> next_filters{};

        if (settings_.enabled && rate_ > 0 && channels_ > 0) {
            const double fs = static_cast<double>(rate_);
            if (std::abs(settings_.preamp) >= 0.01f) {
                next_preamp = std::pow(10.0, static_cast<double>(settings_.preamp) / 20.0);
                next_active = true;
            }
            for (size_t i = 0; i < eq_band_count; ++i) {
                const double gain_db = static_cast<double>(settings_.bands[i]);
                const double f0 = static_cast<double>(eq_frequencies[i]);
                if (std::abs(gain_db) < 0.01 || f0 <= 0.0 || f0 >= 0.45 * fs) {
                    continue;
                }

                const double A = std::pow(10.0, gain_db / 40.0);
                const double w0 = 2.0 * std::numbers::pi * f0 / fs;
                const double cw = std::cos(w0);
                const double sw = std::sin(w0);

                double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;
                if (i == 0) {
                    // Low-shelf (slope S = 1.0).
                    const double alpha = sw * (std::numbers::sqrt2 * 0.5);
                    const double two_sqrt_a_alpha = 2.0 * std::sqrt(A) * alpha;
                    b0 = A * ((A + 1.0) - (A - 1.0) * cw + two_sqrt_a_alpha);
                    b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cw);
                    b2 = A * ((A + 1.0) - (A - 1.0) * cw - two_sqrt_a_alpha);
                    a0 = (A + 1.0) + (A - 1.0) * cw + two_sqrt_a_alpha;
                    a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cw);
                    a2 = (A + 1.0) + (A - 1.0) * cw - two_sqrt_a_alpha;
                } else if (i + 1 == eq_band_count) {
                    // High-shelf (slope S = 1.0).
                    const double alpha = sw * (std::numbers::sqrt2 * 0.5);
                    const double two_sqrt_a_alpha = 2.0 * std::sqrt(A) * alpha;
                    b0 = A * ((A + 1.0) + (A - 1.0) * cw + two_sqrt_a_alpha);
                    b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cw);
                    b2 = A * ((A + 1.0) + (A - 1.0) * cw - two_sqrt_a_alpha);
                    a0 = (A + 1.0) - (A - 1.0) * cw + two_sqrt_a_alpha;
                    a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cw);
                    a2 = (A + 1.0) - (A - 1.0) * cw - two_sqrt_a_alpha;
                } else {
                    // Constant-Q peaking filter (1-octave bandwidth, Q ~= sqrt(2)).
                    const double alpha = sw / (2.0 * std::numbers::sqrt2);
                    b0 = 1.0 + alpha * A;
                    b1 = -2.0 * cw;
                    b2 = 1.0 - alpha * A;
                    a0 = 1.0 + alpha / A;
                    a1 = -2.0 * cw;
                    a2 = 1.0 - alpha / A;
                }

                const double inv_a0 = 1.0 / a0;
                next_filters[i] = {
                    .b0 = b0 * inv_a0,
                    .b1 = b1 * inv_a0,
                    .b2 = b2 * inv_a0,
                    .a1 = a1 * inv_a0,
                    .a2 = a2 * inv_a0,
                    .enabled = true,
                };
                next_active = true;
            }
        }

        active_ = next_active;
        wet_target_ = active_ ? 1.0 : 0.0;

        if (!active_) {
            // If we were actively filtering audio, hold coefficients during a 5 ms ramp to dry, then clear state.
            if (!has_processed_ || wet_mix_ <= 0.0) {
                wet_mix_ = 0.0;
                clear_all_filters();
            }
            return;
        }

        if (!was_active && (!has_processed_ || wet_mix_ <= 0.0)) {
            std::ranges::fill(z1_, 0.0);
            std::ranges::fill(z2_, 0.0);
            wet_mix_ = has_processed_ ? 0.0 : 1.0;
        } else {
            // Clear delay state for any band that transitioned to bypassed so re-enabling starts clean.
            for (size_t i = 0; i < eq_band_count; ++i) {
                if (!next_filters[i].enabled) {
                    clear_band_state(i);
                }
            }
        }
        preamp_linear_ = next_preamp;
        filters_ = next_filters;
    }

    void EqProcessor::process(float *interleaved, size_t frames) {
        if (frames == 0 || channels_ == 0) {
            return;
        }
        has_processed_ = true;
        if (!active_ && wet_mix_ <= 0.0) {
            return;
        }
        const size_t ch = channels_;
        const bool has_preamp = preamp_linear_ != 1.0;
        size_t offset = 0;

        // Smoothly crossfade dry/wet over ~5 ms when toggling EQ on or off.
        if (wet_mix_ != wet_target_) {
            const double dir = wet_target_ > wet_mix_ ? 1.0 : -1.0;
            while (offset < frames && wet_mix_ != wet_target_) {
                wet_mix_ += dir * wet_step_;
                if ((dir > 0.0 && wet_mix_ >= wet_target_) || (dir < 0.0 && wet_mix_ <= wet_target_)) {
                    wet_mix_ = wet_target_;
                }
                const double mix = wet_mix_;
                float *frame = interleaved + offset * ch;
                for (size_t c = 0; c < ch; ++c) {
                    const double dry = static_cast<double>(frame[c]);
                    double y = has_preamp ? dry * preamp_linear_ : dry;
                    for (size_t b = 0; b < eq_band_count; ++b) {
                        const Biquad &f = filters_[b];
                        if (!f.enabled) {
                            continue;
                        }
                        const size_t idx = b * ch + c;
                        const double x = y;
                        y = f.b0 * x + z1_[idx];
                        const double s1 = f.b1 * x - f.a1 * y + z2_[idx];
                        const double s2 = f.b2 * x - f.a2 * y;
                        z1_[idx] = std::abs(s1) < 1e-24 ? 0.0 : s1;
                        z2_[idx] = std::abs(s2) < 1e-24 ? 0.0 : s2;
                    }
                    frame[c] = static_cast<float>(dry + mix * (y - dry));
                }
                ++offset;
            }
            if (!active_ && wet_mix_ <= 0.0) {
                clear_all_filters();
                return;
            }
        }

        const size_t rem = frames - offset;
        if (!active_ || rem == 0) {
            return;
        }
        float *tail = interleaved + offset * ch;
        for (size_t c = 0; c < ch; ++c) {
            if (has_preamp) {
                for (size_t i = 0; i < rem; ++i) {
                    tail[i * ch + c] = static_cast<float>(static_cast<double>(tail[i * ch + c]) * preamp_linear_);
                }
            }
            for (size_t b = 0; b < eq_band_count; ++b) {
                const Biquad &f = filters_[b];
                if (!f.enabled) {
                    continue;
                }
                const size_t state_idx = b * ch + c;
                double s1 = z1_[state_idx];
                double s2 = z2_[state_idx];
                const double b0 = f.b0, b1 = f.b1, b2 = f.b2, a1 = f.a1, a2 = f.a2;
                for (size_t i = 0; i < rem; ++i) {
                    const double x = static_cast<double>(tail[i * ch + c]);
                    const double y = b0 * x + s1;
                    s1 = b1 * x - a1 * y + s2;
                    s2 = b2 * x - a2 * y;
                    tail[i * ch + c] = static_cast<float>(y);
                }
                z1_[state_idx] = std::abs(s1) < 1e-24 ? 0.0 : s1;
                z2_[state_idx] = std::abs(s2) < 1e-24 ? 0.0 : s2;
            }
        }
    }

} // namespace lyren::audio
