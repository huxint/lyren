#pragma once
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/env.hpp"
#include "async.hpp"
#include "service.hpp"

namespace lyren::test {

    struct LibraryService : Service {
        Account current_account{.id = "u1", .name = "Alice"};
        std::vector<Card> playlists;
        Gate write;
        bool fail_writes = false;
        int like_calls = 0;
        std::vector<std::string> deleted_playlists;
        std::vector<std::pair<std::string, bool>> collected_playlist_calls;
        std::optional<PlaylistInfo> playlist_detail;

        Task<Result<Account>> account() override {
            co_return current_account;
        }
        Task<Result<std::pair<Card, std::vector<Card>>>> user_playlists(std::string) override {
            co_return std::pair{Card{.id = "liked", .owned = true}, playlists};
        }
        Task<Result<PlaylistInfo>> playlist(Card card) override {
            if (playlist_detail) {
                co_return *playlist_detail;
            }
            co_return co_await Service::playlist(std::move(card));
        }
        Task<Result<void>> collect_playlist(std::string id, bool on) override {
            collected_playlist_calls.emplace_back(std::move(id), on);
            co_return Result<void>{};
        }
        Task<Result<std::vector<Card>>> collected_playlists() override {
            co_return std::vector<Card>{};
        }
        Task<Result<void>> like(Track, bool) override {
            ++like_calls;
            co_await write;
            if (fail_writes) {
                co_return std::unexpected("write rejected");
            }
            co_return Result<void>{};
        }
        Task<Result<void>> delete_playlist(std::string id) override {
            deleted_playlists.push_back(id);
            co_await write;
            if (fail_writes) {
                co_return std::unexpected("write rejected");
            }
            std::erase_if(playlists, [&](const Card &card) {
                return card.id == id;
            });
            co_return Result<void>{};
        }
    };

    template <class P = Service>
    struct ModelRig {
        Loop loop;
        net::Http http;
        Config config;
        double clock = 100.0;
        P service;
        Service other;
        Env env{.loop = loop,
                .http = http,
                .providers = {service, other, other, other, other},
                .config = config,
                .redraw = [] {},
                .now =
                    [this] {
                        return clock;
                    }};
    };

    inline Track make_track(std::string id) {
        return {.id = std::move(id), .title = "Song", .artist = "Artist", .duration = 180};
    }

} // namespace lyren::test
