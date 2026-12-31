#pragma once
#include <array>
#include <inplace_vector>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/env.hpp"
#include "app/state.hpp"
#include "audio/meter.hpp"
#include "audio/player.hpp"
#include "media/lyrics.hpp"
#include "media/timeline.hpp"
#include "sys/mpris.hpp"

namespace lyren {

    // The queue and what plays from it: the transport, the current song's stream and lyrics, the listening history, and
    // what the desktop's media controls and the listener's account hear about it.
    class Library;
    class Pins;

    class Playback {
    public:
        using State = audio::Player::State;
        using Mode = PlayMode;
        enum class SleepMode : uint8_t {
            off,
            timed,
            after_track
        };

        // silent: a scripted run, whose stream volume stays 0. Takes the queue and the history out of saved.
        Playback(Env &env, audio::Player &player, bool silent, SavedState &saved);
        ~Playback();
        Playback(const Playback &) = delete;
        Playback &operator=(const Playback &) = delete;

        std::move_only_function<void()> on_change;                        // something worth saving changed
        std::move_only_function<void()> on_publish;                       // playback metadata or status changed (tray, etc.)
        std::move_only_function<void()> on_lyrics;                        // lyrics timeline, loading state, or offset changed
        std::move_only_function<void(double)> on_seeked;                  // song position jumped after an explicit seek
        std::move_only_function<void(const Track &)> on_prefetch;         // upcoming track about to be pre-buffered
        std::move_only_function<void(SourceKey, int)> on_radio_skip;      // a radio is asked to move in either direction
        std::move_only_function<void(const Track &, bool)> on_cloud_play; // a cloud-reported listen started or settled

        // Answers the desktop's media controls from now on. raise brings the window forward.
        void connect(Library &library);
        void connect(Pins &pins);
        void connect(Bus &bus, std::move_only_function<void(std::string_view token)> raise, std::move_only_function<void(std::span<const std::string> uris)> open_uris = {},
                     std::move_only_function<void()> toggle_lyrics = {});
        void save(SavedStateView &to);
        void ensure_lyrics();
        void flush_local_listen();
        void config_changed(const Config::Playback *previous);
        // Preferred quality for a track from lyren.db, falling back to config.playback.quality.
        Quality track_quality(const Track &track) const;
        // Persists and switches the active song's quality without interrupting playback while buffering.
        void set_track_quality(Quality quality);
        // Preferred playback speed for a track from lyren.db, defaulting to 1.0x.
        float track_speed(const Track &track) const;
        // An account left: its radio and the listen being counted for it end.
        void forget(SourceKey source);

        // The queue.
        const std::vector<Track> &queue() const {
            return queue_;
        }
        uint64_t queue_version() const {
            return queue_version_;
        }
        uint64_t play_generation() const {
            return play_gen_;
        }
        uint64_t recent_version() const {
            return recent_version_;
        }
        int index() const {
            return current_;
        }
        const Track *current() const {
            return current_ >= 0 ? &queue_[static_cast<size_t>(current_)] : nullptr;
        }
        // Adjacent tracks that skip(+1) / skip(-1) will land on, for pre-caching stage artwork.
        const Track *peek_next();
        const Track *peek_previous() const;
        bool is_current(const Track &t) const {
            return current() && same(*current(), t);
        }
        // The queue cursor survives a stop or a finished track; only a pending or open stream is active.
        int active_index() const {
            const auto s = player_.state();
            return fetching_ || s == State::loading || s == State::playing || s == State::paused ? current_ : -1;
        }
        bool is_active(const Track &t) const {
            return active_index() >= 0 && is_current(t);
        }
        // The song before the last change and when that was, for the cross-fade between them.
        const Track &previous() const {
            return previous_;
        }
        double changed_at() const {
            return changed_at_;
        }
        // Direction of the most recent track switch (+1 forward, -1 backward).
        int switch_dir() const {
            return switch_dir_;
        }
        // Replaces the queue with list and plays its i-th song.
        void play(std::vector<Track> list, int i);
        // The whole list: in order from the top, or shuffled from a song picked at random.
        void play_all(std::vector<Track> list, bool shuffled);
        // A radio's songs: stepping asks the provider for the corresponding song instead of walking the queue.
        void play_radio(SourceKey source, const std::vector<Track> &songs, int i);
        bool radio() const {
            return radio_;
        }
        bool radio(const SourceKey &source) const {
            return radio_ && radio_source_ == source;
        }
        // The i-th song of the queue.
        void jump(int i);
        // Right away, after the one playing, keeping the rest of the queue.
        void play_now(Track track);
        // After the one playing.
        void play_next(Track track);
        void play_next(std::vector<Track> tracks);
        // At the end of the queue.
        void enqueue(Track track);
        void enqueue(std::vector<Track> tracks);
        // Reorders one entry within the queue without interrupting playback.
        void move(int from, int to);
        // Undo owns the displaced queue, or just the removed song and its insertion point.
        struct Snapshot {
            std::vector<Track> queue;
            int removed = -1;
            int current = -1;
            double position = 0;
            bool playing = false;
            bool radio = false;
            SourceKey radio_source{};
            uint64_t play_gen = 0;
        };
        Snapshot keep_only_current();
        Snapshot remove(int i);
        Snapshot clear();
        void restore(Snapshot snap);
        // seed, then the songs the service mixes with it from the liked playlist.
        Task<void> heartbeat(Track seed, std::string liked_playlist);

