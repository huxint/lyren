#pragma once
#include <algorithm>
#include <concepts>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/store.hpp"
#include "core/loop.hpp"
#include "media/provider.hpp"
#include "net/http.hpp"
#include "sys/config.hpp"

namespace lyren {

    namespace local {
        class LocalLibrary;
    }

    // Map nodes keep references stable across asynchronous loads. Only new sources need to own an instance name.
    template <class T>
    using SourceMap = std::map<std::pair<Source, std::string>, T, std::less<>>;

    inline auto source_view(const auto &item) {
        return std::pair{item.source, std::string_view(item.instance)};
    }

    // What every part of the app works with: the loop, the network, the platforms, the settings and the UI's
    // clock. Notes for the user gather here until the next frame shows them.
    struct Env {
        struct Notice {
            std::string text, icon;
            bool error = false;
            std::string action_label;
            std::move_only_function<void()> on_action;
            std::string key;
        };

        Loop &loop;
        net::Http &http;
        Providers providers;
        const Config &config;
        std::move_only_function<void()> redraw; // something on show changed outside a frame
        std::move_only_function<double()> now;  // the UI clock, s
        // Optional cover-art prefetch hook provided by the UI layer (empty in headless tests).
        std::move_only_function<void(std::string_view url, uint32_t px, bool logical)> prefetch_image;
        Store *store = nullptr;               // incremental SQLite persistence (optional in isolated unit tests)
        local::LocalLibrary *local = nullptr; // resident local music library (optional in isolated unit tests)
        std::vector<Notice> notices;

        Provider &provider(Source source, std::string_view instance = {}) const {
            return providers.get(source, instance);
        }
        Provider &provider(std::string_view id) const {
            return providers.get(id);
        }
        // The platform a track, a card or anything else with a source comes from.
        template <class T>
            requires requires(const T &t) {
                { t.source } -> std::convertible_to<Source>;
            }
        Provider &provider(const T &t) const {
            if constexpr (requires {
                              { t.instance } -> std::convertible_to<std::string_view>;
                          }) {
                return provider(t.source, t.instance);
            } else {
                return provider(t.source);
            }
        }
        bool signed_in(Source source, std::string_view instance = {}) const {
            return provider(source, instance).logged_in();
        }
        bool signed_in(const SourceKey &k) const {
            return signed_in(k.source, k.instance);
        }
        std::string_view source_name(Source source, std::string_view instance = {}) const {
            if (const auto *e = providers.entry(source, instance)) {
                return e->name;
            }
            return platform(source).name;
        }
        std::string_view source_name(const SourceKey &k) const {
            return source_name(k.source, k.instance);
        }
        std::string_view source_short_name(Source source, std::string_view instance = {}) const {
            if (const auto *e = providers.entry(source, instance)) {
                return e->short_name;
            }
            return instance.empty() ? platform(source).short_name : instance;
        }
        std::string_view source_short_name(const SourceKey &k) const {
            return source_short_name(k.source, k.instance);
        }
        void prefetch(std::string_view url, uint32_t px) {
            if (prefetch_image) {
                prefetch_image(url, px, false);
            }
        }
        void prefetch(std::span<const Track> tracks) {
            if (!prefetch_image) {
                return;
            }
            for (const auto &track : tracks.first(std::min(tracks.size(), 24uz))) {
                prefetch_image(track.cover, 40, true);
            }
        }
        void prefetch(std::span<const Card> cards) {
            if (!prefetch_image) {
                return;
            }
            for (const auto &card : cards.first(std::min(cards.size(), 12uz))) {
                prefetch_image(card.cover, 180, true);
            }
        }
        void notify(std::string text, std::string icon = "info", bool error = false, std::string action_label = {}, std::move_only_function<void()> on_action = {},
                    std::string key = {}) {
            notices.push_back({std::move(text), std::move(icon), error, std::move(action_label), std::move(on_action), std::move(key)});
            redraw();
        }
        void notify_keyed(std::string key, std::string text, std::string icon = "info", bool error = false) {
            notify(std::move(text), std::move(icon), error, {}, {}, std::move(key));
        }
    };

} // namespace lyren
