#include "app/model/pins.hpp"

#include <format>
#include <utility>

#include "core/encoding.hpp"
#include "core/i18n.hpp"

namespace lyren {

    std::string Pins::stream_cache_key(const Track &t, const Stream &s) {
        std::string out = std::format("{}:{}:{}", key(t), s.level, s.trial ? "trial" : "full");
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
    }

    Pins::~Pins() {
        cancel();
    }

    void Pins::cancel() {
        ++gen_;
        fetching_ = {};
        if (active_spool_) {
            active_spool_->close();
            active_spool_.reset();
        }
        active_key_.clear();
    }

    void Pins::reload() {
        tracks_.clear();
        pins_.clear();
        pinned_list_keys_.clear();
        if (!env_.store) {
            audio::Spool::set_pinned_hashes({});
            return;
        }
        auto pinned = env_.store->pinned_tracks();
        StringHashSet hashes;
        hashes.reserve(pinned.size());
        tracks_.reserve(pinned.size());
        pins_.reserve(pinned.size());
        for (auto &pt : pinned) {
            if (!pt.cache_hash.empty()) {
                hashes.insert(pt.cache_hash);
            }
            const bool cached = audio::Spool::is_hash_cached(pt.cache_hash);
            pins_.emplace(key(pt.track), Pin{std::move(pt.cache_hash), cached});
            tracks_.push_back(std::move(pt.track));
        }
        for (auto &pl : env_.store->pinned_lists()) {
            if (auto source = parse_source_key(pl.source_id)) {
                pinned_list_keys_.insert(key(Card{.kind = pl.kind, .source = source->source, .instance = std::move(source->instance), .id = std::move(pl.list_id)}));
            }
        }
        audio::Spool::set_pinned_hashes(std::move(hashes));
        if (caching() && !pins_.contains(active_key_)) {
            cancel();
        }
        next_ = 0;
        pump();
    }

    bool Pins::is_pinned(const Track &track) const {
        return !pins_.empty() && with_key(track, [this](std::string_view k) {
            return pins_.contains(k);
        });
    }

    bool Pins::is_cached(const Track &track) const {
        return !pins_.empty() && with_key(track, [this](std::string_view k) {
            const auto it = pins_.find(k);
            return it != pins_.end() && it->second.cached;
        });
    }

    bool Pins::is_list_pinned(const Card &list) const {
        return !pinned_list_keys_.empty() && with_key(list, [this](std::string_view k) {
            return pinned_list_keys_.contains(k);
        });
    }

    std::optional<std::string> Pins::cached_hash(const Track &track) const {
        if (pins_.empty()) {
            return std::nullopt;
        }
        return with_key(track, [this](std::string_view k) -> std::optional<std::string> {
            const auto it = pins_.find(k);
            if (it != pins_.end() && audio::Spool::is_hash_cached(it->second.hash)) {
                return it->second.hash;
            }
            return std::nullopt;
        });
    }

    void Pins::apply_change(uint64_t version, bool pinned, bool list) {
        if (env_.store->pins_serial() == version) {
            return env_.notify(std::string(lyren::tr("Could not update offline songs")), "triangle-alert", true);
        }
        const size_t before = pins_.size();
        reload();
        const bool kept = !pinned && !list && pins_.size() == before;
        const auto label = pinned ? "Added to offline songs" : kept ? "Kept by an offline playlist or album" : "Removed offline cache";
        env_.notify_keyed("offline", std::string(lyren::tr(label)), pinned || kept ? "pin" : "pin-off");
    }

    void Pins::toggle_pin(const Track &track) {
        if (!track.id.empty() && track.source != Source::local) {
            set_tracks({&track, 1}, !is_pinned(track));
        }
    }

    void Pins::set_tracks(std::span<const Track> tracks, bool pinned) {
        if (env_.store && !tracks.empty()) {
            const auto version = env_.store->pins_serial();
            env_.store->set_track_pins(tracks, pinned);
            apply_change(version, pinned, false);
        }
    }

    void Pins::toggle_pin_list(const Card &list, std::span<const Track> tracks) {
        if (env_.store && !list.id.empty() && list.source != Source::local) {
            const auto version = env_.store->pins_serial();
            const bool next = !is_list_pinned(list);
            env_.store->set_list_pin(list, tracks, next);
            apply_change(version, next, true);
        }
    }

    std::move_only_function<void(bool)> Pins::on_stream_download(const Track &track, std::string_view cache_key) {
        return completion(track, cache_key, 0);
    }

    std::move_only_function<void(bool)> Pins::completion(const Track &track, std::string_view cache_key, uint64_t job) {
        if (cache_key.empty() || pins_.empty()) {
            return {};
        }
        auto id = key(track);
        auto it = pins_.find(id);
        if (it == pins_.end()) {
            return {};
        }
        auto &pin = it->second;
        auto hash = audio::Spool::cache_hash(cache_key);
        if (pin.hash != hash) {
            env_.store->update_pinned_cache(track, cache_key, hash);
            audio::Spool::update_pinned_hash(pin.hash, hash);
            pin = {hash, audio::Spool::is_hash_cached(hash)};
        }
        Loop *loop = &env_.loop;
        std::weak_ptr<int> weak = alive_;
        return [this, loop, weak, job, id = std::move(id), hash = std::move(hash)](bool ok) mutable {
            if (weak.expired() || (!ok && !job)) {
                return;
            }
            loop->post([this, weak, job, id = std::move(id), hash = std::move(hash), ok] {
                if (weak.expired() || (job && job != gen_)) {
                    return;
                }
                // A newer quality request or an unpin may have superseded this download.
                auto pin = pins_.find(id);
                if (ok && pin != pins_.end() && pin->second.hash == hash) {
                    pin->second.cached = audio::Spool::is_hash_cached(hash);
                }
                if (job) {
                    active_spool_.reset();
                    active_key_.clear();
                    pump();
                }
                env_.redraw();
            });
        };
    }

    void Pins::pump() {
        if (silent_ || caching() || next_ >= tracks_.size()) {
            return;
        }
        fetching_ = cache_missing();
        fetching_.await_suspend({}).resume();
    }

    // Walk the current library by index. Only the in-flight song must survive a reload across co_await.
    Task<void> Pins::cache_missing() {
        while (next_ < tracks_.size()) {
            const auto &next = tracks_[next_++];
            if (is_cached(next) || !env_.providers.contains(next.source, next.instance)) {
                continue;
            }
            Track track = next;
            active_key_ = key(track);
            auto r = co_await env_.provider(track).stream(track, env_.config.playback.quality);
            if (!r || r->url.empty() || r->url.starts_with("file://") || (r->trial && env_.config.playback.trial == TrialMode::skip) || r->decrypt_key) {
                continue;
            }
            auto cache_key = stream_cache_key(track, *r);
            auto done = completion(track, cache_key, ++gen_);
            auto headers = r->headers;
            active_spool_ = audio::Spool::url(env_.http, std::move(r->url), std::move(cache_key), std::move(done), std::move(headers));
            co_return;
        }
        active_key_.clear();
        env_.redraw();
    }

} // namespace lyren