        // The transport.
        // Playing, or about to: wanted, and fetching, loading or sounding.
        bool playing() const;
        // True only while audio output is actually advancing (playing and not buffering).
        bool advancing() const {
            return !fetching_ && player_.state() == State::playing && !player_.buffering();
        }
        // Wanted but not heard yet: the stream is being fetched, opened or buffered.
        bool waiting() const;
        void toggle();
        void stop();
        void skip(int delta);
        Mode mode() const {
            return mode_;
        }
        void set_mode(Mode mode);
        // The slider's position, 0..1; 0 while muted.
        float volume() const {
            return muted_ ? 0 : volume_;
        }
        bool muted() const {
            return muted_;
        }
        void set_volume(float v); // unmutes
        void toggle_mute();
        float speed() const {
            return player_.speed();
        }
        double wall_seconds(double media_seconds) const {
            return media_seconds / static_cast<double>(std::max(audio::min_speed, speed()));
        }
        void set_speed(float speed);
        void preview_eq(const audio::EqSettings &eq);
        const std::vector<audio::AudioDevice> &audio_devices() const {
            return audio_devices_;
        }
        uint32_t graph_rate() {
            return player_.graph_rate();
        }
        audio::ExclusiveState exclusive_state() const {
            return player_.exclusive_state();
        }
        uint64_t random();

        // Sleep timer: pauses after a duration or once the current song finishes.
        SleepMode sleep_mode() const {
            return sleep_mode_;
        }
        double sleep_remaining() const;
        int sleep_remaining_seconds() const;
        void set_sleep_timer(std::chrono::seconds duration);
        void set_sleep_after_track();
        void cancel_sleep_timer();

        // Where the song stands. A preview is a part of its song: positions are in the file, times in the song.
        Timeline timeline() const {
            return {current() ? static_cast<double>(current()->duration) : 0, fetching_ ? 0.0 : player_.duration(), clip_start_};
        }
        double position();
        double song_time() {
            return timeline().to_song(position());
        }
        double lyric_time() {
            return song_time() + lyric_offset_seconds();
        }
        void seek(double song_seconds);
        bool seek_chorus();

        // The stream of the current song.
        struct StreamSpec {
            std::string level;
            std::string format;
            int bitrate = 0;
            int sample_rate = 0;
            int bit_depth = 0;
        };
        const audio::Player &player() const {
            return player_;
        }
        const StreamSpec &stream_spec() const {
            return stream_spec_;
        }
        // Smoothed 3-band output levels, stepped at most once per frame timestamp.
        const audio::Follower &levels(double now);
        double latency_ms() {
            return player_.latency_ms();
        }
        float track_gain() const {
            return track_gain_;
        }
        float track_peak() const {
            return track_peak_;
        }
        float applied_gain() const;
        bool trial() const {
            return trial_;
        }
        // The quality the service granted, in its own words.
        std::string_view level() const {
            return stream_spec_.level;
        }
        // Bitmask of Quality tiers available for the current track (0 before a stream loads).
        uint8_t available_qualities() const {
            return available_qualities_;
        }
        // When automatic source fallback supplied the current stream, names the platform providing the audio.
        const std::optional<SourceKey> &fallback_source() const {
            return fallback_source_;
        }
        // The chorus, s in the song; empty unless the end is after the start.
        std::pair<double, double> highlight() const {
            return {highlight_from_, highlight_to_};
        }

