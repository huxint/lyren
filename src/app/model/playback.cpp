#include "app/model/playback.hpp"
#include "app/model/library.hpp"
#include "app/model/matcher.hpp"
#include "app/model/pins.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>

#include "app/state.hpp"
#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/i18n.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "local/local.hpp"
#include "sys/paths.hpp"

namespace lyren {

    Playback::Playback(Env &env, audio::Player &player, bool silent, SavedState &saved)
    : env_(env),
      player_(player),
      silent_(silent),
      queue_(std::move(saved.queue)),
      current_(saved.current),
      mode_(saved.mode),
      resume_at_(saved.position),
      last_pos_(saved.position),
      volume_(saved.volume),
      muted_(saved.muted),
      recent_(std::move(saved.recent)) {
        rng_ ^= static_cast<uint64_t>(unix_timestamp());
        for (const auto &track : recent_) {
            history_[source_view(track)].push_back(track);
        }
        player_.on_change = [this] {
            on_player();
        };
        player_.on_seeked = [this](double at) {
            last_pos_ = at;
            const double song_at = timeline().to_song(at);
            if (mpris_) {
                mpris_->seeked(song_at);
            }
            if (on_seeked) {
                on_seeked(song_at);
            }
        };
        player_.on_gapless_advance = [this] {
            on_gapless_advance();
        };
        player_.on_exclusive_fallback = [this] {
            env_.notify_keyed("exclusive-fallback", std::string(lyren::tr("Output device is in use; playing in shared mode")), "headphones");
            env_.redraw();
        };
        audio_devices_ = player_.devices();
        player_.on_devices_changed = [this] {
            audio_devices_ = player_.devices();
            env_.redraw();
        };
        config_changed(nullptr);
        apply_volume();
    }

    Playback::~Playback() {
        env_.loop.cancel(prefetch_timer_);
        env_.loop.cancel(sleep_timer_);
        env_.loop.cancel(std::exchange(lyrics_reveal_timer_, 0));
        lyrics_task_ = {};
        player_.on_change = nullptr;
        player_.on_seeked = nullptr;
        player_.on_gapless_advance = nullptr;
        player_.on_exclusive_fallback = nullptr;
        player_.on_devices_changed = nullptr;
    }

    void Playback::connect(Library &library) {
        // A radio has no queue to walk: its platform says what comes next.
        on_radio_skip = [this, &library](SourceKey source, int direction) {
            const auto &shelf = library.shelf(source);
            const bool moved = direction < 0 ? library.rewind_radio(source) : library.advance_radio(source);
            if (moved) {
                replace(shelf.radio, shelf.radio_pos, false);
            } else if (direction > 0 && shelf.radio_pending) {
                halt();
                touch();
            } else if (direction > 0) {
                stop_skip_run();
            }
        };
        on_cloud_play = [&library](const Track &track, bool settled) {
            library.note_cloud_play(track, settled);
        };
        library.subscribe([this, &library](const Library::Event &event) {
            const SourceKey sk = event.source_key();
            if (event.kind == Library::Event::Kind::left) {
                forget(sk);
            } else if (event.kind == Library::Event::Kind::loaded) {
                const Track *cur = current();
                const bool matches = (cur && cur->source == sk.source && cur->instance == sk.instance) || (fallback_source_ && *fallback_source_ == sk);
                if (matches && available_qualities_ != 0) {
                    available_qualities_ = 0;
                    env_.redraw();
                }
            } else if (event.kind == Library::Event::Kind::radio_ready && radio(sk)) {
                const auto &shelf = library.shelf(sk);
                replace(shelf.radio, shelf.radio_pos, false);
            } else if (event.kind == Library::Event::Kind::radio_exhausted && radio(sk)) {
                stop_skip_run();
            }
        });
    }

    void Playback::connect(Pins &pins) {
        pins_ = &pins;
    }

    void Playback::connect(Bus &bus, std::move_only_function<void(std::string_view token)> raise, std::move_only_function<void(std::span<const std::string> uris)> open_uris,
                           std::move_only_function<void()> toggle_lyrics) {
        if (!bus.get()) {
            return;
        }
        Mpris::Handlers h{
            .raise = std::move(raise),
            .open_uris = std::move(open_uris),
            .toggle_lyrics = std::move(toggle_lyrics),
            .quit =
                [this] {
                    env_.loop.quit();
                },
            .play =
                [this] {
                    if (!playing()) {
                        toggle();
                    }
                },
            .pause =
                [this] {
                    if (playing()) {
                        toggle();
                    }
                },
            .toggle =
                [this] {
                    toggle();
                },
            .stop =
                [this] {
                    stop();
                },
            .next =
                [this] {
                    skip(1);
                },
            .previous =
                [this] {
                    skip(-1);
                },
            .seek =
                [this](double at) {
                    seek(at);
                },
            .volume =
                [this](double v) {
                    set_volume(static_cast<float>(v));
                },
            .rate =
                [this](double r) {
                    set_speed(static_cast<float>(r));
                },
            .loop_one =
                [this](bool on) {
                    if (on) {
                        set_mode(Mode::one);
                    } else if (mode_ == Mode::one) {
                        set_mode(Mode::list);
                    }
                },
            .shuffle =
                [this](bool on) {
                    if (on) {
                        set_mode(Mode::shuffle);
                    } else if (mode_ == Mode::shuffle) {
                        set_mode(Mode::list);
                    }
                },
            .position =
                [this] {
                    return song_time();
                },
        };
        mpris_ = Mpris::create(bus, std::move(h));
        publish();
    }

    void Playback::save(SavedStateView &to) {
        to.volume = volume_;
        to.muted = muted_;
        to.mode = mode_;
        to.queue = queue_;
        to.current = current_;
        to.recent = recent_;
        const auto state = player_.state();
        to.position = !fetching_ && (state == State::playing || state == State::paused) ? player_.position() : resume_at_ > 0 ? resume_at_ : last_pos_;
    }

    void Playback::config_changed(const Config::Playback *previous) {
        const auto &pb = env_.config.playback;
        if (!silent_ && (!previous || pb.cache_size != previous->cache_size)) {
            audio::Spool::set_cache_limit(static_cast<uint64_t>(std::max(0, pb.cache_size)) << 20);
        }
        if (!previous || pb.output_device != previous->output_device || pb.rate_passthrough != previous->rate_passthrough || pb.exclusive != previous->exclusive) {
            player_.set_output(pb.output_device, pb.rate_passthrough, pb.exclusive);
        }
        if (!previous || pb.eq != previous->eq) {
            player_.set_eq(pb.eq.to_settings());
        }
        if (previous && pb.normalize != previous->normalize) {
            apply_gain();
        }
        const bool quality_changed = previous && pb.quality != previous->quality;
        if (previous && (pb.crossfade != previous->crossfade || pb.normalize != previous->normalize || pb.trial != previous->trial || quality_changed)) {
            invalidate_gapless();
            if (quality_changed) {
                prefetch_ = {};
                apply_default_quality();
            }
            schedule_prefetch();
            publish();
        }
    }

    Quality Playback::track_quality(const Track &track) const {
        if (env_.store) {
            if (const auto q = env_.store->track_quality(track)) {
                return *q;
            }
        }
        return env_.config.playback.quality;
    }

    void Playback::save_track_quality(const Track &track, Quality requested, std::optional<Quality> granted) {
        if (!env_.store) {
            return;
        }
        const Quality target = requested == env_.config.playback.quality ? env_.config.playback.quality : granted.value_or(requested);
        env_.store->set_track_quality(track, target == env_.config.playback.quality ? std::nullopt : std::optional{target});
    }

    void Playback::apply_default_quality() {
        const Track *cur = current();
        const Source eff_source = fallback_source_ ? fallback_source_->source : (cur ? cur->source : Source::local);
        if (!cur || cur->source == Source::local || cur->cloud || eff_source == Source::local) {
            return;
        }
        if (env_.store && env_.store->track_quality(*cur).has_value()) {
            return;
        }
        if (active_index() < 0) {
            stream_task_ = {};
            stream_spec_ = {};
            available_qualities_ = 0;
            publish();
            env_.redraw();
            return;
        }
        if (fetching_) {
            const bool was_playing = want_play_;
            const double file_pos = position();
            const double song_pos = pending_song_seek_ ? *pending_song_seek_ : (timeline().duration() > 0 ? timeline().to_song(file_pos) : clip_start_ + file_pos);
            start(song_pos, was_playing, skip_direction_, true);
            return;
        }
        const auto granted = parse_quality_level(stream_spec_.level);
        const uint8_t avail = available_qualities_ ? available_qualities_ : platform_qualities(eff_source);
        if (trial_ || (granted && *granted == clamp_quality(env_.config.playback.quality, avail))) {
            player_.cancel_swap();
            stream_task_ = {};
            return;
        }
        player_.cancel_swap();
        stream_task_ = load_track(*cur, true);
        stream_task_.await_suspend({}).resume();
    }

