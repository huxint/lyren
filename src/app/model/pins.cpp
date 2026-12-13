#include "app/model/pins.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <ranges>
#include <utility>

#include "core/encoding.hpp"
#include "core/i18n.hpp"
#include "core/log.hpp"

namespace lyren {

    std::string Pins::stream_cache_key(const Track &t, const Stream &s) {
        std::string out = std::format("{}:{}:{}", key(t), s.level, s.trial ? "trial" : "full");
        if (s.cipher == Cipher::spotify_ogg) {
            return out;
        }
        if (s.decrypt_key) {
            out += ':';
            out += encoding::hex({reinterpret_cast<const char *>(s.decrypt_key->data()), s.decrypt_key->size()});
        }
        return out;
    }

    Pins::Pins(Env &env, bool silent)
    : env_(env),
      silent_(silent) {
        reload();
        if (!silent_) {
            enqueue_missing();
        }
    }

    Pins::~Pins() {
        ++gen_;
        if (active_spool_) {
            active_spool_->close();
            active_spool_.reset();
        }
    }

    void Pins::reload() {
        tracks_.clear();
        pinned_keys_.clear();
        cached_keys_.clear();
        pinned_list_keys_.clear();
        cache_hashes_.clear();
        if (!env_.store) {
            sync_spool();
            return;
        }
        auto pinned = env_.store->pinned_tracks();
        const bool has_hashes = std::ranges::any_of(pinned, [](const auto &pt) {
            return !pt.cache_hash.empty();
        });
        const auto cached_files = has_hashes ? audio::Spool::cached_hashes() : StringHashSet{};
        tracks_.reserve(pinned.size());
        for (auto &pt : pinned) {
            const std::string k = key(pt.track);
            pinned_keys_.insert(k);
            if (!pt.cache_hash.empty()) {
                if (cached_files.contains(pt.cache_hash)) {
                    cached_keys_.insert(k);
                }
                cache_hashes_.insert_or_assign(k, std::move(pt.cache_hash));
            }
            tracks_.push_back(std::move(pt.track));
        }
        for (const auto &pl : env_.store->pinned_lists()) {
            pinned_list_keys_.insert(std::format("{}:{}:{}", pl.source_id, pl.list_id, static_cast<int>(pl.kind)));
        }
        sync_spool();
    }

    void Pins::sync_spool() {
        audio::Spool::set_pinned_hashes(std::ranges::to<StringHashSet>(cache_hashes_ | std::views::values));
    }

    bool Pins::is_pinned(const Track &track) const {
        return !pinned_keys_.empty() && with_track_key(track, [this](std::string_view k) {
            return pinned_keys_.contains(k);
        });
    }

    bool Pins::is_cached(const Track &track) const {
        return !cached_keys_.empty() && with_track_key(track, [this](std::string_view k) {
            return cached_keys_.contains(k);
        });
    }

    bool Pins::offline_supported(const Track &track) const {
        return env_.providers.contains(track.source, track.instance) && env_.provider(track).capabilities.offline;
    }

    static void notify_offline_unsupported(Env &env, Source source) {
        env.notify(std::string(lyren::trf("{} does not support offline playback", lyren::tr(platform(source).name))), "triangle-alert", true);
    }

    bool Pins::is_list_pinned(const Card &list) const {
        return !pinned_list_keys_.empty() && with_card_key(list, [this](std::string_view k) {
            return pinned_list_keys_.contains(k);
        });
    }

    std::optional<std::string> Pins::cached_hash(const Track &track) const {
        if (cache_hashes_.empty()) {
            return std::nullopt;
        }
        return with_track_key(track, [this](std::string_view k) -> std::optional<std::string> {
            const auto it = cache_hashes_.find(k);
            if (it != cache_hashes_.end() && audio::Spool::is_hash_cached(it->second)) {
                return it->second;
            }
            return std::nullopt;
        });
    }

    void Pins::toggle_pin(const Track &track) {
        if (!env_.store || track.id.empty()) {
            return;
        }
        if (!offline_supported(track)) {
            notify_offline_unsupported(env_, track.source);
            return;
        }
        const bool next = !is_pinned(track);
        env_.store->set_track_pin(track, next);
        reload();
        if (next && !silent_) {
            enqueue_missing();
        }
        env_.notify_keyed("offline", std::string(lyren::tr(next ? "Cached for offline playback" : "Removed offline cache")), next ? "pin" : "pin-off");
    }

    void Pins::pin_tracks(std::span<const Track> tracks) {
        if (!env_.store || tracks.empty()) {
            return;
        }
        std::vector<Track> allowed;
        allowed.reserve(tracks.size());
        for (const auto &track : tracks) {
            if (offline_supported(track)) {
                allowed.push_back(track);
            }
        }
        if (allowed.empty()) {
            notify_offline_unsupported(env_, tracks.front().source);
            return;
        }
        env_.store->set_track_pins(allowed, true);
        reload();
        if (!silent_) {
            enqueue_missing();
        }
        env_.notify_keyed("offline", std::string(lyren::tr("Cached for offline playback")), "pin");
    }