        // The lyrics of the current song. serial changes with the lines, for what is laid out from them.
        const std::vector<LyricLine> &lyrics() const {
            return lyrics_;
        }
        bool has_translation() const {
            return has_translation_;
        }
        bool has_romanization() const {
            return has_romanization_;
        }
        bool lyrics_loading() const {
            return lyrics_loading_;
        }
        double lyrics_since() const {
            return lyrics_since_;
        }
        uint64_t lyrics_serial() const {
            return lyrics_serial_;
        }
        int lyric_offset_ms() const {
            return lyric_offset_ms_;
        }
        double lyric_offset_seconds() const {
            return lyric_offset_ms_ / 1000.0;
        }
        const std::string &lyric_candidate_source() const {
            return lyric_cand_source_;
        }
        const std::string &lyric_candidate_track() const {
            return lyric_cand_track_;
        }
        bool has_custom_lyric_candidate() const {
            return !lyric_cand_source_.empty() && !lyric_cand_track_.empty();
        }
        void adjust_lyric_offset(int delta_ms);
        void reset_lyric_offset();
        void apply_lyric_candidate(const Track &candidate, std::vector<LyricLine> lines);
        void reset_lyric_candidate();
        // The line sung at the song time, or nullptr; nothing while the lyrics on hand are another song's.
        const LyricLine *line_at(const Track &track, double song_seconds) const;

        // What played on this device across all sources (including local files), newest first.
        const std::vector<Track> &recent() const {
            return recent_;
        }
        // What played on this device for a single platform, newest first.
        const std::vector<Track> &history(Source source, std::string_view instance = {}) const {
            if (auto it = history_.find(std::pair{source, instance}); it != history_.end()) {
                return it->second;
            }
            static const std::vector<Track> empty_history;
            return empty_history;
        }

    private:
        // A stream fetched ahead of its turn.
        struct Prefetched {
            std::string key;
            SourceKey source;
            uint64_t source_gen = 0;
            bool signed_in = false;
            Quality quality = Quality::exhigh;
            std::shared_ptr<audio::Spool> spool;
            uint64_t gen = 0;
            Stream stream;
            bool gapless_queued = false;
        };

        void insert_tracks(std::span<Track> tracks, bool next);
        void set_current(int i, bool replacing_queue = false, int dir = 1);
        Snapshot queue_state() const;
        void reset_shuffle(bool clear_failures = true);
        void advance_shuffle();
        void stop_skip_run(std::string_view reason = {});
        void replace(std::vector<Track> list, int i, bool clear_failures = true);
        void start(double at = 0, bool play = true, int direction = 1, bool song_position = false, std::optional<Quality> quality_req = std::nullopt);
        void step(int delta, bool automatic);
        // Stops the output and forgets the stream; the song stays current.
        void halt(double resume_at = 0);
        void stop_player(); // stops output and reports the actual listening time
        void report_listen(bool ended);
        Task<void> report_start(Track track);
        void seek_file(double at);
        int next_index();
        Task<void> load_track(Track t, bool seamless = false, std::optional<Quality> requested = std::nullopt);
        Task<void> load_lyrics(Track t);
        void start_lyrics(Track t);
        void drop_lyrics();
        Task<void> prefetch(Track t);
        void schedule_prefetch();
        void invalidate_gapless();
        void on_gapless_advance();
        void on_player();
        void apply_volume();
        void apply_gain();
        float crossfade_for(int next_i) const;
        float gain_for(float track_gain, float track_peak) const;
        std::shared_ptr<audio::Spool> open_stream_spool(const Track &t, const Stream &s, bool pin = true);
        void update_available_qualities(Source source, const Stream &s, Quality requested, bool preserve_cap);
        void notify_quality_feedback(Source eff_source, Quality requested, bool switched);
        void save_track_quality(const Track &track, Quality requested, std::optional<Quality> granted = std::nullopt);
        void apply_default_quality();
        void record_recent(const Track &track);
        void publish(); // the state the media controls show
        void touch();   // published and saved
        bool skip_trials() const {
            return env_.config.playback.trial == TrialMode::skip;
        }