    void Playback::set_track_quality(Quality quality) {
        const Track *cur = current();
        const Source eff_source = fallback_source_ ? fallback_source_->source : (cur ? cur->source : Source::local);
        if (!cur || cur->source == Source::local || cur->cloud || eff_source == Source::local) {
            if (!cur) {
                stream_spec_ = {};
                available_qualities_ = 0;
            }
            return;
        }
        if (same_track_key(prefetch_.key, *cur) && prefetch_.quality != quality) {
            invalidate_gapless();
            prefetch_ = {};
        }
        if (active_index() < 0) {
            save_track_quality(*cur, quality);
            stream_task_ = {};
            stream_spec_ = {};
            available_qualities_ = 0;
            publish();
            env_.redraw();
            return;
        }
        if (fetching_) {
            const bool was_playing = want_play_;
            const double file_pos = position();
            const double song_pos = pending_song_seek_ ? *pending_song_seek_ : (timeline().duration() > 0 ? timeline().to_song(file_pos) : clip_start_ + file_pos);
            start(song_pos, was_playing, skip_direction_, true, quality);
            return;
        }
        const auto granted = parse_quality_level(stream_spec_.level);
        if (!trial_ && granted && *granted == quality) {
            save_track_quality(*cur, quality);
            player_.cancel_swap();
            stream_task_ = {};
            publish();
            env_.redraw();
            return;
        }
        player_.cancel_swap();
        stream_task_ = load_track(*cur, true, quality);
        stream_task_.await_suspend({}).resume();
    }

    float Playback::track_speed(const Track &track) const {
        if (env_.store) {
            if (const auto s = env_.store->track_speed(track)) {
                return audio::clamp_speed(*s);
            }
        }
        return 1.f;
    }

    void Playback::set_speed(float speed) {
        const float clamped = audio::clamp_speed(speed);
        if (const Track *cur = current(); cur && env_.store) {
            env_.store->set_track_speed(*cur, clamped);
        }
        if (std::abs(clamped - player_.speed()) < 1e-4f) {
            return;
        }
        player_.set_speed(clamped);
        invalidate_gapless();
        schedule_prefetch();
        publish();
        env_.redraw();
    }

    void Playback::preview_eq(const audio::EqSettings &eq) {
        player_.set_eq(eq);
    }

    float Playback::crossfade_for(int next_i) const {
        const int cf = std::clamp(env_.config.playback.crossfade, 0, 12);
        if (cf <= 0 || !current() || next_i < 0 || next_i >= static_cast<int>(queue_.size())) {
            return 0.f;
        }
        const Track &cur = *current();
        const Track &next = queue_[static_cast<size_t>(next_i)];
        // Preserve true gapless transitions for consecutive tracks of the same album.
        const bool same_album = mode_ != Mode::shuffle && next_i == current_ + 1 && !cur.album_id.empty() && cur.source == next.source && cur.instance == next.instance &&
                                cur.album_id == next.album_id;
        return same_album ? 0.f : static_cast<float>(cf);
    }

    void Playback::forget(SourceKey source) {
        const std::string sid = source.id();
        ++source_gen_[sid];
        const bool matches = (current() && current()->source == source.source && current()->instance == source.instance) || (fallback_source_ && *fallback_source_ == source);
        if (matches) {
            ++queue_gen_;
            stream_task_ = {};
            available_qualities_ = 0;
            if (fetching_) {
                halt();
                touch();
            } else {
                env_.redraw();
            }
        }
        if (prefetch_.source == source) {
            invalidate_gapless();
            prefetch_ = {};
        }
        env_.loop.cancel(prefetch_timer_);
        prefetch_timer_ = 0;
        if (radio_source_ == source) {
            radio_ = false;
        }
        if (listen_ && listen_->source == source.source && listen_->instance == source.instance) {
            listen_.reset();
        }
    }

