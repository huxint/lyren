#pragma once
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "audio/decoder.hpp"
#include "audio/eq.hpp"
#include "audio/output.hpp"
#include "audio/spool.hpp"
#include "audio/tempo.hpp"
#include "core/loop.hpp"

namespace lyren::audio {

    // Playback of one track at a time. The public API and on_change belong to the loop thread; decoding runs on its own
    // thread and output on PipeWire's.
    class Player {
    public:
        enum class State : uint8_t {
            idle,
            loading,
            playing,
            paused,
            ended,
            failed
        };

        Player(Loop &loop, net::Http &http);
        ~Player();
        Player(const Player &) = delete;
        Player &operator=(const Player &) = delete;

        std::move_only_function<void()> on_change;             // state, duration, volume or error changed
        std::move_only_function<void(double)> on_seeked;       // confirmed file position, in seconds
        std::move_only_function<void()> on_gapless_advance;    // seamless transition into queued next track occurred
        std::move_only_function<void()> on_exclusive_fallback; // exclusive request fell back to shared mode
        std::move_only_function<void()> on_devices_changed;    // PipeWire Audio/Sink list changed

        struct NextTrack {
            std::shared_ptr<Spool> spool;
            std::optional<crypto::Aes128Key> key;
            float gain = 1.f;
            float crossfade_seconds = 0.f; // > 0 blends track A's tail with track B's head
        };
        struct StreamSwap {
            std::shared_ptr<Spool> spool;
            std::optional<crypto::Aes128Key> key;
            float gain = 1.f;
            double preseek_at = 0.0;   // estimated file position in the replacement stream for background pre-buffering
            double offset_delta = 0.0; // replacement file_pos = current file_pos + offset_delta
            std::move_only_function<void(bool ok, std::string error)> on_done;
        };

        void open(std::shared_ptr<Spool> spool, bool play = true, std::optional<crypto::Aes128Key> key = {}, double start_at = 0.0);
        void open_url(std::string url, bool play = true, std::optional<crypto::Aes128Key> key = {}, double start_at = 0.0) {
            open(Spool::url(http_, std::move(url)), play, key, start_at);
        }
        void open_file(const std::string &path, bool play = true, double start_at = 0.0) {
            open(Spool::file(path), play, {}, start_at);
        }
        // Pre-opens and pre-seeks a replacement stream in the background while keeping current audio playing,
        // then hot-swaps at the live audible position with no loading silence.
        void swap_stream(StreamSwap next);
        void cancel_swap();
        bool swapping() const {
            return pending_swap_gen_ != 0;
        }
        // Queues the upcoming track for zero-gap (or crossfaded) splicing when its decoded format matches the current track.
        void queue_next(NextTrack next);
        void clear_next();
        void play();
        void pause();
        void toggle() {
            state_ == State::playing ? pause() : play();
        }
        void seek(double seconds);
        void stop();
        void set_volume(float v); // slider position 0..1; the stream gets v³
        void set_gain(float linear) {
            cur_gain_.store(linear, std::memory_order_relaxed);
            out_.set_gain(linear);
        } // loudness correction applied to the samples
        void set_speed(float speed); // pitch-preserving playback speed (0.5..2.0)
        void set_eq(const EqSettings &eq) {
            out_.set_eq(eq);
        }
        void set_output(std::string_view node_name, bool rate_passthrough, bool exclusive = false) {
            out_.set_output(node_name, rate_passthrough, exclusive);
        }
        ExclusiveState exclusive_state() const {
            return out_.exclusive_state();
        }
        void set_title(std::string title) {
            out_.set_name(std::move(title));
        }

        State state() const {
            return state_;
        }
        double position(); // seconds
        double played_seconds() const {
            return out_.played_seconds();
        }
        double duration() const {
            return duration_;
        }
        float volume() const {
            return volume_;
        }
        float speed() const {
            return speed_;
        }
        std::vector<AudioDevice> devices() const {
            return out_.devices();
        }
        uint32_t graph_rate() {
            return state_ == State::playing || state_ == State::paused ? out_.graph_rate() : 0;
        }
        bool buffering() const; // playing, but starved by the network
        // What the meters show: the loudness of the audio going out now, silent unless it plays.
        Levels levels() const {
            return state_ == State::playing ? out_.levels() : Levels{};
        }
        const std::string &error() const {
            return error_;
        }
        Format format() const {
            return format_;
        }
        std::string_view codec() const {
            return codec_;
        }
        const Spool *spool() const {
            return spool_.get();
        }
        double latency_ms() {
            return state_ == State::playing || state_ == State::paused ? out_.latency_ms() : -1.0;
        }
        int bitrate_kbps() const {
            if (!spool_ || duration_ <= 0) {
                return 0;
            }
            const uint64_t total = spool_->progress().second;
            return total > 0 ? static_cast<int>(std::llround(static_cast<double>(total) * 8.0 / (duration_ * 1000.0))) : 0;
        }