        Env &env_;
        audio::Player &player_;
        bool silent_;

        std::vector<Track> queue_;
        int current_ = -1;
        Track previous_;
        double changed_at_ = -10;
        int8_t switch_dir_ = 1;
        bool radio_ = false;
        SourceKey radio_source_{};
        Mode mode_ = Mode::list;
        std::vector<int> shuffle_history_;
        int shuffle_next_ = -1;
        uint64_t rng_ = 0x2545f4914f6cdd1dull;

        uint64_t play_gen_ = 0, queue_gen_ = 0;
        uint64_t queue_version_ = 1, recent_version_ = 1;
        StringMap<uint64_t> source_gen_;
        uint64_t player_event_ = 0;
        State last_state_ = State::idle;
        bool want_play_ = false, fetching_ = false;
        bool retried_ = false, counted_ = false;
        static constexpr size_t max_failures = 5;
        size_t failures_ = 0;                           // consecutive failures, including across radio batches
        std::inplace_vector<int, max_failures> failed_; // failed indices in the current queue
        int skip_direction_ = 1;                        // keep searching in the requested direction until a track starts
        double resume_at_ = 0, last_pos_ = 0;           // nonnegative seconds within the current file
        std::optional<double> pending_song_seek_;       // nonnegative song seconds, only while fetching the stream
        std::optional<double> pending_trial_start_;     // trial clip start carried across mid-fetch quality reloads
        float volume_ = 0.7f;
        bool muted_ = false;

        Prefetched prefetch_;
        Loop::TimerId prefetch_timer_ = 0;
        SleepMode sleep_mode_ = SleepMode::off;
        Clock::time_point sleep_until_{};
        Loop::TimerId sleep_timer_ = 0;
        float track_gain_ = 0, track_peak_ = 0;        // loudness of the current stream
        bool trial_ = false;                           // the current stream is a preview clip
        StreamSpec stream_spec_;                       // the quality and audio format granted by the service
        uint8_t available_qualities_ = 0;              // Quality bitmask known available for the active song
        std::optional<SourceKey> fallback_source_;     // set when audio is streamed from another platform via auto_fallback
        double clip_start_ = 0;                        // where a trial clip sits in the song the lyrics are timed for
        double highlight_from_ = 0, highlight_to_ = 0; // the stream's chorus window, s in song time
        std::optional<Track> listen_;                  // the track whose listen is reported to the account
        double listen_started_ = 0;                    // cumulative output time at the start of this listen
        std::optional<Track> local_listen_;            // local cross-platform stats tracking (independent of sign-in)
        double local_listen_started_ = 0;

        std::vector<LyricLine> lyrics_;
        std::string lyrics_id_;
        int lyric_offset_ms_ = 0;
        std::string lyric_cand_source_, lyric_cand_track_;
        bool lyrics_loading_ = false, has_translation_ = false, has_romanization_ = false;
        double lyrics_since_ = -10;
        uint64_t lyrics_serial_ = 0;
        Loop::TimerId lyrics_reveal_timer_ = 0;
        Task<void> lyrics_task_;

        std::vector<Track> recent_; // newest first, at most 200 across all platforms
        SourceMap<std::vector<Track>> history_;
        std::vector<audio::AudioDevice> audio_devices_;
        Task<void> stream_task_, prefetch_task_;
        Pins *pins_ = nullptr;
        audio::Follower levels_;
        double levels_at_ = -1.0;
        std::unique_ptr<Mpris> mpris_;
    };

} // namespace lyren
