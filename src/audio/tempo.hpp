#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <inplace_vector>
#include <optional>
#include <vector>

namespace lyren::audio {

    inline constexpr float min_speed = 0.5f;
    inline constexpr float max_speed = 2.0f;

    float clamp_speed(float speed);

    // Zero-dependency pitch-preserving WSOLA time-stretcher (0.5x..2.0x).
    // Runs on the decoder thread; bypasses completely at 1.0x.
    class Tempo {
    public:
        struct Boundary {
            uint64_t out_frame = 0;
            uint64_t generation = 0;
            float gain = 1.f;
        };

        void configure(uint32_t rate, uint32_t channels, float speed);
        void reset();
        void release(); // clears state and frees working buffers when stopped or bypassed

        bool bypass() const {
            return std::abs(speed_ - 1.f) < 1e-4f;
        }
        size_t available() const {
            return channels_ ? (out_.size() - out_head_) / channels_ : 0;
        }
        // True when the next frame to pull crosses a track boundary.
        bool boundary_ready() const {
            return !boundaries_.empty() && out_pulled_ >= boundaries_.front().out_frame;
        }
        bool can_mark_boundary() const {
            return boundaries_.size() < boundaries_.capacity();
        }
        bool has_boundary(uint64_t generation) const {
            return std::ranges::contains(boundaries_, generation, &Boundary::generation);
        }

        // Feeds interleaved source frames and synthesizes any ready output frames.
        void push(const float *samples, size_t frames);
        // Marks a track boundary at the current source input position so it emerges at the exact stretched output frame.
        void mark_boundary(uint64_t generation, float gain);
        // Pops a boundary that has been reached by read().
        std::optional<Boundary> pop_boundary();
        // Flushes remaining buffered tail frames at end-of-stream.
        void finish();
        // Copies up to max_frames interleaved output frames (stopping before any pending boundary); returns frames copied.
        size_t read(float *out, size_t max_frames);

    private:
        void set_window(size_t half);
        void process(bool final);
        size_t find_best_offset(size_t center, size_t max_start);

        uint32_t channels_ = 0;
        float speed_ = 1.f;

        size_t half_ = 0;   // synthesis hop = win_ / 2
        size_t search_ = 0; // +/- search tolerance (frames)

        std::vector<float> window_;
        std::vector<float> in_;
        size_t in_head_ = 0; // consumed sample offset inside in_ (avoids per-hop memmove)
        double in_pos_ = 0.0;
        double expected_out_ = 0.0;
        uint64_t out_produced_ = 0;
        uint64_t out_pulled_ = 0;
        bool has_prev_ = false;
        std::vector<float> prev_tail_;  // half_ * channels_
        std::vector<float> analysis_;   // mono reference and search region
        std::vector<float> ref_dec_;    // coarse-decimated contiguous reference for SIMD correlation
        std::vector<float> search_dec_; // coarse-decimated contiguous search region
        std::vector<double> prefix_;    // prefix sum of squared samples for O(1) window energy

        std::vector<float> out_;
        size_t out_head_ = 0;
        std::inplace_vector<Boundary, 4> boundaries_;
    };

} // namespace lyren::audio
