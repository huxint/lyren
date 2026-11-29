#pragma once
#include <spa/utils/hook.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "audio/decoder.hpp"
#include "audio/meter.hpp"
#include "core/result.hpp"

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_stream;

namespace lyren::audio {

    // Short linear micro-ramp for pop-free pause, resume, and seek transitions.
    struct MicroRamp {
        float value = 0.f;
        float step = 0.f; // 1 / ramp_frames

        void configure(uint32_t sample_rate, uint32_t ms = 10) {
            const uint32_t frames = std::max<uint32_t>(1, sample_rate * ms / 1000);
            step = 1.f / static_cast<float>(frames);
        }

        // Applies a ramp towards target (0 or 1) across `frames` interleaved samples.
        // Returns true if value reached target during or before this block.
        bool apply(float *samples, size_t frames, size_t channels, float target) {
            if (value == target) {
                if (target == 0.f) {
                    std::fill_n(samples, frames * channels, 0.f);
                }
                return true;
            }
            const float dir = target > value ? 1.f : -1.f;
            for (size_t i = 0; i < frames; ++i) {
                value += dir * step;
                if ((dir > 0.f && value >= target) || (dir < 0.f && value <= target)) {
                    value = target;
                    if (target == 0.f) {
                        std::fill_n(samples + i * channels, (frames - i) * channels, 0.f);
                    }
                    return true;
                }
                for (size_t c = 0; c < channels; ++c) {
                    samples[i * channels + c] *= value;
                }
            }
            return value == target;
        }

        // Fades towards 0 across up to `frames`, returning how many frames were processed to reach 0.
        size_t fade_out(float *samples, size_t frames, size_t channels) {
            if (value <= 0.f) {
                return 0;
            }
            for (size_t i = 0; i < frames; ++i) {
                value -= step;
                if (value <= 0.f) {
                    value = 0.f;
                    std::fill_n(samples + i * channels, channels, 0.f);
                    return i + 1;
                }
                for (size_t c = 0; c < channels; ++c) {
                    samples[i * channels + c] *= value;
                }
            }
            return frames;
        }
    };

    // A PipeWire playback stream fed from a one-second ring. The decoder thread writes, PipeWire's realtime thread reads.
    class Output {
    public:
        // Run on PipeWire's (non-realtime) thread.
        struct Events {
            std::move_only_function<void(uint64_t)> drained;            // the last frame after finish() has played
            std::move_only_function<void(uint64_t)> transitioned;       // gapless boundary into generation was reached
            std::move_only_function<void(float)> volume;                // linear volume changed elsewhere (desktop mixer)
            std::move_only_function<void(uint64_t, std::string)> error; // PipeWire stream entered error state
        };

        // wake is bumped and notified when space frees up while set_waiting(true).
        Output(std::atomic<uint32_t> &wake, Events events);
        ~Output();
        Output(const Output &) = delete;
        Output &operator=(const Output &) = delete;

        // Decoder thread.
        Result<void> start(Format f, uint64_t generation); // checks PipeWire's channel limit, then starts or recreates the stream
        void flush(uint64_t first_frame);                  // seek: drops queued audio, the next written frame is first_frame
        size_t space() const;
        size_t capacity() const {
            return cap_;
        }
        size_t decode(Decoder &decoder, size_t frames); // 0 < frames <= space()
        void finish(uint64_t sequence);                 // end of stream after the last write
        bool can_mark_boundary() const;
        // Marks the current write position as a gapless track transition into generation with its loudness gain.
        bool mark_boundary(uint64_t generation, float next_gain);
        // Cancels an unconsumed boundary for generation so playback drains cleanly at that track's end instead.
        void cancel_boundary(uint64_t generation, uint64_t drain_sequence);
        void set_waiting(bool w) {
            waiting_.store(w, std::memory_order_relaxed);
        }

