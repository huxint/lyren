#include "app/state.hpp"

#include <glaze/glaze.hpp>

#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "core/json.hpp"
#include "core/log.hpp"
#include "sys/paths.hpp"

namespace lyren {

    Result<SavedState> parse_state(std::string_view text) {
        SavedState s;
        if (auto e = glz::read<glz::opts{.error_on_unknown_keys = false}>(s, text)) {
            return std::unexpected(glz::format_error(e, text));
        }
        auto registered = [](Source source) {
            return valid_source(source);
        };
        auto valid_track = [&](const Track &track) {
            return registered(track.source);
        };
        if (!registered(s.source) || !std::ranges::all_of(s.queue, valid_track) || !std::ranges::all_of(s.recent, valid_track)) {
            return std::unexpected("Unknown platform in saved state");
        }
        auto sanitize_tracks = [](std::vector<Track> &tracks) {
            for (auto &t : tracks) {
                if (std::to_underlying(t.entitlement) > std::to_underlying(Entitlement::unplayable)) {
                    t.entitlement = Entitlement::free;
                }
            }
        };
        sanitize_tracks(s.queue);
        sanitize_tracks(s.recent);
        if (std::to_underlying(s.mode) > std::to_underlying(PlayMode::shuffle)) {
            return std::unexpected("Unknown playback mode in saved state");
        }
        for (const auto snap : {s.lyrics_snap, s.island_snap}) {
            if (std::to_underlying(snap.x) > std::to_underlying(DesktopAnchor::end) || std::to_underlying(snap.y) > std::to_underlying(DesktopAnchor::end)) {
                return std::unexpected("Unknown desktop lyrics anchor in saved state");
            }
        }
        if (std::to_underlying(s.lyrics_aux) > std::to_underlying(LyricAux::both)) {
            return std::unexpected("Unknown lyrics display mode in saved state");
        }
        if (s.current < -1 || s.current >= static_cast<int>(s.queue.size())) {
            s.current = -1;
        }
        s.width = std::max(0, s.width), s.height = std::max(0, s.height);
        s.volume = std::clamp(s.volume, 0.f, 1.f);
        s.position = std::max(0.0, s.position);
        s.lyrics_bottom = std::max(0.f, s.lyrics_bottom);
        s.island_y = std::max(0.f, s.island_y); // screen bounds are applied when drawing
        if (s.recent.size() > 200) {
            s.recent.resize(200);
        }
        return s;
    }

    SavedState load_state() {
        std::ifstream in(paths::state_dir() / "state.json", std::ios::binary | std::ios::ate);
        if (!in) {
            return {};
        }
        std::string text;
        if (const auto sz = in.tellg(); sz > 0) {
            text.resize(static_cast<size_t>(sz));
            in.seekg(0);
            in.read(text.data(), sz);
            text.resize(static_cast<size_t>(in.gcount()));
        }
        auto state = parse_state(text);
        if (!state) {
            log::warn("state.json: {}", state.error());
            return {};
        }
        return std::move(*state);
    }

    namespace {
        void update_track_cache(std::string &buf, uint64_t &cached_ver, uint64_t ver, std::span<const Track> tracks) {
            if (cached_ver == ver && !buf.empty()) {
                return;
            }
            glz::resize_unfilled(buf, buf.capacity());
            static_cast<void>(json::write_to(tracks, buf));
            if (buf.capacity() > buf.size() * 2 + 16384) {
                buf.shrink_to_fit();
            }
            cached_ver = ver;
        }
    } // namespace