    void Pins::unpin_tracks(std::span<const Track> tracks) {
        if (!env_.store || tracks.empty()) {
            return;
        }
        env_.store->set_track_pins(tracks, false);
        reload();
        env_.notify_keyed("offline", std::string(lyren::tr("Removed offline cache")), "pin-off");
    }

    void Pins::toggle_pin_list(const Card &list, std::span<const Track> tracks) {
        if (!env_.store || list.id.empty()) {
            return;
        }
        if (!env_.providers.contains(list.source, list.instance) || !env_.provider(list.source, list.instance).capabilities.offline) {
            notify_offline_unsupported(env_, list.source);
            return;
        }
        const bool next = !is_list_pinned(list);
        env_.store->set_list_pin(list, tracks, next);
        reload();
        if (next && !silent_) {
            enqueue_missing();
        }
        env_.notify_keyed("offline", std::string(lyren::tr(next ? "Cached for offline playback" : "Removed offline cache")), next ? "pin" : "pin-off");
    }

    void Pins::note_cached(const Track &track, std::string_view cache_key) {
        if (!env_.store || cache_key.empty() || !is_pinned(track)) {
            return;
        }
        const std::string hash = audio::Spool::cache_hash(cache_key);
        if (hash.empty()) {
            return;
        }
        const std::string k = key(track);
        const auto it = cache_hashes_.find(k);
        const bool same_hash = it != cache_hashes_.end() && it->second == hash;
        if (!same_hash) {
            env_.store->update_pinned_cache(track, cache_key, hash);
            cache_hashes_.insert_or_assign(k, hash);
        }
        if (audio::Spool::is_hash_cached(hash)) {
            cached_keys_.insert(k);
        }
        if (!same_hash) {
            sync_spool();
        }
    }

    std::move_only_function<void(bool)> Pins::on_stream_download(const Track &track, std::string_view cache_key) {
        if (cache_key.empty() || !is_pinned(track)) {
            return {};
        }
        note_cached(track, cache_key);
        const std::string hash = audio::Spool::cache_hash(cache_key);
        if (hash.empty()) {
            return {};
        }
        Loop *loop = &env_.loop;
        std::weak_ptr<int> weak = alive_;
        std::string track_key = key(track);
        return [this, loop, weak, track_key = std::move(track_key), hash](bool ok) mutable {
            if (!ok || weak.expired()) {
                return;
            }
            loop->post([this, weak, track_key = std::move(track_key), hash = std::move(hash)] {
                if (weak.expired() || !pinned_keys_.contains(track_key)) {
                    return;
                }
                if (audio::Spool::is_hash_cached(hash) && cached_keys_.insert(track_key).second) {
                    env_.redraw();
                }
            });
        };
    }

    void Pins::enqueue_missing() {
        if (silent_) {
            return;
        }
        for (const auto &t : tracks_) {
            if (is_cached(t) || !env_.providers.contains(t.source, t.instance)) {
                continue;
            }
            const bool already = with_track_key(t, [this](std::string_view k) {
                return queued_keys_.contains(k);
            });
            if (!already) {
                queued_keys_.insert(key(t));
                pending_.push_back(t);
            }
        }
        pump();
    }

    void Pins::pump() {
        if (silent_ || fetching_ || active_spool_ || pending_.empty()) {
            return;
        }
        while (!pending_.empty()) {
            Track next = std::move(pending_.front());
            pending_.pop_front();
            const std::string k = key(next);
            queued_keys_.erase(k);
            if (!is_pinned(next) || is_cached(next) || !env_.providers.contains(next.source, next.instance)) {
                continue;
            }
            fetching_ = true;
            spawn(cache_one(++gen_, std::move(next)));
            return;
        }
    }

    Task<void> Pins::cache_one(uint64_t gen, Track track) {
        std::weak_ptr<int> weak = alive_;
        const Quality quality = env_.config.playback.quality;
        auto r = co_await env_.provider(track).stream(track, quality);
        if (weak.expired() || gen != gen_) {
            co_return;
        }
        fetching_ = false;
        if (!r || r->url.empty() || r->url.starts_with("file://") || (r->trial && env_.config.playback.trial == TrialMode::skip) || r->decrypt_key || !is_pinned(track)) {
            pump();
            co_return;
        }
        const std::string ckey = stream_cache_key(track, *r);
        const std::string hash = audio::Spool::cache_hash(ckey);
        if (env_.store && !hash.empty()) {
            env_.store->update_pinned_cache(track, ckey, hash);
            cache_hashes_.insert_or_assign(key(track), hash);
            sync_spool();
        }
        Loop *loop = &env_.loop;
        const std::string track_key = key(track);
        active_spool_ = audio::Spool::url(env_.http, r->url, ckey, [this, loop, weak, gen, track_key, hash](bool ok) {
            if (weak.expired()) {
                return;
            }
            loop->post([this, weak, gen, track_key, hash, ok] {
                if (weak.expired() || gen != gen_) {
                    return;
                }
                if (ok && !hash.empty() && audio::Spool::is_hash_cached(hash)) {
                    cached_keys_.insert(track_key);
                }
                active_spool_.reset();
                env_.redraw();
                pump();
            });
        });
    }

} // namespace lyren