        // Main thread.
        void set_active(bool on, bool immediate = false);
        void set_volume(float linear);
        void set_gain(float linear) {
            gain_.store(linear, std::memory_order_relaxed);
        } // loudness, from the next cycle
        void set_name(std::string name); // media.name, what mixers show for the stream
        uint64_t position();             // frames played out of the speaker, also used by the decoder for seek recovery
        double latency_ms();             // current PipeWire output latency in ms, negative when unavailable
        size_t queued() const;           // frames in the ring
        // Cumulative audio sent to PipeWire; seeks and silence inserted during underruns do not count.
        double played_seconds() const {
            return static_cast<double>(played_ns_.load(std::memory_order_relaxed)) * 1e-9;
        }
        // The audio last sent to PipeWire, after the loudness gain and before the stream volume. Read once a frame
        // for meters: the four values need not come from the same cycle.
        Levels levels() const {
            return {level_[0].load(std::memory_order_relaxed), level_[1].load(std::memory_order_relaxed), level_[2].load(std::memory_order_relaxed),
                    level_[3].load(std::memory_order_relaxed)};
        }

    private:
        struct Boundary {
            uint64_t pos = 0;
            uint64_t generation = 0;
            float gain = 1.f;
        };
        static constexpr size_t boundary_slots = 4;

        friend struct StreamEvents;
        void process();
        void apply_volume();
        void publish(Levels l);

        std::atomic<uint32_t> &wake_;
        Events ev_;
        uint64_t generation_ = 0; // protected by the PipeWire loop lock
        uint64_t stream_id_ = 0;  // incremented on stream create/reuse/destroy under the PipeWire loop lock
        std::atomic<uint64_t> active_stream_id_{0};
        pw_thread_loop *loop_ = nullptr;
        pw_context *context_ = nullptr;
        pw_core *core_ = nullptr;
        pw_stream *stream_ = nullptr;
        spa_hook listener_{};
        Format fmt_;
        std::atomic<bool> active_{false}, stream_active_{false}, pause_ramp_{false}, drained_state_{false}, waiting_{false}, volume_ready_{false}, stream_error_{false};
        float volume_ = 1;
        std::atomic<float> gain_{1};
        std::string name_ = "Lyren";
        std::chrono::steady_clock::time_point volume_set_;

        std::unique_ptr<float[]> ring_;
        size_t cap_ = 0; // frames; equals fmt_.rate once a stream exists
        // Monotonic frame counters: r_ <= w_ <= r_ + cap_. Separate producer and consumer cache lines.
        // Fixed across translation units and compiler tuning; the supported x86-64 targets use 64-byte lines.
        static constexpr size_t cache_line_bytes = 64;
        alignas(cache_line_bytes) std::atomic<uint64_t> w_{0};
        // A flush is published as (drop_to, base) then a new flush_seq_; the reader applies it before its next read.
        std::atomic<uint64_t> drop_to_{0}, base_{0}, eos_{UINT64_MAX};
        // The completion belongs to the segment that triggered a drain, even after a seek.
        std::atomic<uint64_t> eos_sequence_{0}, drain_sequence_{0};
        std::atomic<uint32_t> flush_seq_{0};

        // Gapless track boundaries written by the decoder thread and consumed by the realtime thread.
        std::array<Boundary, boundary_slots> boundaries_{};
        std::atomic<uint32_t> boundary_write_{0};
        std::atomic<uint32_t> boundary_read_{0};
        std::atomic<uint64_t> cancel_boundary_gen_{0};
        std::atomic<uint64_t> cancel_boundary_seq_{0};

        alignas(cache_line_bytes) std::atomic<uint64_t> r_{0};
        std::atomic<uint64_t> played_{0};
        std::atomic<uint64_t> played_ns_{0};
        std::atomic<uint32_t> flush_applied_{0};
        uint32_t flush_seen_ = 0; // realtime thread
        bool draining_ = false;   // realtime thread
        bool flush_fading_ = false;
        MicroRamp ramp_;                // realtime thread
        std::vector<float> last_frame_; // realtime thread: last output frame for smooth fade-out on underrun/seek
        Meter meter_;                   // realtime thread
        std::array<std::atomic<float>, 4> level_{};
    };

} // namespace lyren::audio