    std::string format_state(const SavedStateView &s, StateCache *cache, uint64_t queue_ver, uint64_t recent_ver) {
        std::string text;
        if (cache && queue_ver != 0 && recent_ver != 0) {
            update_track_cache(cache->queue_json, cache->queue_ver, queue_ver, s.queue);
            update_track_cache(cache->recent_json, cache->recent_ver, recent_ver, s.recent);
            const StateData<glz::raw_json_view> raw{
                .width = s.width,
                .height = s.height,
                .source = s.source,
                .source_instance = s.source_instance,
                .volume = s.volume,
                .muted = s.muted,
                .mode = s.mode,
                .queue = glz::raw_json_view{cache->queue_json},
                .current = s.current,
                .position = s.position,
                .recent = glz::raw_json_view{cache->recent_json},
                .lyrics_x = s.lyrics_x,
                .lyrics_bottom = s.lyrics_bottom,
                .island_x = s.island_x,
                .island_y = s.island_y,
                .lyrics_snap = s.lyrics_snap,
                .island_snap = s.island_snap,
                .lyrics_locked = s.lyrics_locked,
                .lyrics_enabled = s.lyrics_enabled,
                .lyrics_island = s.lyrics_island,
                .lyrics_aux = s.lyrics_aux,
                .notified_version = s.notified_version,
            };
            // Glaze checks the buffer's size before copying raw JSON. Allow space for scalar fields and write padding.
            glz::resize_unfilled(text, cache->queue_json.size() + cache->recent_json.size() + 1024);
            static_cast<void>(json::write_to(raw, text));
            return text;
        }
        static_cast<void>(json::write_to(s, text));
        return text;
    }

    namespace {
        void write_state_file(const std::filesystem::path &path, std::string_view text) {
            if (const std::string err = paths::atomic_write_file(path, text); !err.empty()) {
                log::warn("state save failed: {}", err);
            }
        }

        // Single background writer that coalesces rapid state saves so disk I/O never stalls the UI loop.
        class StateWriter {
        public:
            ~StateWriter() {
                if (worker_.joinable()) {
                    worker_.request_stop();
                    cv_.notify_all();
                    worker_.join();
                }
            }

            void enqueue(std::filesystem::path path, std::string text) {
                {
                    std::lock_guard lk(m_);
                    pending_ = Pending{std::move(path), std::move(text)};
                    if (!worker_.joinable()) {
                        worker_ = std::jthread([this](std::stop_token st) {
                            run(st);
                        });
                    }
                }
                cv_.notify_one();
            }

            void write_sync(const std::filesystem::path &path, std::string_view text) {
                std::unique_lock lk(m_);
                pending_.reset();
                done_cv_.wait(lk, [this] {
                    return !writing_;
                });
                write_state_file(path, text);
            }

            void cancel_and_wait() {
                std::unique_lock lk(m_);
                pending_.reset();
                done_cv_.wait(lk, [this] {
                    return !writing_;
                });
            }

        private:
            struct Pending {
                std::filesystem::path path;
                std::string text;
            };

            void run(std::stop_token stop) {
                for (;;) {
                    Pending job;
                    {
                        std::unique_lock lk(m_);
                        if (!cv_.wait(lk, stop, [this] {
                                return pending_.has_value();
                            })) {
                            return;
                        }
                        job = std::move(*pending_);
                        pending_.reset();
                        writing_ = true;
                    }
                    write_state_file(job.path, job.text);
                    {
                        std::lock_guard lk(m_);
                        writing_ = false;
                    }
                    done_cv_.notify_all();
                }
            }

            std::mutex m_;
            std::condition_variable_any cv_;
            std::condition_variable done_cv_;
            std::optional<Pending> pending_;
            bool writing_ = false;
            std::jthread worker_;
        };

        StateWriter &state_writer() {
            static StateWriter writer;
            return writer;
        }
    } // namespace

    void save_state(const SavedStateView &s, StateCache *cache, uint64_t queue_ver, uint64_t recent_ver) {
        const std::string text = format_state(s, cache, queue_ver, recent_ver);
        state_writer().write_sync(paths::state_dir() / "state.json", text);
    }

    void save_state_async(const SavedStateView &s, StateCache *cache, uint64_t queue_ver, uint64_t recent_ver) {
        state_writer().enqueue(paths::state_dir() / "state.json", format_state(s, cache, queue_ver, recent_ver));
    }

    void cancel_state_writes() {
        state_writer().cancel_and_wait();
    }

} // namespace lyren