    private:
        struct CmdOpen {
            uint64_t gen;
            std::shared_ptr<Spool> spool;
            uint64_t seq;
            std::optional<crypto::Aes128Key> key;
            double start_at = 0.0;
        };
        struct CmdSeek {
            uint64_t gen;
            double seconds;
            uint64_t seq;
        };
        struct CmdStop {};
        struct CmdQueueNext {
            uint64_t gen;
            std::shared_ptr<Spool> spool;
            uint64_t seq;
            std::optional<crypto::Aes128Key> key;
            float gain;
            float crossfade;
        };
        struct CmdNextReady {
            uint64_t gen;
            std::unique_ptr<Decoder> dec;
        };
        struct CmdSwapReady {
            uint64_t swap_gen;
            uint64_t target_gen;
            std::shared_ptr<Spool> spool;
            std::unique_ptr<Decoder> dec;
            std::optional<crypto::Aes128Key> key;
            float gain = 1.f;
            double offset_delta = 0.0;
        };
        struct CmdClearNext {
            uint64_t gen;
        };
        struct CmdReleasePrev {
            uint64_t gen;
        };
        struct CmdSetSpeed {
            uint64_t gen;
            float speed;
        };
        struct CmdQuit {};
        using Cmd = std::variant<CmdOpen, CmdSeek, CmdStop, CmdQueueNext, CmdNextReady, CmdSwapReady, CmdClearNext, CmdReleasePrev, CmdSetSpeed, CmdQuit>;
        struct GaplessInfo {
            uint64_t gen = 0;
            Format format;
            uint64_t length = 0;
            std::string_view codec;
            std::shared_ptr<Spool> spool;
        };
        struct OpenReq {
            uint64_t gen = 0;
            uint64_t target_gen = 0;
            std::shared_ptr<Spool> spool;
            std::optional<crypto::Aes128Key> key;
            bool swap = false;
            float gain = 1.f;
            double preseek_at = 0.0;
            double offset_delta = 0.0;
        };

        uint64_t cancel_next(const Spool *keep_open = nullptr, bool discard = false);
        void post(auto fn) {
            loop_.post([stop = lifetime_.get_token(), fn = std::move(fn)]() mutable {
                if (!stop.stop_requested()) {
                    fn();
                }
            });
        }
        void push(Cmd c);
        void run();
        void run_opener(std::stop_token stop);
        void changed();

        Loop &loop_;
        net::Http &http_;
        std::atomic<uint32_t> wake_{0};
        std::stop_source lifetime_;
        Output out_;

        // Loop thread.
        uint64_t next_gen_id_ = 0;
        uint64_t gen_ = 0, cancelled_next_gen_ = 0, seek_seq_ = 0;
        State state_ = State::idle;
        bool want_play_ = false;
        double duration_ = 0, last_pos_ = 0;
        float volume_ = 1;
        float speed_ = 1.f;
        std::atomic<float> cur_gain_{1.f};
        std::atomic<uint32_t> active_rate_{0};
        Format format_;
        std::string_view codec_;
        std::string error_;
        std::shared_ptr<Spool> spool_;
        std::shared_ptr<Spool> next_spool_;
        std::atomic<uint64_t> next_gen_{0};
        uint64_t pending_swap_gen_ = 0;
        std::shared_ptr<Spool> swap_spool_;
        std::atomic<uint64_t> swap_gen_{0};
        std::move_only_function<void(bool ok, std::string error)> swap_done_;

        std::mutex opener_m_;
        std::condition_variable_any opener_cv_;
        std::optional<OpenReq> opener_req_;
        std::shared_ptr<Spool> opener_active_spool_;

        std::mutex m_;
        std::vector<Cmd> cmds_;
        std::optional<GaplessInfo> gapless_ready_;
        std::jthread opener_thread_;
        std::jthread thread_;
    };

} // namespace lyren::audio
