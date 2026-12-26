#pragma once
#include <spa/utils/hook.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "audio/decoder.hpp"
#include "audio/eq.hpp"
#include "audio/meter.hpp"
#include "core/result.hpp"

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_registry;
struct pw_stream;
struct spa_source;

namespace lyren::audio {

    enum class ExclusiveState : uint8_t {
        off,      // exclusive mode disabled
        standby,  // exclusive mode enabled, stream released while paused or idle
        active,   // stream connected with PW_STREAM_FLAG_EXCLUSIVE
        fallback, // exclusive request rejected (sink busy), playing in shared mode
    };

    struct AudioDevice {
        uint32_t id = 0;
        std::string name;        // PipeWire node.name (persisted in config)
        std::string description; // Human-readable label (node.description)

        bool operator==(const AudioDevice &) const = default;
    };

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
            std::move_only_function<void(uint64_t)> exclusive_fallback; // exclusive request fell back to shared mode
            std::move_only_function<void()> devices_changed;            // PipeWire Audio/Sink list changed
        };

        // wake is bumped and notified when space frees up while set_waiting(true).
        Output(std::atomic<uint32_t> &wake, Events events);
        ~Output();
        Output(const Output &) = delete;
        Output &operator=(const Output &) = delete;

        // Decoder thread.
        Result<void> start(Format f, uint64_t generation); // checks PipeWire's channel limit, then starts or recreates the stream
        void release();                                    // destroys the stream and releases ring memory when stopped
        void flush(uint64_t first_frame);                  // seek: drops queued audio, the next written frame is first_frame
        size_t space() const;
        size_t capacity() const {
            return cap_;
        }
        // Read directly into the next contiguous ring segment, up to space() frames.
        size_t fill(auto &source, size_t frames) {
            const uint64_t w = w_.load(std::memory_order_relaxed);
            const size_t at = static_cast<size_t>(w % cap_);
            const size_t n = source.read(ring_.get() + at * fmt_.channels, std::min(frames, cap_ - at));
            w_.store(w + n, std::memory_order_release);
            return n;
        }

        void write(const float *samples, size_t frames); // writes pre-processed interleaved frames into the ring
        void finish(uint64_t sequence);                  // end of stream after the last write
        bool can_mark_boundary() const;
        bool has_boundary(uint64_t generation) const;
        // Marks the current write position as a gapless track transition into generation with its loudness gain.
        void mark_boundary(uint64_t generation, float next_gain);
        // Cancels an unconsumed boundary for generation so playback drains cleanly at that track's end instead.
        void cancel_boundary(uint64_t generation, uint64_t drain_sequence);
        void set_waiting(size_t want_space) {
            waiting_space_.store(want_space, want_space > 0 ? std::memory_order_seq_cst : std::memory_order_release);
        }

        // Main thread.
        void set_active(bool on, bool immediate = false);
        void set_volume(float linear);
        void set_gain(float linear) {
            gain_.store(linear, std::memory_order_relaxed);
        } // loudness, from the next cycle
        void set_speed(float speed); // timeline rate multiplier (0.5..2.0)
        void set_eq(const EqSettings &eq);
        void set_output(std::string_view node_name, bool rate_passthrough, bool exclusive = false); // empty name follows the default sink
        ExclusiveState exclusive_state() const {
            return exclusive_state_.load(std::memory_order_acquire);
        }
        std::vector<AudioDevice> devices() const;
        uint32_t graph_rate();           // negotiated PipeWire graph rate in Hz, 0 when unavailable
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
        struct TimingSnapshot {
            uint64_t epoch = 0;
            int64_t steady_origin_ns = 0;
            int64_t delay = 0;
            uint32_t rate_num = 0;
            uint32_t rate_denom = 0;
            uint64_t queued = 0;
            uint64_t buffered = 0;
            uint64_t size = 0;
            uint32_t stream_rate = 0;
            bool valid = false;
        };
        struct TimingSlot {
            std::atomic<uint64_t> epoch{0};
            std::atomic<int64_t> steady_origin_ns{0};
            std::atomic<int64_t> delay{0};
            std::atomic<uint32_t> rate_num{0};
            std::atomic<uint32_t> rate_denom{0};
            std::atomic<uint64_t> queued{0};
            std::atomic<uint64_t> buffered{0};
            std::atomic<uint64_t> size{0};
            std::atomic<uint32_t> stream_rate{0};
            std::atomic<bool> valid{false};
        };
        static constexpr size_t boundary_slots = 4;

        enum class ExclusivePhase : uint8_t {
            none,
            connecting,
            established,
            fallback_pending,
            fallback,
        };
        friend struct StreamEvents;
        friend struct RegistryEvents;
        bool ensure_core_locked();
        void disconnect_core_locked();
        void destroy_stream_locked();
        void teardown_stream_locked();
        void suspend_stream_locked();
        void fail_stream_locked(std::string err);
        void update_exclusive_state_locked();
        Result<void> create_stream_locked(bool allow_exclusive = true);
        void reconnect_stream_locked(bool allow_exclusive = true);
        void publish_timing(const TimingSnapshot &snap);
        void invalidate_timing() {
            timing_epoch_.fetch_add(1, std::memory_order_release);
        }
        TimingSnapshot read_timing() const;
        void sync_eq();
        void apply_flush_state(uint32_t s);
        void wake_if_waiting();
        void process();
        void apply_volume();
        void publish(Levels l);

        std::atomic<uint32_t> &wake_;
        Events ev_;
        uint64_t generation_ = 0; // protected by the PipeWire loop lock
        uint64_t stream_id_ = 0;  // incremented on stream create/reconnect/destroy under the PipeWire loop lock
        std::atomic<uint64_t> active_stream_id_{0};
        std::atomic<uint64_t> session_id_{0}; // incremented on start/flush/destroy; preserved across device/rate reconnect
        pw_thread_loop *loop_ = nullptr;
        pw_context *context_ = nullptr;
        pw_core *core_ = nullptr;
        pw_registry *registry_ = nullptr;
        pw_stream *stream_ = nullptr;
        spa_source *fallback_event_ = nullptr;
        spa_hook listener_{};
        spa_hook registry_listener_{};
        Format fmt_;
        std::atomic<bool> active_{false}, stream_active_{false}, pause_ramp_{false}, drained_state_{false}, drain_delivered_{false}, volume_ready_{false}, stream_error_{false};
        float volume_ = 1;
        std::atomic<float> gain_{1};
        std::atomic<float> speed_{1.f};
        std::string name_ = "Lyren";
        std::string target_device_;
        bool rate_passthrough_ = false;
        bool exclusive_ = false;
        ExclusivePhase exclusive_phase_ = ExclusivePhase::none;
        uint64_t fallback_stream_id_ = 0;
        std::atomic<ExclusiveState> exclusive_state_{ExclusiveState::off};
        mutable std::mutex devices_mutex_;
        std::vector<AudioDevice> devices_;
        std::chrono::steady_clock::time_point volume_set_;

        // Lock-free EQ configuration snapshot (written on main thread, read on realtime thread).
        std::atomic<bool> eq_enabled_{false};
        std::atomic<float> eq_preamp_{0.f};
        std::array<std::atomic<float>, eq_band_count> eq_bands_{};
        std::atomic<uint32_t> eq_ver_{0};
        uint32_t eq_seen_ = 0; // realtime thread
        EqProcessor eq_;       // realtime thread

        std::unique_ptr<float[]> ring_;
        size_t cap_ = 0; // frames; equals fmt_.rate once a stream exists
        // Monotonic frame counters: r_ <= w_ <= r_ + cap_. Separate producer and consumer cache lines.
        // Fixed across translation units and compiler tuning; the supported x86-64 targets use 64-byte lines.
        static constexpr size_t cache_line_bytes = 64;
        alignas(cache_line_bytes) std::atomic<uint64_t> w_{0};
        std::atomic<size_t> waiting_space_{0}; // 0 = not waiting; SIZE_MAX = boundary slot; else minimum ring space
        // A flush is published as (drop_to, flush_base) then a new flush_seq_; the reader applies it before its next read.
        std::atomic<uint64_t> drop_to_{0}, flush_base_{0}, eos_{UINT64_MAX};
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
        static constexpr uint64_t played_scale = 256;
        std::atomic<uint64_t> floor_base_{0}; // realtime-owned floor for position() after flush_seq_ is applied
        std::atomic<uint64_t> played_fp_{0};  // source frames * played_scale
        std::atomic<uint64_t> played_ns_{0};
        std::atomic<uint32_t> flush_applied_{0};
        uint32_t flush_seen_ = 0;             // realtime thread
        bool draining_ = false;               // realtime thread
        bool pending_boundary_drain_ = false; // realtime thread (preserved across reconnect until delivered)
        uint64_t pending_boundary_drain_seq_ = 0;
        bool flush_fading_ = false;
        MicroRamp ramp_;                // realtime thread
        std::vector<float> last_frame_; // realtime thread: last output frame for smooth fade-out on underrun/seek
        Meter meter_;                   // realtime thread
        std::array<std::atomic<float>, 4> level_{};

        // Single-writer lock-free timing snapshot published by process() so UI-thread position()/latency_ms()/graph_rate() never take loop_.
        std::atomic<uint64_t> timing_epoch_{1};
        std::atomic<uint32_t> timing_ver_{0};
        TimingSlot timing_{};
    };

} // namespace lyren::audio