    uint64_t Playback::random() {
        uint64_t z = (rng_ += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }

    bool Playback::playing() const {
        const auto s = player_.state();
        return want_play_ && (fetching_ || s == State::loading || s == State::playing);
    }

    bool Playback::waiting() const {
        return want_play_ && (fetching_ || player_.state() == State::loading || player_.buffering());
    }

    void Playback::apply_volume() {
        player_.set_volume(silent_ || muted_ ? 0.f : volume_);
        publish();
    }

    float Playback::gain_for(float track_gain, float track_peak) const {
        if (!env_.config.playback.normalize) {
            return 1.f;
        }
        const float linear = std::pow(10.f, track_gain / 20.f);
        return track_peak > 0.f ? std::min(linear, 1.f / track_peak) : linear;
    }

    float Playback::applied_gain() const {
        return gain_for(track_gain_, track_peak_);
    }

    double Playback::sleep_remaining() const {
        if (sleep_mode_ != SleepMode::timed) {
            return 0.0;
        }
        const auto now = Clock::now();
        if (sleep_until_ <= now) {
            return 0.0;
        }
        return std::chrono::duration<double>(sleep_until_ - now).count();
    }

    int Playback::sleep_remaining_seconds() const {
        if (sleep_mode_ != SleepMode::timed) {
            return 0;
        }
        const auto now = Clock::now();
        if (sleep_until_ <= now) {
            return 0;
        }
        return static_cast<int>(std::chrono::ceil<std::chrono::seconds>(sleep_until_ - now).count());
    }

    void Playback::set_sleep_timer(std::chrono::seconds duration) {
        if (duration.count() <= 0) {
            cancel_sleep_timer();
            return;
        }
        env_.loop.cancel(sleep_timer_);
        sleep_mode_ = SleepMode::timed;
        sleep_until_ = Clock::now() + duration;
        sleep_timer_ = env_.loop.after(duration, [this] {
            sleep_timer_ = 0;
            sleep_mode_ = SleepMode::off;
            if (playing()) {
                want_play_ = false;
                player_.pause();
                env_.notify_keyed("sleep", std::string(lyren::tr("Sleep timer paused playback")), "clock");
            }
            touch();
            env_.redraw();
        });
        env_.redraw();
    }

    void Playback::set_sleep_after_track() {
        env_.loop.cancel(sleep_timer_);
        sleep_timer_ = 0;
        sleep_mode_ = SleepMode::after_track;
        invalidate_gapless();
        env_.redraw();
    }

    void Playback::cancel_sleep_timer() {
        env_.loop.cancel(sleep_timer_);
        sleep_timer_ = 0;
        if (sleep_mode_ != SleepMode::off) {
            sleep_mode_ = SleepMode::off;
            schedule_prefetch();
            env_.redraw();
        }
    }

    void Playback::apply_gain() {
        // The track gain is in dB; peak caps it when present, and Output clamps samples above 0 dBFS.
        const float g = applied_gain();
        log::debug("loudness: {:+.2f} dB, peak {:.3f}: x{:.3f}", track_gain_, track_peak_, g);
        player_.set_gain(g);
    }

    void Playback::set_volume(float v) {
        volume_ = std::clamp(v, 0.f, 1.f), muted_ = false;
        apply_volume();
        if (on_change) {
            on_change();
        }
    }

    void Playback::toggle_mute() {
        muted_ = !muted_;
        apply_volume();
        if (on_change) {
            on_change();
        }
    }

    void Playback::touch() {
        publish();
        if (on_change) {
            on_change();
        }
    }

    void Playback::set_current(int i, bool replacing_queue, int dir) {
        if (i == current_ && !replacing_queue) {
            return;
        }
        previous_ = current() ? *current() : Track{};
        changed_at_ = env_.now();
        switch_dir_ = dir < 0 ? -1 : 1;
        current_ = i;
    }

    void Playback::reset_shuffle(bool clear_failures) {
        shuffle_history_.clear();
        shuffle_next_ = -1;
        failed_.clear();
        if (clear_failures) {
            failures_ = 0;
        }
    }

    void Playback::advance_shuffle() {
        if (current_ >= 0 && !std::ranges::contains(failed_, current_)) {
            if (shuffle_history_.size() >= 512) {
                shuffle_history_.erase(shuffle_history_.begin(), shuffle_history_.begin() + 256);
            }
            shuffle_history_.push_back(current_);
        }
        shuffle_next_ = -1;
    }

    void Playback::stop_skip_run(std::string_view reason) {
        if (failures_) {
            auto message = failures_ == 1 ? std::string(lyren::tr("Playback stopped")) : lyren::trf("Playback stopped after {} unavailable songs", failures_);
            if (!reason.empty()) {
                message += ": ";
                message += lyren::tr(reason);
            }
            env_.notify(std::move(message), "circle-alert", true);
        }
        lyrics_loading_ = false;
        stop();
    }

    void Playback::replace(std::vector<Track> list, int i, bool clear_failures) {
        ++queue_gen_;
        ++queue_version_;
        set_current(i, true);
        queue_ = std::move(list);
        reset_shuffle(clear_failures);
        start();
    }

    void Playback::play(std::vector<Track> list, int i) {
        if (i < 0 || i >= static_cast<int>(list.size())) {
            return;
        }
        radio_ = false;
        replace(std::move(list), i);
    }

    void Playback::play_all(std::vector<Track> list, bool shuffled) {
        if (list.empty()) {
            return;
        }
        if (shuffled) {
            set_mode(Mode::shuffle);
        } else if (mode_ == Mode::shuffle) {
            set_mode(Mode::list);
        }
        const int start = shuffled ? static_cast<int>(random() % list.size()) : 0;
        play(std::move(list), start);
    }

    void Playback::play_radio(SourceKey source, const std::vector<Track> &songs, int i) {
        if (i < 0 || i >= static_cast<int>(songs.size())) {
            return;
        }
        radio_ = true, radio_source_ = std::move(source);
        replace(songs, i);
    }

    void Playback::jump(int i) {
        if (i < 0 || i >= static_cast<int>(queue_.size())) {
            return;
        }
        ++queue_gen_;
        radio_ = false;
        set_current(i, false, i < current_ ? -1 : 1);
        shuffle_next_ = -1;
        failures_ = 0;
        failed_.clear();
        start();
    }

    void Playback::play_now(Track track) {
        ++queue_gen_;
        if (is_current(track)) {
            if (!playing()) {
                toggle();
            }
            return;
        }
        const int at = current_ < 0 ? 0 : current_ + 1;
        queue_.insert(queue_.begin() + at, std::move(track));
        ++queue_version_;
        reset_shuffle();
        radio_ = false;
        set_current(at);
        start();
    }

    void Playback::insert_tracks(std::span<Track> tracks, bool next) {
        if (tracks.empty()) {
            return;
        }
        ++queue_gen_;
        radio_ = false;
        reset_shuffle(false);
        const bool start_queue = !current();
        const auto at = next ? queue_.begin() + (current_ + 1) : queue_.end();
        queue_.insert_range(at, std::views::as_rvalue(tracks));
        ++queue_version_;
        if (start_queue) {
            set_current(0);
            drop_lyrics();
            halt();
            start_lyrics(*current());
        } else {
            if (next && mode_ == Mode::shuffle) {
                shuffle_next_ = current_ + 1;
            }
            invalidate_gapless();
            schedule_prefetch();
        }
        touch();
    }

    void Playback::play_next(Track track) {
        insert_tracks({&track, 1}, true);
    }

    void Playback::play_next(std::vector<Track> tracks) {
        insert_tracks(tracks, true);
    }

    void Playback::enqueue(Track track) {
        insert_tracks({&track, 1}, false);
    }

    void Playback::enqueue(std::vector<Track> tracks) {
        insert_tracks(tracks, false);
    }

    void Playback::move(int from, int to) {
        const int n = static_cast<int>(queue_.size());
        if (from < 0 || from >= n || to < 0 || to >= n || from == to) {
            return;
        }
        ++queue_gen_;
        auto first = queue_.begin();
        if (from < to) {
            std::rotate(first + from, first + from + 1, first + to + 1);
        } else {
            std::rotate(first + to, first + from, first + from + 1);
        }
        ++queue_version_;
        auto remap = [from, to](int idx) {
            if (idx == from) {
                return to;
            }
            if (from < to && idx > from && idx <= to) {
                return idx - 1;
            }
            if (to < from && idx >= to && idx < from) {
                return idx + 1;
            }
            return idx;
        };
        if (current_ >= 0) {
            current_ = remap(current_);
        }
        if (shuffle_next_ >= 0) {
            shuffle_next_ = remap(shuffle_next_);
        }
        for (int &idx : shuffle_history_) {
            idx = remap(idx);
        }
        for (int &idx : failed_) {
            idx = remap(idx);
        }
        invalidate_gapless();
        schedule_prefetch();
        touch();
        env_.redraw();
    }

    Playback::Snapshot Playback::keep_only_current() {
        if (!current() || queue_.size() <= 1) {
            return {};
        }
        auto snap = queue_state();
        snap.queue = std::exchange(queue_, std::vector<Track>(1, *current()));
        ++queue_gen_;
        ++queue_version_;
        current_ = 0;
        radio_ = false;
        reset_shuffle(false);
        invalidate_gapless();
        schedule_prefetch();
        touch();
        env_.redraw();
        return snap;
    }

    Playback::Snapshot Playback::queue_state() const {
        const auto state = player_.state();
        const double pos = !fetching_ && (state == State::playing || state == State::paused) ? player_.position() : resume_at_ > 0 ? resume_at_ : last_pos_;
        return {.current = current_, .position = pos, .playing = playing(), .radio = radio_, .radio_source = radio_source_, .play_gen = play_gen_};
    }

    void Playback::restore(Snapshot snap) {
        if (snap.queue.empty()) {
            return;
        }
        ++queue_gen_;
        ++queue_version_;
        bool preserve;
        if (snap.removed >= 0) {
            // Undo just this edit. Keep later additions and a song the user has since switched to.
            const int at = std::min(snap.removed, static_cast<int>(queue_.size()));
            queue_.insert(queue_.begin() + at, std::move(snap.queue.front()));
            if (current_ >= at) {
                ++current_;
            }
            preserve = current() && (snap.current != snap.removed || snap.play_gen != play_gen_);
            if (!preserve) {
                set_current(at, true);
            }
        } else {
            preserve = snap.current >= 0 && current() && snap.play_gen == play_gen_ && same(*current(), snap.queue[static_cast<size_t>(snap.current)]);
            if (preserve) {
                current_ = snap.current;
            } else {
                set_current(snap.current, true);
            }
            queue_ = std::move(snap.queue);
        }
        if (snap.removed < 0 || !preserve) {
            radio_ = snap.radio;
            radio_source_ = snap.radio_source;
        }
        reset_shuffle(!preserve);
        if (preserve) {
            invalidate_gapless();
            schedule_prefetch();
            touch();
        } else if (current() && snap.playing) {
            start(snap.position, true);
        } else {
            drop_lyrics();
            halt(current() ? snap.position : 0);
            if (current()) {
                start_lyrics(*current());
            } else if (on_lyrics) {
                on_lyrics();
            }
            touch();
        }
        env_.redraw();
    }

    Playback::Snapshot Playback::remove(int i) {
        if (i < 0 || i >= static_cast<int>(queue_.size())) {
            return {};
        }
        ++queue_gen_;
        auto snap = i == current_ ? queue_state() : Snapshot{};
        snap.removed = i;
        if (i == current_) {
            previous_ = *current();
            changed_at_ = env_.now();
        }
        snap.queue.push_back(std::move(queue_[static_cast<size_t>(i)]));
        queue_.erase(queue_.begin() + i);
        ++queue_version_;
        reset_shuffle(false);
        if (i < current_) {
            --current_;
            invalidate_gapless();
            schedule_prefetch();
        } else if (i == current_) {
            // The playing song goes: carry on with the one after it.
            current_ = queue_.empty() ? -1 : std::min(current_, static_cast<int>(queue_.size()) - 1);
            if (queue_.empty()) {
                radio_ = false;
            }
            if (current() && snap.playing) {
                start();
            } else {
                drop_lyrics();
                halt();
                if (current()) {
                    start_lyrics(*current());
                } else if (on_lyrics) {
                    on_lyrics();
                }
            }
        } else {
            invalidate_gapless();
            schedule_prefetch();
        }
        snap.play_gen = play_gen_;
        touch();
        return snap;
    }

    Playback::Snapshot Playback::clear() {
        ++queue_gen_;
        if (queue_.empty()) {
            return {};
        }
        auto snap = queue_state();
        set_current(-1, true);
        snap.queue = std::exchange(queue_, {});
        ++queue_version_;
        radio_ = false;
        reset_shuffle();
        drop_lyrics();
        halt();
        if (on_lyrics) {
            on_lyrics();
        }
        touch();
        return snap;
    }

    Task<void> Playback::heartbeat(Track seed, std::string liked_playlist) {
        const uint64_t qgen = ++queue_gen_, generation = play_gen_;
        const uint64_t sgen = source_gen_[source_id(seed.source, seed.instance)];
        auto r = co_await env_.provider(seed).features.heartbeat(seed.id, std::move(liked_playlist));
        if (qgen != queue_gen_ || generation != play_gen_ || sgen != source_gen_[source_id(seed.source, seed.instance)]) {
            co_return;
        }
        if (!r) {
            co_return env_.notify(lyren::trf("Could not start Heartbeat mode: {}", r.error()), "triangle-alert", true);
        }
        std::vector<Track> list = std::move(*r);
        std::erase_if(list, [&](const Track &x) {
            return same(x, seed);
        });
        list.insert(list.begin(), std::move(seed));
        play_all(std::move(list), false);
        env_.notify(std::string(lyren::tr("Heartbeat mode mixes your favorites with similar songs")), "heart-pulse");
    }

    void Playback::toggle() {
        if (!current()) {
            return;
        }
        const auto s = player_.state();
        if (s == State::idle && !fetching_) {
            start(std::exchange(resume_at_, 0));
        } else if (s == State::failed) {
            start(last_pos_);
        } else if (playing()) {
            want_play_ = false;
            player_.pause();
            touch();
        } else {
            want_play_ = true;
            player_.play();
        }
    }

    void Playback::halt(double resume_at) {
        ++play_gen_;
        stream_task_ = {};
        invalidate_gapless();
        env_.loop.cancel(std::exchange(prefetch_timer_, 0));
        want_play_ = fetching_ = false;
        pending_song_seek_.reset();
        pending_trial_start_.reset();
        resume_at_ = last_pos_ = resume_at;
        trial_ = false, clip_start_ = 0, highlight_from_ = highlight_to_ = 0;
        stream_spec_ = {};
        available_qualities_ = 0;
        fallback_source_.reset();
        stop_player();
        player_.set_speed(current() ? track_speed(*current()) : 1.f);
    }

    void Playback::stop() {
        ++queue_gen_;
        radio_ = false;
        failures_ = 0;
        failed_.clear();
        if (!current()) {
            return;
        }
        halt();
        touch();
    }

    void Playback::stop_player() {
        levels_.reset();
        player_.stop();
        report_listen(false);
    }

    void Playback::flush_local_listen() {
        if (!local_listen_) {
            return;
        }
        const int seconds = static_cast<int>(player_.played_seconds() - local_listen_started_);
        if (env_.store && seconds >= 15) {
            env_.store->record_listen(*local_listen_, seconds, false);
        }
        local_listen_.reset();
    }

    const audio::Follower &Playback::levels(double now) {
        if (levels_at_ >= 0.0 && now <= levels_at_ && levels_at_ - now < 1.0) {
            return levels_;
        }
        const float dt = levels_at_ >= 0.0 && now > levels_at_ ? static_cast<float>(now - levels_at_) : 0.033f;
        levels_at_ = now;
        const bool sounding = playing() && !player_.buffering();
        if (!sounding && (!levels_.moving() || dt >= 1.f)) {
            levels_.reset();
            return levels_;
        }
        levels_.follow(sounding ? player_.levels() : audio::Levels{}, dt);
        return levels_;
    }

    // A listen counts once it played 30 s, or to the end; the server adds up every report, so each listen is sent once.
    // Local cross-platform stats record any real non-trial listen (>= 15 s or completed >= 5 s), regardless of sign-in.
    void Playback::report_listen(bool ended) {
        const double played = player_.played_seconds();
        if (listen_) {
            const int seconds = static_cast<int>(played - listen_started_);
            auto &provider = env_.provider(*listen_);
            if (provider.logged_in() && provider.features.reporting.play && (seconds >= 30 || (ended && seconds > 0))) {
                Track track = *listen_;
                const bool notify_cloud = !provider.features.reporting.start && bool(provider.features.recent_plays);
                spawn([](Playback *self, Track track, int secs, bool notify_cloud) -> Task<void> {
                    if (notify_cloud && self->on_cloud_play) {
                        self->on_cloud_play(track, false);
                    }
                    co_await self->env_.provider(track).features.reporting.play(track.id, track.album_id, secs);
                    if (notify_cloud && self->on_cloud_play) {
                        self->on_cloud_play(track, true);
                    }
                }(this, std::move(track), seconds, notify_cloud));
            }
            listen_.reset();
        }
        if (local_listen_) {
            const int seconds = static_cast<int>(played - local_listen_started_);
            if (env_.store && (seconds >= 15 || (ended && seconds >= 5))) {
                env_.store->record_listen(*local_listen_, seconds, ended);
            }
            local_listen_.reset();
        }
    }

    void Playback::seek_file(double at) {
        invalidate_gapless();
        const auto state = player_.state();
        if (state == State::idle || state == State::failed) {
            resume_at_ = last_pos_ = at;
            const double song_at = timeline().to_song(at);
            if (mpris_) {
                mpris_->seeked(song_at);
            }
            if (on_seeked) {
                on_seeked(song_at);
            }
        } else {
            player_.seek(at);
            if (state == State::loading) {
                last_pos_ = at;
            }
        }
        schedule_prefetch();
        touch();
        env_.redraw();
    }

    void Playback::seek(double song_seconds) {
        if (fetching_) {
            // The file's own timeline is not known yet; the request waits for the stream.
            pending_song_seek_ = std::clamp(song_seconds, 0.0, timeline().duration());
            last_pos_ = timeline().to_file(*pending_song_seek_);
            touch();
            env_.redraw();
        } else {
            seek_file(timeline().to_file(song_seconds));
        }
    }

    bool Playback::seek_chorus() {
        if (!current() || highlight_to_ <= highlight_from_) {
            return false;
        }
        seek(highlight_from_);
        return true;
    }

    void Playback::set_mode(Mode mode) {
        if (mode_ == mode) {
            return;
        }
        mode_ = mode;
        reset_shuffle(false);
        invalidate_gapless();
        schedule_prefetch();
        touch();
    }

    double Playback::position() {
        if (fetching_) {
            return last_pos_;
        }
        const auto state = player_.state();
        if (state == State::playing || state == State::paused) {
            // Remembered for when the stream fails and has to be picked up again from here.
            last_pos_ = player_.position();
            return last_pos_;
        }
        return state == State::idle ? resume_at_ : last_pos_;
    }

    const LyricLine *Playback::line_at(const Track &track, double song_seconds) const {
        if (!same_track_key(lyrics_id_, track)) {
            return nullptr;
        }
        const int at = lyric_at(lyrics_, song_seconds + lyric_offset_seconds());
        return at >= 0 ? &lyrics_[static_cast<size_t>(at)] : nullptr;
    }

    void Playback::adjust_lyric_offset(int delta_ms) {
        const Track *cur = current();
        if (!cur) {
            return;
        }
        lyric_offset_ms_ = std::clamp(lyric_offset_ms_ + delta_ms, -60000, 60000);
        if (env_.store) {
            env_.store->set_lyric_offset(*cur, lyric_offset_ms_);
        }
        env_.notify_keyed("lyric-offset", lyric_offset_ms_ == 0 ? std::string(lyren::tr("Lyric timing reset")) : lyren::trf("Lyric timing {:+.1f}s", lyric_offset_ms_ / 1000.0),
                          "clock");
        if (on_lyrics) {
            on_lyrics();
        }
        env_.redraw();
    }

    void Playback::reset_lyric_offset() {
        const Track *cur = current();
        if (!cur || lyric_offset_ms_ == 0) {
            return;
        }
        lyric_offset_ms_ = 0;
        if (env_.store) {
            env_.store->set_lyric_offset(*cur, 0);
        }
        env_.notify_keyed("lyric-offset", std::string(lyren::tr("Lyric timing reset")), "clock");
        if (on_lyrics) {
            on_lyrics();
        }
        env_.redraw();
    }

    void Playback::apply_lyric_candidate(const Track &candidate, std::vector<LyricLine> lines) {
        const Track *cur = current();
        if (!cur) {
            return;
        }
        if (same(candidate, *cur)) {
            lyric_cand_source_.clear();
            lyric_cand_track_.clear();
            if (env_.store) {
                env_.store->set_lyric_candidate(*cur, {}, {});
            }
            if (!lines.empty()) {
                env_.loop.cancel(std::exchange(lyrics_reveal_timer_, 0));
                lyrics_task_ = {};
                lyrics_id_ = key(*cur);
                has_translation_ = lyren::has_translation(lines);
                has_romanization_ = lyren::has_romanization(lines);
                lyrics_ = std::move(lines);
                lyrics_loading_ = false;
                lyrics_since_ = env_.now();
                ++lyrics_serial_;
                if (on_lyrics) {
                    on_lyrics();
                }
                env_.redraw();
            } else {
                start_lyrics(*cur);
            }
            return;
        }
        lyric_cand_source_ = source_id(candidate.source, candidate.instance);
        lyric_cand_track_ = candidate.id;
        if (env_.store) {
            env_.store->set_lyric_candidate(*cur, lyric_cand_source_, lyric_cand_track_);
        }
        env_.loop.cancel(std::exchange(lyrics_reveal_timer_, 0));
        lyrics_task_ = {};
        lyrics_id_ = key(*cur);
        has_translation_ = lyren::has_translation(lines);
        has_romanization_ = lyren::has_romanization(lines);
        lyrics_ = std::move(lines);
        lyrics_loading_ = false;
        lyrics_since_ = env_.now();
        ++lyrics_serial_;
        if (on_lyrics) {
            on_lyrics();
        }
        env_.redraw();
    }

    void Playback::reset_lyric_candidate() {
        const Track *cur = current();
        if (!cur) {
            return;
        }
        lyric_cand_source_.clear();
        lyric_cand_track_.clear();
        if (env_.store) {
            env_.store->set_lyric_candidate(*cur, {}, {});
        }
        drop_lyrics();
        start_lyrics(*cur);
        env_.redraw();
    }

    void Playback::publish() {
        if (on_publish) {
            on_publish();
        }
        if (!mpris_) {
            return;
        }
        MprisState s{.volume = volume(), .rate = player_.speed(), .loop_one = mode_ == Mode::one, .shuffle = mode_ == Mode::shuffle};
        if (const Track *t = current()) {
            using S = MprisState::Status;
            const auto state = player_.state();
            s.status = playing() ? S::playing : state == State::idle && !fetching_ && resume_at_ == 0 ? S::stopped : S::paused;
            // MPRIS SetPosition identifies an opaque track, including the server when two instances use the same ID.
            s.track = with_key(*t, [](std::string_view id) {
                return std::format("/lyren/track/t{:x}", StringHash{}(id));
            });
            s.title = t->title;
            s.artist = t->artist;
            for_each_track_artist(*t, [&](std::string_view, std::string_view name) {
                if (!name.empty()) {
                    s.artists.emplace_back(name);
                }
            });
            s.album = t->album;
            if (t->cover.starts_with("subsonic://")) {
                const auto dir = paths::cache_dir() / "covers";
                for (int px : {480, 240, 150}) {
                    const auto path = dir / crypto::md5_hex(std::format("{}?px={}", t->cover, px));
                    std::error_code ec;
                    if (std::filesystem::exists(path, ec)) {
                        s.art = paths::file_uri(path);
                        break;
                    }
                }
            } else {
                s.art = cover_url(t->cover, 512);
            }
            s.url = t->source == Source::local ? paths::file_uri(t->id) : share_url(*t);
            s.length = timeline().duration();
            s.can_play = true;
            s.can_next = queue_.size() > 1 || radio_;
            s.can_prev = queue_.size() > 1 && !(radio_ && current_ <= 0);
            s.can_seek = !fetching_ && (state == State::playing || state == State::paused) && s.length > 0;
        }
        mpris_->update(s);
    }

    int Playback::next_index() {
        const int n = static_cast<int>(queue_.size());
        if (!n) {
            return -1;
        }
        if (mode_ != Mode::shuffle) {
            return (current_ + 1) % n;
        }
        if (shuffle_next_ >= 0 && shuffle_next_ < n && (n == 1 || shuffle_next_ != current_) && !std::ranges::contains(failed_, shuffle_next_)) {
            return shuffle_next_;
        }
        // Draw a rank among playable songs and skip the holes. Only the short failure run and the current song can be excluded.
        std::inplace_vector<int, max_failures + 1> excluded(std::from_range, failed_);
        if (n > 1 && current_ >= 0 && !std::ranges::contains(excluded, current_)) {
            excluded.push_back(current_);
        }
        const int available = n - static_cast<int>(excluded.size());
        if (available <= 0) {
            return shuffle_next_ = -1;
        }
        std::ranges::sort(excluded);
        int next = static_cast<int>(random() % static_cast<uint64_t>(available));
        for (int i : excluded) {
            if (i > next) {
                break;
            }
            ++next;
        }
        return shuffle_next_ = next;
    }

    const Track *Playback::peek_next() {
        const int n = static_cast<int>(queue_.size());
        if (n <= 1 || current_ < 0) {
            return nullptr;
        }
        if (radio_) {
            return current_ + 1 < n ? &queue_[static_cast<size_t>(current_ + 1)] : nullptr;
        }
        const int i = next_index();
        return i >= 0 && i != current_ ? &queue_[static_cast<size_t>(i)] : nullptr;
    }

    const Track *Playback::peek_previous() const {
        const int n = static_cast<int>(queue_.size());
        if (n <= 1 || current_ < 0 || (radio_ && current_ <= 0)) {
            return nullptr;
        }
        if (mode_ == Mode::shuffle) {
            for (int prev : shuffle_history_ | std::views::reverse) {
                if (prev >= 0 && prev < n && prev != current_) {
                    return &queue_[static_cast<size_t>(prev)];
                }
            }
        }
        return &queue_[static_cast<size_t>((current_ - 1 + n) % n)];
    }

    void Playback::skip(int delta) {
        step(delta, false);
    }

    void Playback::step(int delta, bool automatic) {
        if (!automatic) {
            failures_ = 0;
            failed_.clear();
        }
        if (radio_) {
            if (on_radio_skip) {
                on_radio_skip(radio_source_, delta);
            }
            return;
        }
        if (queue_.empty()) {
            return;
        }
        const int n = static_cast<int>(queue_.size());
        auto next_linear = [&] {
            for (int tries = 1; tries <= n; ++tries) {
                const int cand = ((current_ + delta * tries) % n + n) % n;
                if (!std::ranges::contains(failed_, cand)) {
                    return cand;
                }
            }
            return -1;
        };
        int i = -1;
        if (mode_ == Mode::shuffle && delta > 0) {
            i = next_index();
            if (i < 0) {
                return stop_skip_run();
            }
            advance_shuffle();
        } else if (mode_ == Mode::shuffle && delta < 0) {
            while (!shuffle_history_.empty()) {
                const int prev = shuffle_history_.back();
                shuffle_history_.pop_back();
                if (prev >= 0 && prev < n && prev != current_ && !std::ranges::contains(failed_, prev)) {
                    i = prev;
                    break;
                }
            }
            if (i < 0) {
                i = next_linear();
            }
            if (i < 0) {
                return stop_skip_run();
            }
        } else {
            i = next_linear();
            if (i < 0) {
                return stop_skip_run();
            }
        }
        set_current(i, false, delta);
        start(0, automatic ? want_play_ || player_.state() == State::ended : true, delta);
    }

    void Playback::drop_lyrics() {
        env_.loop.cancel(std::exchange(lyrics_reveal_timer_, 0));
        lyrics_task_ = {};
        lyrics_id_ = current() ? key(*current()) : std::string();
        if (const Track *cur = current(); cur && env_.store) {
            auto pref = env_.store->lyric_pref(*cur);
            lyric_offset_ms_ = pref.offset_ms;
            lyric_cand_source_ = std::move(pref.cand_source_id);
            lyric_cand_track_ = std::move(pref.cand_track_id);
        } else {
            lyric_offset_ms_ = 0;
            lyric_cand_source_.clear();
            lyric_cand_track_.clear();
        }
        lyrics_.clear();
        has_translation_ = has_romanization_ = false;
        lyrics_loading_ = current() != nullptr;
        ++lyrics_serial_;
    }

    void Playback::ensure_lyrics() {
        if (current() && lyrics_id_.empty()) {
            start_lyrics(*current());
        }
    }

    void Playback::start_lyrics(Track t) {
        env_.loop.cancel(std::exchange(lyrics_reveal_timer_, 0));
        lyrics_task_ = load_lyrics(std::move(t));
        lyrics_task_.await_suspend({}).resume();
    }

    void Playback::start(double at, bool play, int direction, bool song_position, std::optional<Quality> quality_req) {
        if (!current()) {
            return;
        }
        ++play_gen_;
        stream_task_ = {};
        skip_direction_ = direction;
        retried_ = counted_ = false;
        want_play_ = play;
        fetching_ = true;
        if (song_position) {
            pending_song_seek_ = at;
            pending_trial_start_ = trial_ ? std::optional{clip_start_} : pending_trial_start_;
        } else {
            pending_song_seek_.reset();
            pending_trial_start_.reset();
        }
        // The old stream's window no longer applies until the new one arrives.
        trial_ = false, clip_start_ = 0, highlight_from_ = highlight_to_ = 0;
        stream_spec_ = {};
        available_qualities_ = 0;
        fallback_source_.reset();
        last_pos_ = at;
        resume_at_ = 0;
        if (!same_track_key(prefetch_.key, *current())) {
            invalidate_gapless();
            prefetch_ = {};
        } else if (prefetch_.gapless_queued) {
            invalidate_gapless();
        }
        const bool dropped_lyrics = !same_track_key(lyrics_id_, *current());
        if (dropped_lyrics) {
            drop_lyrics();
        }
        stop_player();
        player_.set_speed(track_speed(*current()));
        if (dropped_lyrics && on_lyrics) {
            on_lyrics();
        }
        stream_task_ = load_track(*current(), false, quality_req);
        stream_task_.await_suspend({}).resume();
        touch();
    }

    std::shared_ptr<audio::Spool> Playback::open_stream_spool(const Track &t, const Stream &s, bool pin) {
        if (s.url.starts_with("file://")) {
            return audio::Spool::file(paths::expand_user_path(s.url).string());
        }
        auto cache_key = silent_ ? std::string{} : Pins::stream_cache_key(t, s);
        std::move_only_function<void(bool)> on_cached;
        if (pin && pins_ && !cache_key.empty() && !s.trial && !s.decrypt_key) {
            on_cached = pins_->on_stream_download(t, cache_key);
        }
        return audio::Spool::url(env_.http, s.url, std::move(cache_key), std::move(on_cached));
    }

    Task<void> Playback::load_track(Track t, bool seamless, std::optional<Quality> requested) {
        const uint64_t gen = play_gen_;
        const std::string sid = source_id(t.source, t.instance);
        const uint64_t sgen = source_gen_[sid];
        const Quality quality = requested.value_or(track_quality(t));
        auto stale = [&] {
            return gen != play_gen_ || sgen != source_gen_[sid] || !current() || !same(*current(), t) || (seamless && active_index() < 0);
        };
        std::shared_ptr<audio::Spool> spool;
        Stream s;
        std::optional<SourceKey> fb_source;
        Track stream_track = t;
        bool pin_stream = true;
        if (!seamless && prefetch_.spool && same_track_key(prefetch_.key, t) && prefetch_.source_gen == sgen && prefetch_.signed_in == env_.signed_in(t.source, t.instance) &&
            prefetch_.quality == quality && !(prefetch_.stream.trial && skip_trials())) {
            s = std::move(prefetch_.stream);
            spool = !prefetch_.spool->closed() ? std::move(prefetch_.spool) : open_stream_spool(t, s);
            prefetch_ = {};
        } else {
            if (!seamless) {
                prefetch_ = {};
            }
            Result<Stream> r;
            if (t.source == Source::local) {
                r = env_.local ? co_await env_.local->stream(t) : Result<Stream>{std::unexpected("Local audio file not found")};
            } else {
                r = co_await env_.provider(t).stream(t, quality);
            }
            if (stale()) {
                co_return;
            }
            if (!r || (r->trial && skip_trials())) {
                if (!seamless && pins_) {
                    if (auto hash = pins_->cached_hash(t)) {
                        spool = audio::Spool::cached_file(*hash);
                    }
                }
                if (!spool && env_.config.playback.auto_fallback) {
                    auto fallback = co_await find_fallback_stream(env_, t, quality, skip_trials());
                    if (stale()) {
                        co_return;
                    }
                    if (fallback) {
                        fb_source = SourceKey{fallback->track.source, fallback->track.instance};
                        s = std::move(fallback->stream);
                        stream_track = std::move(fallback->track);
                        pin_stream = false;
                        if (!seamless) {
                            spool = open_stream_spool(stream_track, s, false);
                            env_.notify(lyren::trf("Playing from {}", lyren::tr(env_.source_short_name(*fb_source))), "arrow-left-right");
                        }
                    }
                }
                if (!spool && !fb_source) {
                    const std::string_view err = r ? std::string_view{"Only a preview is available"} : std::string_view{r.error()};
                    if (seamless) {
                        env_.notify_keyed("quality", lyren::trf("Could not switch audio quality: {}", lyren::tr(err)), "triangle-alert", true);
                        co_return env_.redraw();
                    }
                    // Skipping can start another load synchronously. Retire this frame once it has returned.
                    env_.loop.defer([finished = std::move(stream_task_)] {});
                    fetching_ = false;
                    failed_.push_back(current_);
                    ++failures_;
                    if (failures_ >= max_failures || (!radio_ && failed_.size() == queue_.size())) {
                        stop_skip_run(err);
                    } else {
                        if (failures_ == 1) {
                            env_.notify(r ? lyren::trf("Skipped {}: preview only", t.title) : std::format("{}: {}", t.title, lyren::tr(r.error())), "circle-alert", !r);
                        }
                        step(skip_direction_, true);
                    }
                    co_return env_.redraw();
                }
            } else {
                s = std::move(*r);
                if (!seamless) {
                    spool = open_stream_spool(t, s);
                }
            }
        }
        const Source eff_source = fb_source ? fb_source->source : t.source;
        const auto granted = parse_quality_level(s.level);
        if (seamless) {
            const bool same_stream = s.trial == trial_ && s.trial_start == clip_start_ && fb_source == fallback_source_ &&
                                     ((!s.level.empty() && s.level == stream_spec_.level) || (granted && granted == parse_quality_level(stream_spec_.level)));
            if (same_stream) {
                update_available_qualities(eff_source, s, quality, !trial_ && fb_source == fallback_source_);
                if (requested) {
                    if (!s.trial) {
                        save_track_quality(t, *requested, granted);
                    }
                    notify_quality_feedback(eff_source, *requested, false);
                }
                co_return env_.redraw();
            }
            const bool can_hot_swap = (player_.state() == State::playing || player_.state() == State::paused) && !(s.trial && (!trial_ || clip_start_ != s.trial_start));
            if (can_hot_swap) {
                const double offset_delta = clip_start_ - s.trial_start;
                const double lead = player_.state() == State::playing ? 0.5 : 0.0;
                const double preseek_at = std::max(0.0, position() + offset_delta + lead);
                spool = open_stream_spool(stream_track, s, pin_stream);
                invalidate_gapless();
                player_.swap_stream({
                    .spool = std::move(spool),
                    .key = s.decrypt_key,
                    .gain = gain_for(s.gain, s.peak),
                    .preseek_at = preseek_at,
                    .offset_delta = offset_delta,
                    .on_done =
                        [this, t, eff_source, quality, requested, granted, s = std::move(s), fb_source = std::move(fb_source)](bool ok, std::string err) mutable {
                            if (!current() || !same(*current(), t)) {
                                return;
                            }
                            if (!ok) {
                                if (!err.empty()) {
                                    env_.notify(lyren::trf("Could not switch audio quality: {}", lyren::tr(err)), "circle-alert", true);
                                }
                                env_.redraw();
                                return;
                            }
                            update_available_qualities(eff_source, s, quality, !trial_ && fb_source == fallback_source_);
                            if (requested && !s.trial) {
                                save_track_quality(t, *requested, granted);
                            }
                            ++play_gen_;
                            retried_ = false;
                            if (trial_ && !s.trial) {
                                counted_ = false;
                            }
                            clip_start_ = s.trial_start;
                            trial_ = s.trial;
                            stream_spec_ = {
                                .level = std::move(s.level), .format = std::move(s.format), .bitrate = s.bitrate, .sample_rate = s.sample_rate, .bit_depth = s.bit_depth};
                            fallback_source_ = std::move(fb_source);
                            highlight_from_ = s.highlight_from, highlight_to_ = s.highlight_to;
                            track_gain_ = s.gain, track_peak_ = s.peak;
                            invalidate_gapless();
                            if (requested) {
                                notify_quality_feedback(eff_source, *requested, true);
                            }
                            schedule_prefetch();
                            touch();
                            env_.redraw();
                        },
                });
                co_return;
            }
            update_available_qualities(eff_source, s, quality, !trial_ && fb_source == fallback_source_);
            if (requested && !s.trial) {
                save_track_quality(t, *requested, granted);
            }
            const double file_pos = position();
            pending_song_seek_ = timeline().duration() > 0 ? timeline().to_song(file_pos) : clip_start_ + file_pos;
            pending_trial_start_ = trial_ ? std::optional{clip_start_} : std::nullopt;
            spool = open_stream_spool(stream_track, s, pin_stream);
            invalidate_gapless();
            ++play_gen_;
            retried_ = false;
            if (trial_ && !s.trial) {
                counted_ = false;
            }
        } else {
            update_available_qualities(eff_source, s, quality, false);
            if (requested && !s.trial) {
                save_track_quality(t, *requested, granted);
            }
            fetching_ = false;
        }
        clip_start_ = s.trial_start;
        trial_ = s.trial;
        stream_spec_ = {.level = std::move(s.level), .format = std::move(s.format), .bitrate = s.bitrate, .sample_rate = s.sample_rate, .bit_depth = s.bit_depth};
        fallback_source_ = std::move(fb_source);
        highlight_from_ = s.highlight_from, highlight_to_ = s.highlight_to;
        track_gain_ = s.gain, track_peak_ = s.peak;
        double at = last_pos_;
        if (pending_song_seek_) {
            const double target = *pending_song_seek_;
            if (s.trial && (!pending_trial_start_ || *pending_trial_start_ != s.trial_start)) {
                at = 0;
            } else {
                const Timeline next_tl{static_cast<double>(t.duration), 0.0, clip_start_};
                at = next_tl.duration() > 0 ? next_tl.to_file(target) : std::max(0.0, target - clip_start_);
            }
        }
        pending_song_seek_.reset();
        pending_trial_start_.reset();
        last_pos_ = at;
        apply_gain();
        if (!seamless) {
            listen_started_ = local_listen_started_ = player_.played_seconds();
        }
        player_.open(std::move(spool), want_play_, s.decrypt_key, at);
        player_.set_title(t.title + " - " + t.artist);
        if (requested) {
            notify_quality_feedback(eff_source, *requested, true);
        }
        if (!seamless && lyrics_.empty() && same_track_key(lyrics_id_, t)) {
            start_lyrics(t);
        }
        if (seamless) {
            touch();
        }
        env_.redraw();
    }

    void Playback::invalidate_gapless() {
        prefetch_task_ = {};
        if (prefetch_.gapless_queued) {
            prefetch_.gapless_queued = false;
            player_.clear_next();
        }
        if (prefetch_.gen == play_gen_) {
            prefetch_.gen = 0;
        }
    }

    void Playback::on_gapless_advance() {
        const int next_i = next_index();
        if (next_i < 0 || next_i == current_ || !same_track_key(prefetch_.key, queue_[static_cast<size_t>(next_i)])) {
            prefetch_ = {};
            stop_player();
            if (current()) {
                step(1, true);
            }
            return;
        }
        report_listen(true);
        if (mode_ == Mode::shuffle) {
            advance_shuffle();
        }
        set_current(next_i);
        ++play_gen_;
        stream_task_ = {};
        retried_ = false;
        counted_ = true;
        failures_ = 0;
        failed_.clear();
        skip_direction_ = 1;
        last_pos_ = resume_at_ = 0;
        pending_song_seek_.reset();
        pending_trial_start_.reset();
        Stream s = std::move(prefetch_.stream);
        const Quality prefetched_q = prefetch_.quality;
        prefetch_ = {};
        clip_start_ = s.trial_start;
        trial_ = s.trial;
        available_qualities_ = 0;
        update_available_qualities(current() ? current()->source : Source::netease, s, prefetched_q, false);
        stream_spec_ = {.level = std::move(s.level), .format = std::move(s.format), .bitrate = s.bitrate, .sample_rate = s.sample_rate, .bit_depth = s.bit_depth};
        fallback_source_.reset();
        highlight_from_ = s.highlight_from;
        highlight_to_ = s.highlight_to;
        track_gain_ = s.gain;
        track_peak_ = s.peak;
        if (const Track *cur = current()) {
            player_.set_title(cur->title + " - " + cur->artist);
            record_recent(*cur);
            if (!trial_) {
                local_listen_ = *cur;
                local_listen_started_ = player_.played_seconds();
            }
            auto &provider = env_.provider(*cur);
            if (provider.logged_in() && !trial_ && (provider.features.reporting.start || provider.features.reporting.play)) {
                listen_ = *cur;
                listen_started_ = player_.played_seconds();
                if (provider.features.reporting.start) {
                    spawn(report_start(*listen_));
                }
            }
            drop_lyrics();
            start_lyrics(*cur);
        }
        schedule_prefetch();
        touch();
        env_.redraw();
    }

    Task<void> Playback::prefetch(Track t) {
        const uint64_t gen = play_gen_;
        const std::string sid = source_id(t.source, t.instance);
        const uint64_t sgen = source_gen_[sid];
        const bool signed_in = env_.signed_in(t.source, t.instance);
        const Quality quality = track_quality(t);
        Result<Stream> p;
        if (t.source == Source::local) {
            p = env_.local ? co_await env_.local->stream(t) : Result<Stream>{std::unexpected("Local audio file not found")};
        } else {
            p = co_await env_.provider(t).stream(t, quality);
        }
        if (gen != play_gen_ || sgen != source_gen_[sid] || signed_in != env_.signed_in(t.source, t.instance)) {
            co_return;
        }
        if (!p || (p->trial && skip_trials())) {
            if (prefetch_.gen == gen) {
                prefetch_.gen = 0;
            }
            co_return;
        }
        log::debug("prefetch: {}", t.title);
        auto spool = open_stream_spool(t, *p);
        prefetch_ = {
            .key = key(t),
            .source = {t.source, t.instance},
            .source_gen = sgen,
            .signed_in = signed_in,
            .quality = quality,
            .spool = spool,
            .gen = gen,
            .stream = std::move(*p),
            .gapless_queued = false,
        };
        if (sleep_mode_ != SleepMode::after_track && mode_ != Mode::one && !radio_) {
            if (const int i = next_index(); i >= 0 && i != current_ && same_track_key(prefetch_.key, queue_[static_cast<size_t>(i)]) &&
                                            std::abs(track_speed(queue_[static_cast<size_t>(i)]) - player_.speed()) < 1e-4f) {
                player_.queue_next({
                    .spool = prefetch_.spool,
                    .key = prefetch_.stream.decrypt_key,
                    .gain = gain_for(prefetch_.stream.gain, prefetch_.stream.peak),
                    .crossfade_seconds = crossfade_for(i),
                });
                prefetch_.gapless_queued = true;
            }
        }
    }

    // Shortly before the end, fetch the next track's URL and first bytes. On a timer rather than while drawing, so it
    // also happens while the window is hidden.
    void Playback::schedule_prefetch() {
        env_.loop.cancel(prefetch_timer_);
        prefetch_timer_ = 0;
        const double duration = player_.duration();
        if (player_.state() != State::playing || player_.swapping() || duration <= 0 || prefetch_.gen == play_gen_ || !stream_task_.done() ||
            sleep_mode_ == SleepMode::after_track) {
            return;
        }
        const double lead = std::max(15.0, static_cast<double>(std::clamp(env_.config.playback.crossfade, 0, 12)) + 8.0);
        const double spd = static_cast<double>(std::max(audio::min_speed, player_.speed()));
        const auto wait = std::chrono::duration<double>(std::max(0.0, (duration - lead - player_.position()) / spd));
        prefetch_timer_ = env_.loop.after(std::chrono::duration_cast<Clock::duration>(wait), [this] {
            prefetch_timer_ = 0;
            if (mode_ == Mode::one || sleep_mode_ == SleepMode::after_track) {
                return;
            }
            if (const Track *next = peek_next(); next && on_prefetch) {
                on_prefetch(*next);
            }
            if (radio_) {
                return;
            }
            prefetch_.gen = play_gen_;
            if (int i = next_index(); i >= 0 && i != current_) {
                const auto &next = queue_[static_cast<size_t>(i)];
                prefetch_.source = {next.source, next.instance};
                prefetch_task_ = prefetch(next);
                prefetch_task_.await_suspend({}).resume();
            }
        });
    }

    Task<void> Playback::load_lyrics(Track t) {
        env_.loop.cancel(std::exchange(lyrics_reveal_timer_, 0));
        struct CancelTimer {
            Loop &loop;
            Loop::TimerId &id;
            ~CancelTimer() {
                loop.cancel(std::exchange(id, 0));
            }
        } cancel_reveal{env_.loop, lyrics_reveal_timer_};
        const uint64_t request = ++lyrics_serial_;
        lyrics_id_ = key(t);
        lyrics_loading_ = true;
        if (env_.store) {
            auto pref = env_.store->lyric_pref(t);
            lyric_offset_ms_ = pref.offset_ms;
            lyric_cand_source_ = std::move(pref.cand_source_id);
            lyric_cand_track_ = std::move(pref.cand_track_id);
        }
        if (on_lyrics) {
            on_lyrics();
        }
        auto publish = [this](std::vector<LyricLine> lines, bool reset_since = true) {
            has_translation_ = lyren::has_translation(lines);
            has_romanization_ = lyren::has_romanization(lines);
            lyrics_ = std::move(lines);
            lyrics_loading_ = false;
            if (reset_since) {
                lyrics_since_ = env_.now();
            }
            ++lyrics_serial_;
            if (on_lyrics) {
                on_lyrics();
            }
            env_.redraw();
        };
        if (!lyric_cand_source_.empty() && !lyric_cand_track_.empty()) {
            if (Provider *cand_prov = env_.providers.find(lyric_cand_source_)) {
                Track cand = t;
                if (const auto sk = parse_source_key(lyric_cand_source_)) {
                    cand.source = sk->source;
                    cand.instance = sk->instance;
                }
                cand.id = lyric_cand_track_;
                cand.mid.clear();
                cand.media.clear();
                auto cr = co_await cand_prov->lyrics(std::move(cand));
                if (request != lyrics_serial_) {
                    co_return;
                }
                if (cr && !cr->empty()) {
                    publish(std::move(*cr));
                    co_return;
                }
            }
        }
        Result<std::vector<LyricLine>> r;
        if (t.source == Source::local) {
            r = env_.local ? co_await env_.local->lyrics(t) : Result<std::vector<LyricLine>>{std::vector<LyricLine>{}};
        } else {
            r = co_await env_.provider(t).lyrics(t);
        }
        if (request != lyrics_serial_) {
            co_return;
        }
        std::vector<LyricLine> primary = r ? std::move(*r) : std::vector<LyricLine>{};
        if (env_.config.playback.lyric_fallback && (primary.empty() || !has_word_timing(primary))) {
            // Hold line-only lyrics briefly while checking for a word-timed upgrade so fast cross-platform
            // matches display once instead of flashing one version of the lyrics and snapping to another.
            bool revealed = false;
            if (!primary.empty()) {
                lyrics_reveal_timer_ = env_.loop.after(750ms, [this, request, &revealed, &publish, &primary] {
                    lyrics_reveal_timer_ = 0;
                    if (lyrics_serial_ == request) {
                        revealed = true;
                        publish(std::move(primary));
                    }
                });
            }
            auto fb = co_await find_fallback_lyrics(env_, t, !primary.empty());
            if (lyrics_serial_ != (revealed ? request + 1 : request)) {
                co_return;
            }
            env_.loop.cancel(std::exchange(lyrics_reveal_timer_, 0));
            const auto &original = revealed ? lyrics_ : primary;
            if (fb && !fb->lines.empty() && (original.empty() || has_word_timing(fb->lines))) {
                if (!original.empty()) {
                    merge_lyric_aux(fb->lines, original);
                }
                publish(std::move(fb->lines), !revealed);
                co_return;
            }
            if (!revealed) {
                publish(std::move(primary));
            }
            co_return;
        }
        publish(std::move(primary));
    }

    void Playback::update_available_qualities(Source source, const Stream &s, Quality requested, bool preserve_cap) {
        const auto granted = parse_quality_level(s.level);
        if (s.trial) {
            available_qualities_ = granted ? quality_bit(*granted) : quality_bit(Quality::standard);
            return;
        }
        uint8_t mask = s.available_qualities ? s.available_qualities : (preserve_cap && available_qualities_ ? available_qualities_ : platform_qualities(source));
        if (preserve_cap && available_qualities_ && s.available_qualities) {
            mask &= available_qualities_;
        }
        if (granted) {
            mask |= quality_bit(*granted);
            const Quality target = clamp_quality(requested, mask);
            if (*granted < target) {
                for (int q = static_cast<int>(*granted) + 1; q < static_cast<int>(quality_tiers.size()); ++q) {
                    mask &= ~quality_bit(static_cast<Quality>(q));
                }
            }
        }
        available_qualities_ = mask;
    }

    void Playback::notify_quality_feedback(Source eff_source, Quality requested, bool switched) {
        const auto granted = parse_quality_level(stream_spec_.level);
        const bool downgraded = !trial_ && granted && *granted < clamp_quality(requested, platform_qualities(eff_source));
        if (trial_) {
            env_.notify_keyed("quality", std::string(lyren::tr("Only a preview is available")), "audio-lines");
        } else if (downgraded) {
            env_.notify_keyed("quality", lyren::trf("Only available up to {}", quality_name(stream_spec_.level)), "audio-lines");
        } else if (switched && !stream_spec_.level.empty()) {
            env_.notify_keyed("quality", lyren::trf("Audio quality: {}", quality_name(stream_spec_.level)), "audio-lines");
        }
    }

    void Playback::record_recent(const Track &track) {
        std::erase_if(recent_, [&](const Track &x) {
            return same(x, track);
        });
        recent_.insert(recent_.begin(), track);
        if (recent_.size() > 200) {
            // The global tail is also the oldest song of its source.
            history_.at(source_view(recent_.back())).pop_back();
            recent_.pop_back();
        }
        auto &bucket = history_[source_view(track)];
        std::erase_if(bucket, [&](const Track &x) {
            return same(x, track);
        });
        bucket.insert(bucket.begin(), track);
        ++recent_version_;
    }

    Task<void> Playback::report_start(Track track) {
        if (on_cloud_play) {
            on_cloud_play(track, false);
        }
        co_await env_.provider(track).features.reporting.start(track.id, track.album_id);
        if (on_cloud_play) {
            on_cloud_play(track, true);
        }
    }

    void Playback::on_player() {
        const auto s = player_.state();
        const uint64_t event_id = ++player_event_;
        const auto prev_state = std::exchange(last_state_, s);
        if (s != prev_state) {
            if (s == State::playing && !counted_ && current()) {
                counted_ = true;
                if (failures_ > 1) {
                    env_.notify(lyren::trf("Skipped {} unavailable songs", failures_), "skip-forward");
                }
                failures_ = 0;
                failed_.clear();
                skip_direction_ = 1;
                record_recent(*current());
                if (on_change) {
                    on_change();
                }
                if (!trial_) {
                    local_listen_ = *current();
                    local_listen_started_ = player_.played_seconds();
                }
                auto &provider = env_.provider(*current());
                if (provider.logged_in() && !trial_ && (provider.features.reporting.start || provider.features.reporting.play)) {
                    listen_ = *current();
                    listen_started_ = player_.played_seconds();
                    if (provider.features.reporting.start) {
                        spawn(report_start(*listen_));
                    }
                }
            }
            if (s == State::paused && on_change) {
                on_change();
            }
            if (s == State::ended) {
                std::optional<Track> listened = listen_;
                std::optional<Track> local_listened = local_listen_;
                report_listen(true);
                if (sleep_mode_ == SleepMode::after_track) {
                    sleep_mode_ = SleepMode::off;
                    want_play_ = false;
                    env_.notify_keyed("sleep", std::string(lyren::tr("Sleep timer paused playback")), "clock");
                    touch();
                } else if (mode_ == Mode::one && !radio_) {
                    listen_ = listened; // each time round is another listen
                    local_listen_ = local_listened;
                    listen_started_ = local_listen_started_ = player_.played_seconds();
                    seek_file(0);
                    player_.play();
                } else {
                    step(1, true);
                }
            }
            if (s == State::failed) {
                if (prev_state == State::playing || prev_state == State::paused) {
                    last_pos_ = player_.position();
                }
                const audio::Spool *spool = player_.spool();
                // Stream URLs expire; fetch a new one and carry on from here.
                if (spool && spool->status() == 403 && !retried_) {
                    const uint64_t retry_gen = play_gen_ + 1;
                    start(last_pos_, want_play_, skip_direction_);
                    if (play_gen_ == retry_gen) {
                        retried_ = true;
                    }
                } else {
                    env_.notify(lyren::trf("Playback failed: {}", lyren::tr(player_.error())), "circle-alert", true);
                    want_play_ = false;
                }
            }
        }
        if (event_id != player_event_) {
            return;
        }
        if (!fetching_ && (s == State::playing || s == State::paused)) {
            last_pos_ = player_.position();
        }
        if (silent_ && player_.volume() > 0) {
            apply_volume();
        } else if (!silent_ && !muted_ && std::abs(player_.volume() - volume_) > 1e-3f) {
            volume_ = player_.volume();
            if (on_change) {
                on_change();
            }
        }
        schedule_prefetch();
        publish();
        env_.redraw();
    }

} // namespace lyren
