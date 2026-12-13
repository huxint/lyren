#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <inplace_vector>
#include <span>
#include <string_view>
#include <vector>

namespace lyren::audio {

    inline constexpr size_t eq_band_count = 10;
    inline constexpr float eq_min_db = -12.f;
    inline constexpr float eq_max_db = 12.f;

    inline constexpr std::array<float, eq_band_count> eq_frequencies{31.f, 62.f, 125.f, 250.f, 500.f, 1000.f, 2000.f, 4000.f, 8000.f, 16000.f};
    inline constexpr std::array<std::string_view, eq_band_count> eq_band_labels{"31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};

    struct EqSettings {
        bool enabled = false;
        float preamp = 0.f; // dB, [-12, +12]
        std::array<float, eq_band_count> bands{};

        bool operator==(const EqSettings &) const = default;
    };

    struct EqPreset {
        std::string_view id;
        std::string_view name;
        std::array<float, eq_band_count> bands;
    };

    std::span<const EqPreset> eq_presets();
    const EqPreset *find_eq_preset(std::string_view id);
    const EqPreset *match_eq_preset(std::span<const float, eq_band_count> bands);

    // Zero-dependency 10-band biquad graphic equalizer (low-shelf @ 31 Hz, constant-Q peaking @ 62 Hz..8 kHz,
    // high-shelf @ 16 kHz). Call prepare() off the realtime thread; configure() and process() are allocation-free.
    class EqProcessor {
    public:
        void prepare(uint32_t rate, uint32_t channels);
        void configure(const EqSettings &settings);
        void reset();
        bool active() const {
            return active_;
        }
        void process(float *interleaved, size_t frames);

    private:
        struct Biquad {
            double b0 = 1.0, b1 = 0.0, b2 = 0.0;
            double a1 = 0.0, a2 = 0.0;
            bool enabled = false;
        };
        struct ActiveBand {
            double b0, b1, b2, a1, a2;
            size_t band;
        };

        void clear_band_state(size_t band);
        void clear_all_filters();
        void recompute();

        uint32_t rate_ = 0;
        uint32_t channels_ = 0;
        EqSettings settings_{};
        double preamp_linear_ = 1.0;
        bool active_ = false;
        bool has_processed_ = false;
        double wet_mix_ = 0.0;
        double wet_target_ = 0.0;
        double wet_step_ = 1.0;
        std::array<Biquad, eq_band_count> filters_{};
        std::inplace_vector<ActiveBand, eq_band_count> active_bands_;
        std::vector<double> z1_; // [band * channels + ch]
        std::vector<double> z2_;
    };

} // namespace lyren::audio
