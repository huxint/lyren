#include "kugou/kugou_internal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <limits>
#include <ranges>
#include <unordered_set>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/i18n.hpp"
#include "core/log.hpp"
#include "core/time.hpp"

namespace lyren::kugou {

    using namespace detail;

    Task<Result<std::pair<Card, std::vector<Card>>>> Kugou::user_playlists(std::string) {
        Card liked{.source = Source::kugou, .commentable = false};
        std::vector<Card> playlists;
        StringHashMap<std::string> next_collected;
        co_await ok(co_await visit_playlists(client, [&](const Value &row, const std::string &id, int) {
            if (count(field(row, "source")) == 2) {
                return false;
            }
            const bool owned = playlist_row_owned(row, client.get("userid"));
            const bool is_pri = count(field(row, "is_pri")) != 0;
            const auto gid = playlist_row_gid(row);
            const std::string card_id = "account:" + id;
            if (!gid.empty() && !is_pri) {
                put_bounded(playlist_gids_, card_id, gid);
            }
            if (!owned && !gid.empty()) {
                put_bounded(next_collected, card_id, gid);
            }
            Card card{.source = Source::kugou,
                      .id = card_id,
                      .title = text(first(row, {"name", "listname"})),
                      .cover = text(first(row, {"pic", "img", "picurl"})),
                      .count = count(first(row, {"count", "songcount", "filecount"})),
                      .count_kind = Card::Count::songs,
                      .owned = owned,
                      .commentable = !is_pri && count(field(row, "is_def")) != 2 && !gid.empty(),
                      .collectable = !owned,
                      .hidden = owned ? std::optional<bool>(is_pri) : std::nullopt};
            if (card.owned && count(field(row, "is_def")) == 2 && liked.id.empty()) {
                liked = std::move(card);
            } else {
                playlists.push_back(std::move(card));
            }
            return false;
        }));
        collected_gids_ = std::move(next_collected);
        liked_list_id_ = liked.id;
        liked_session_gen_ = client.session_gen;
        co_return std::pair{std::move(liked), std::move(playlists)};
    }

    Task<Result<PlaylistInfo>> Kugou::playlist(Card card) {
        if (card.kind != CardKind::playlist) {
            co_return co_await Provider::playlist(std::move(card));
        }
        PlaylistInfo info;
        if (card.id.starts_with("top:")) {
            const std::string rank_id = card.id.substr(4);
            if (!numeric_id(rank_id)) {
                co_return std::unexpected("Invalid KuGou Music chart ID");
            }
            auto songs = co_await ok(co_await tracks(card));
            if (auto reply = co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/rank/info", {{"rankid", rank_id}, {"plat", "0"}, {"version", "9108"}}))) {
                if (auto parsed = parse_response(*reply)) {
                    const auto &data = response_data(*parsed);
                    info.title = text(data, "rankname");
                    info.cover = text(first(data, {"imgurl", "banner7url", "bannerurl"}));
                    auto intro = text(data, "intro");
                    std::erase(intro, '\r');
                    info.about = std::string(trim(intro));
                }
            }
            info.commentable = false;
            info.collectable = false;
            info.tracks = std::move(songs);
            info.count = static_cast<int>(info.tracks.size());
            co_return info;
        }
        if (card.id.starts_with("account:")) {
            const auto listid = co_await ok(account_list_id(card.id));
            bool commentable = false;
            bool owned = card.owned;
            if (auto found = co_await visit_playlists(client,
                                                      [&](const Value &row, std::string_view row_id, int) {
                                                          if (count(field(row, "source")) == 2 || row_id != listid) {
                                                              return false;
                                                          }
                                                          const auto owner = text(row, "list_create_userid");
                                                          owned = playlist_row_owned(row, client.get("userid"));
                                                          const bool is_pri = count(field(row, "is_pri")) != 0;
                                                          const auto gid = playlist_row_gid(row);
                                                          if (!gid.empty() && !is_pri) {
                                                              put_bounded(playlist_gids_, card.id, gid);
                                                              commentable = count(field(row, "is_def")) != 2;
                                                          }
                                                          if (owned) {
                                                              collected_gids_.erase(card.id);
                                                          } else if (!gid.empty()) {
                                                              put_bounded(collected_gids_, card.id, gid);
                                                          }
                                                          info.title = text(first(row, {"name", "listname"}));
                                                          info.cover = text(first(row, {"pic", "img", "picurl"}));
                                                          info.creator = text(first(row, {"list_create_username", "nickname"}));
                                                          info.creator_id = std::move(owner);
                                                          info.about = std::string(trim(text(row, "intro")));
                                                          if (owned) {
                                                              info.hidden = is_pri;
                                                          }
                                                          const auto &raw_tags = field(row, "tags");
                                                          if (raw_tags.is_array()) {
                                                              for (const auto &tag : array(raw_tags)) {
                                                                  auto name = text(tag.is_object() ? first(tag, {"tagname", "name"}) : tag);
                                                                  if (auto t = trim(name); !t.empty()) {
                                                                      info.tags.emplace_back(t);
                                                                  }
                                                              }
                                                          } else if (const auto raw = text(raw_tags); !raw.empty()) {
                                                              for (auto part : raw | std::views::split(',')) {
                                                                  if (auto t = trim(std::string_view(part)); !t.empty()) {
                                                                      info.tags.emplace_back(t);
                                                                  }
                                                              }
                                                          }
                                                          if (const auto &plays = first(row, {"playcount", "play_count"}); !plays.is_null()) {
                                                              info.play_count = std::max<int64_t>(0, static_cast<int64_t>(json::number(plays)));
                                                          }
                                                          if (const auto &saves = first(row, {"collectcount", "collect_count"}); !saves.is_null()) {
                                                              info.subscribed_count = std::max<int64_t>(0, static_cast<int64_t>(json::number(saves)));
                                                          }
                                                          info.count = count(first(row, {"count", "songcount", "filecount"}), -1);
                                                          return true;
                                                      });
                !found) {
                log::debug("kugou account playlist metadata skipped: {}", found.error());
            }
            card.owned = owned;
            auto songs = co_await ok(co_await tracks(card));
            info.commentable = commentable;
            info.collectable = !owned;
            if (!owned) {
                info.collected = true;
            }
            info.tracks = std::move(songs);
            if (info.cover.empty()) {
                if (auto it = std::ranges::find_if(info.tracks,
                                                   [](const Track &t) {
                                                       return !t.cover.empty();
                                                   });
                    it != info.tracks.end()) {
                    info.cover = it->cover;
                }
            }
            info.count = std::max(info.count, static_cast<int>(info.tracks.size()));
            co_return info;
        }
        if (!numeric_id(card.id)) {
            co_return std::unexpected("Invalid KuGou Music playlist ID");
        }
        auto songs = co_await ok(co_await tracks(card));
        if (auto reply = co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/special/info", {{"specialid", card.id}}))) {
            if (auto parsed = parse_response(*reply)) {
                const auto &data = response_data(*parsed);
                info.title = text(data, "specialname");
                info.cover = text(first(data, {"imgurl", "img"}));
                info.creator = text(data, "nickname");
                info.creator_id = text(data, "suid");
                info.about = std::string(trim(text(data, "intro")));
                for (const auto &tag : array(field(data, "tags"))) {
                    const auto name = text(tag, "tagname");
                    if (auto t = trim(name); !t.empty()) {
                        info.tags.emplace_back(t);
                    }
                }
                if (const auto &plays = field(data, "playcount"); !plays.is_null()) {
                    info.play_count = std::max<int64_t>(0, static_cast<int64_t>(json::number(plays)));
                }
                if (const auto &saves = field(data, "collectcount"); !saves.is_null()) {
                    info.subscribed_count = std::max<int64_t>(0, static_cast<int64_t>(json::number(saves)));
                }
                auto gid = text(data, "global_collection_id");
                if (gid.empty()) {
                    const auto slid = text(data, "slid");
                    if (parse_uint64(info.creator_id) && parse_uint64(slid)) {
                        gid = std::format("collection_3_{}_{}_0", info.creator_id, slid);
                    }
                }
                if (!gid.empty()) {
                    put_bounded(playlist_gids_, card.id, std::move(gid));
                }
                info.count = count(field(data, "songcount"), -1);
            }
        }
        info.commentable = true;
        info.collectable = !card.owned;
        info.tracks = std::move(songs);
        info.count = std::max(info.count, static_cast<int>(info.tracks.size()));
        co_return info;
    }

    Task<Result<std::string>> Kugou::resolve_liked_list_id() {
        if (liked_session_gen_ != client.session_gen || liked_list_id_.empty()) {
            co_await ok(co_await user_playlists({}));
        }
        if (liked_list_id_.empty()) {
            co_return std::unexpected("KuGou Music account has no liked songs playlist");
        }
        co_return liked_list_id_;
    }

    Task<Result<std::vector<std::string>>> Kugou::liked_ids(std::string) {
        const auto liked_id = co_await ok(co_await resolve_liked_list_id());
        auto songs = co_await ok(co_await tracks({.source = Source::kugou, .id = liked_id}));
        std::vector<std::string> ids;
        ids.reserve(songs.size());
        for (auto &song : songs) {
            ids.push_back(std::move(song.id));
        }
        co_return ids;
    }

    Task<Result<void>> Kugou::like(Track track, bool on) {
        const auto liked_id = co_await ok(co_await resolve_liked_list_id());
        co_return co_await edit_playlist(liked_id, std::move(track), on);
    }

    Task<Result<std::vector<Card>>> Kugou::collected_playlists() {
        auto [liked, playlists] = co_await ok(co_await user_playlists({}));
        std::erase_if(playlists, [](const Card &card) {
            return card.owned;
        });
        co_return std::move(playlists);
    }

    Task<Result<std::vector<Card>>> Kugou::collected_albums() {
        std::vector<Card> albums;
        co_await ok(co_await visit_playlists(client, [&](const Value &row, const std::string &, int) {
            if (count(field(row, "source")) != 2) {
                return false;
            }
            auto album_id = text(first(row, {"list_create_listid", "list_create_gid"}));
            if (!numeric_id(album_id) || album_id == "0") {
                return false;
            }
            const int songs = count(first(row, {"count", "songcount", "filecount"}));
            std::string subtitle = text(first(row, {"list_create_username", "author_name", "singername"}));
            if (subtitle.empty()) {
                const auto &auth = field(row, "authors");
                if (auth.is_array()) {
                    for (const auto &a : auth.get_array()) {
                        if (const auto name = trimmed(text(first(a, {"author_name", "name"}))); !name.empty()) {
                            if (!subtitle.empty()) {
                                subtitle += " / ";
                            }
                            subtitle += name;
                        }
                    }
                } else {
                    subtitle = text(auth);
                }
            }
            albums.push_back({.kind = CardKind::album,
                              .source = Source::kugou,
                              .id = std::move(album_id),
                              .title = text(first(row, {"name", "listname"})),
                              .subtitle = std::move(subtitle),
                              .cover = text(first(row, {"pic", "img", "picurl"})),
                              .count = songs,
                              .count_kind = songs > 0 ? Card::Count::songs : Card::Count::none,
                              .commentable = true});
            return false;
        }));
        co_return albums;
    }

    Task<Result<void>> Kugou::collect(std::string id, bool on) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        const std::string album_id = co_await ok(co_await resolve_album_id(id));
        if (!on) {
            std::string listid;
            const bool found = co_await ok(co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int) {
                if (count(field(row, "source")) != 2) {
                    return false;
                }
                if (text(row, "list_create_listid") != album_id && text(row, "list_create_gid") != album_id) {
                    return false;
                }
                listid = std::string(row_id);
                return true;
            }));
            if (!found || listid.empty()) {
                co_return std::unexpected("Saved album not found in KuGou Music library");
            }
            Value body{{"listid", parse_uint64(listid)}, {"total_ver", 0}, {"type", 1}};
            co_return co_await client.write_cloud("https://gateway.kugou.com/v2/delete_list", json::write(body), true);
        }
        auto info = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/album/info", {{"albumid", album_id}})))));
        const auto &data = response_data(info);
        auto name = text(data, "albumname");
        const auto singerid = text(data, "singerid");
        if (name.empty()) {
            co_return std::unexpected("KuGou Music returned incomplete album details");
        }
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"userid", client.get("userid")},
                   {"token", client.get("token")},
                   {"total_ver", 0},
                   {"name", std::move(name)},
                   {"type", 1},
                   {"source", 2},
                   {"is_pri", 0},
                   {"list_create_userid", parse_uint64(singerid)},
                   {"list_create_listid", parse_uint64(album_id)},
                   {"list_create_gid", album_id},
                   {"from_shupinmv", 0}};
        (void)co_await ok(parse_response(
            co_await ok(co_await client.send(
                request("https://gateway.kugou.com/cloudlist.service/v5/add_list", query, json::write(body), client.sign_salt(), client.headers(query)), net::Retry::never)),
            true));
        co_return Result<void>{};
    }

    Task<Result<Card>> Kugou::create_playlist(std::string name, bool hidden) {
        co_await ok(co_await client.ensure_account());
        auto query = client.common();
        query.insert({{"last_time", query.at("clienttime")}, {"last_area", "gztx"}, {"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"userid", client.get("userid")}, {"token", client.get("token")}, {"total_ver", 0},    {"name", name}, {"type", 0}, {"source", 1},
                   {"is_pri", hidden ? 1 : 0},       {"list_create_gid", ""},        {"from_shupinmv", 0}};
        auto parsed = co_await ok(parse_response(
            co_await ok(co_await client.send(
                request("https://gateway.kugou.com/cloudlist.service/v5/add_list", query, json::write(body), client.sign_salt(), client.headers(query)), net::Retry::never)),
            true));
        const auto &data = field(parsed, "data");
        auto listid = text(first(field(data, "info"), {"listid", "list_id"}));
        if (listid.empty()) {
            listid = text(first(data, {"listid", "list_id"}));
        }
        if (!parse_uint64(listid)) {
            co_return std::unexpected("KuGou Music returned no playlist ID for the new playlist");
        }
        const std::string card_id = "account:" + listid;
        collected_gids_.erase(card_id);
        playlist_gids_.erase(card_id);
        co_return Card{.source = Source::kugou, .id = card_id, .title = std::move(name), .count_kind = Card::Count::songs, .owned = true, .commentable = false, .hidden = hidden};
    }

    Task<Result<void>> Kugou::update_playlist(std::string id, PlaylistUpdate update) {
        const auto listid = co_await ok(account_list_id(id));
        Value body;
        const bool found = co_await ok(co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int version) {
            if (count(field(row, "source")) == 2 || row_id != listid) {
                return false;
            }
            body = Value{{"total_ver", version},
                         {"listid", parse_uint64(listid)},
                         {"type", count(field(row, "type"))},
                         {"sort", count(field(row, "sort"))},
                         {"name", std::move(update.name)}};
            if (const auto &tags = field(row, "tags"); !tags.is_null()) {
                body["tags"] = text(tags);
            }
            if (update.about) {
                body["intro"] = std::move(*update.about);
            } else if (const auto &intro = field(row, "intro"); !intro.is_null()) {
                body["intro"] = text(intro);
            }
            return true;
        }));
        if (!found) {
            co_return std::unexpected("KuGou Music playlist not found");
        }
        co_return co_await client.write_cloud("https://gateway.kugou.com/v1/modify_list", json::write(body), false);
    }

    Task<Result<void>> Kugou::delete_playlist(std::string id) {
        const auto listid = co_await ok(account_list_id(id));
        co_await ok(co_await client.ensure_account());
        const Value body{{"listid", parse_uint64(listid)}, {"total_ver", 0}, {"type", 1}};
        auto res = co_await client.write_cloud("https://gateway.kugou.com/v2/delete_list", json::write(body), true);
        if (res) {
            collected_gids_.erase(id);
            playlist_gids_.erase(id);
        }
        co_return res;
    }

    Task<Result<void>> Kugou::edit_playlist(std::string id, std::vector<Track> tracks, bool add) {
        const auto listid = co_await ok(account_list_id(id));
        if (!logged_in()) {
            co_return std::unexpected("Sign in to KuGou Music and try again");
        }
        if (tracks.empty()) {
            co_return Result<void>{};
        }
        co_await ok(co_await client.ensure_device());
        if (add) {
            Value::array_t data;
            data.reserve(tracks.size());
            for (const auto &track : tracks) {
                auto hash = hash_id(track.id);
                if (hash.empty()) {
                    co_return std::unexpected("Invalid KuGou Music song hash");
                }
                std::string name = track.artist.empty() ? track.title : track.artist + " - " + track.title;
                data.emplace_back(Value{{"number", 1},
                                        {"name", std::move(name)},
                                        {"hash", lower_hash(std::move(hash))},
                                        {"size", 0},
                                        {"sort", 0},
                                        {"timelen", static_cast<uint64_t>(track.duration) * 1000},
                                        {"bitrate", 0},
                                        {"album_id", parse_uint64(track.album_id)},
                                        {"mixsongid", parse_uint64(track.media)}});
            }
            auto query = client.common();
            query.insert({{"last_time", query.at("clienttime")}, {"last_area", "gztx"}, {"userid", client.get("userid")}, {"token", client.get("token")}});
            Value body{{"userid", client.get("userid")}, {"token", client.get("token")}, {"listid", std::string(listid)}, {"list_ver", 0}, {"type", 0}, {"slow_upload", 1},
                       {"scene", "false;null"},          {"data", std::move(data)}};
            auto reply = co_await ok(co_await client.send(
                request("https://gateway.kugou.com/cloudlist.service/v6/add_song", query, json::write(body), client.sign_salt(), client.headers(query)), net::Retry::never));
            (void)co_await ok(parse_response(reply, true));
            co_return Result<void>{};
        }
        StringHashSet targets;
        targets.reserve(tracks.size());
        for (const auto &track : tracks) {
            if (auto hash = hash_id(track.id); !hash.empty()) {
                targets.insert(std::move(hash));
            }
        }
        auto entries = co_await ok(co_await account_playlist_entries(listid));
        Value::array_t fileids;
        std::unordered_set<uint64_t> seen_fileids;
        StringHashSet matched_targets;
        std::vector<size_t> unmatched_entries;
        auto take = [&](const PlaylistEntry &entry) -> Result<void> {
            if (!entry.fileid) {
                return std::unexpected("KuGou Music returned no playlist entry ID for this song");
            }
            if (seen_fileids.insert(entry.fileid).second) {
                fileids.emplace_back(Value{{"fileid", entry.fileid}});
            }
            return {};
        };
        for (size_t i = 0; i < entries.size(); ++i) {
            if (targets.contains(entries[i].hash)) {
                co_await ok(take(entries[i]));
                matched_targets.insert(entries[i].hash);
            } else {
                unmatched_entries.push_back(i);
            }
        }
        // Quality or retired hashes in playlist entries may resolve to a canonical Track::id via metadata().
        if (matched_targets.size() < targets.size() && !unmatched_entries.empty()) {
            std::vector<std::string> hashes;
            hashes.reserve(unmatched_entries.size());
            for (size_t idx : unmatched_entries) {
                hashes.push_back(entries[idx].hash);
            }
            auto resolved = co_await ok(co_await metadata(hashes, 0, true));
            for (size_t i = 0; i < resolved.size(); ++i) {
                if (!resolved[i].id.empty() && targets.contains(resolved[i].id)) {
                    co_await ok(take(entries[unmatched_entries[i]]));
                }
            }
        }
        if (fileids.empty()) {
            co_return Result<void>{};
        }
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"listid", std::string(listid)}, {"userid", client.get("userid")}, {"token", client.get("token")}, {"type", 0}, {"list_ver", 0}, {"data", std::move(fileids)}};
        auto reply = co_await ok(co_await client.send(
            request("https://gateway.kugou.com/v4/delete_songs", query, json::write(body), client.sign_salt(), client.headers(query, "cloudlist.service.kugou.com")),
            net::Retry::never));
        (void)co_await ok(parse_response(reply, true));
        co_return Result<void>{};
    }

    Task<Result<std::vector<Track>>> Kugou::daily_songs() {
        co_await ok(co_await client.ensure_account());
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"platform", "android"}, {"userid", client.get("userid")}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/everyday_song_recommend", query, json::write(body),
                                                                                          client.sign_salt(), client.headers(query, "everydayrec.service.kugou.com")))),
                                                 true));
        auto hashes = co_await ok(hashes_in(field(field(parsed, "data"), "song_list")));
        co_return co_await resolve_tracks(hashes);
    }

    Task<Result<void>> Kugou::collect_playlist(std::string id, bool on) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        if (!on) {
            std::string listid;
            if (id.starts_with("account:")) {
                listid = co_await ok(account_list_id(id));
            } else {
                if (!numeric_id(id)) {
                    co_return std::unexpected("Invalid KuGou Music playlist ID");
                }
                auto info = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/special/info", {{"specialid", id}})))));
                const auto &data = response_data(info);
                const auto suid = text(data, "suid"), slid = text(data, "slid");
                if (!parse_uint64(slid)) {
                    co_return std::unexpected("KuGou Music returned incomplete playlist details");
                }
                const bool found = co_await ok(co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int) {
                    if (count(field(row, "source")) == 2 || playlist_row_owned(row, client.get("userid"))) {
                        return false;
                    }
                    const auto row_suid = text(row, "list_create_userid"), row_slid = text(row, "list_create_listid");
                    if (row_slid != slid || (!suid.empty() && !row_suid.empty() && row_suid != suid)) {
                        return false;
                    }
                    listid = std::string(row_id);
                    return true;
                }));
                if (!found || listid.empty()) {
                    co_return std::unexpected("Collected playlist not found in KuGou Music library");
                }
            }
            Value body{{"listid", parse_uint64(listid)}, {"total_ver", 0}, {"type", 1}};
            auto res = co_await client.write_cloud("https://gateway.kugou.com/v2/delete_list", json::write(body), true);
            if (res) {
                const std::string card_id = "account:" + listid;
                collected_gids_.erase(card_id);
                playlist_gids_.erase(card_id);
            }
            co_return res;
        }
        if (!numeric_id(id)) {
            co_return std::unexpected("Invalid KuGou Music playlist ID");
        }
        auto info = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/special/info", {{"specialid", std::move(id)}})))));
        const auto &data = response_data(info);
        const auto name = text(data, "specialname"), suid = text(data, "suid"), slid = text(data, "slid");
        auto gid = text(data, "global_collection_id");
        if (gid.empty() && parse_uint64(suid) && parse_uint64(slid)) {
            gid = std::format("collection_3_{}_{}_0", suid, slid);
        }
        if (name.empty() || !parse_uint64(suid) || !parse_uint64(slid) || gid.empty()) {
            co_return std::unexpected("KuGou Music returned incomplete playlist details");
        }
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"userid", client.get("userid")},
                   {"token", client.get("token")},
                   {"total_ver", 0},
                   {"name", std::move(name)},
                   {"type", 1},
                   {"source", 1},
                   {"is_pri", 0},
                   {"list_create_userid", parse_uint64(suid)},
                   {"list_create_listid", parse_uint64(slid)},
                   {"list_create_gid", std::move(gid)},
                   {"from_shupinmv", 0}};
        (void)co_await ok(parse_response(
            co_await ok(co_await client.send(
                request("https://gateway.kugou.com/cloudlist.service/v5/add_list", query, json::write(body), client.sign_salt(), client.headers(query)), net::Retry::never)),
            true));
        co_return Result<void>{};
    }

    Task<Result<void>> Kugou::reorder_playlist(std::string id, std::vector<Track> tracks) {
        const auto listid = co_await ok(account_list_id(id));
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto snapshot = co_await ok(co_await account_playlist_snapshot(listid));
        int list_ver = snapshot.list_ver;
        if (list_ver == 0) {
            (void)co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int) {
                if (count(field(row, "source")) == 2 || row_id != listid) {
                    return false;
                }
                list_ver = count(field(row, "list_ver"));
                return true;
            });
        }
        std::vector<std::string> targets;
        targets.reserve(tracks.size());
        for (const auto &track : tracks) {
            targets.push_back(hash_id(track.id));
        }
        constexpr size_t unmatched = std::numeric_limits<size_t>::max();
        std::vector<size_t> matched(targets.size(), unmatched);
        std::vector<bool> used(snapshot.entries.size(), false);
        bool has_unmatched_target = false;
        for (size_t pos = 0; pos < targets.size(); ++pos) {
            if (targets[pos].empty()) {
                continue;
            }
            for (size_t i = 0; i < snapshot.entries.size(); ++i) {
                if (!used[i] && snapshot.entries[i].hash == targets[pos]) {
                    used[i] = true;
                    matched[pos] = i;
                    break;
                }
            }
            if (matched[pos] == unmatched) {
                has_unmatched_target = true;
            }
        }
        // Quality or retired hashes in playlist entries may resolve to a canonical Track::id via metadata().
        if (has_unmatched_target) {
            std::vector<size_t> unused_entries;
            std::vector<std::string> unused_hashes;
            for (size_t i = 0; i < snapshot.entries.size(); ++i) {
                if (!used[i]) {
                    unused_entries.push_back(i);
                    unused_hashes.push_back(snapshot.entries[i].hash);
                }
            }
            if (!unused_hashes.empty()) {
                auto resolved = co_await ok(co_await metadata(unused_hashes, 0, true));
                for (size_t pos = 0; pos < targets.size(); ++pos) {
                    if (matched[pos] != unmatched || targets[pos].empty()) {
                        continue;
                    }
                    for (size_t k = 0; k < resolved.size(); ++k) {
                        const size_t idx = unused_entries[k];
                        if (!used[idx] && !resolved[k].id.empty() && resolved[k].id == targets[pos]) {
                            used[idx] = true;
                            matched[pos] = idx;
                            break;
                        }
                    }
                }
            }
        }
        Value::array_t data;
        data.reserve(snapshot.entries.size());
        uint64_t sort = 0;
        for (size_t idx : matched) {
            if (idx == unmatched) {
                continue;
            }
            if (!snapshot.entries[idx].fileid) {
                co_return std::unexpected("KuGou Music returned no playlist entry ID for this song");
            }
            data.emplace_back(Value{{"fileid", snapshot.entries[idx].fileid}, {"sort", sort++}});
        }
        if (data.empty()) {
            co_return Result<void>{};
        }
        for (size_t i = 0; i < snapshot.entries.size(); ++i) {
            if (!used[i] && snapshot.entries[i].fileid) {
                data.emplace_back(Value{{"fileid", snapshot.entries[i].fileid}, {"sort", sort++}});
            }
        }
        Value body{{"listid", parse_uint64(listid)}, {"list_ver", list_ver}, {"type", 0}, {"data", std::move(data)}};
        co_return co_await client.write_cloud("https://gateway.kugou.com/v1/modify_song_sort", json::write(body), false);
    }

    Task<Result<std::vector<Track>>> Kugou::similar(std::string id) {
        const auto mixsongid = co_await ok(co_await resolve_song_mixsongid(std::move(id)));
        client.ensure_mid();
        const auto &prof = client.profile();
        auto query = client.common();
        const auto now_ms = unix_timestamp<std::chrono::milliseconds>();
        Value body{{"platform", "ios"},
                   {"clientver", prof.clientver_num},
                   {"clienttime", now_ms},
                   {"userid", logged_in() ? parse_uint64(client.get("userid")) : 0},
                   {"client_playlist", Value::array_t{}},
                   {"source_type", 2},
                   {"playlist_ver", 2},
                   {"area_code", 1},
                   {"appid", prof.appid_num},
                   {"key", client.params_key(query, std::to_string(now_ms))},
                   {"mid", client.get("mid")},
                   {"recommend_source", Value::array_t{Value{{"ID", parse_uint64(mixsongid)}}}}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/recommend", query, json::write(body), prof.android_salt,
                                                                                          client.headers(query, "songlistairec.kugou.com")))),
                                                 true));
        auto hashes = co_await ok(hashes_in(field(field(parsed, "data"), "song_list")));
        co_return co_await resolve_tracks(hashes);
    }

    static Task<Result<Value>> personal_fm_call(Client &client, std::string_view action, std::string_view hash, uint64_t songid) {
        client.ensure_mid();
        const auto &prof = client.profile();
        auto query = client.common();
        const auto now_ms = unix_timestamp<std::chrono::milliseconds>();
        Value body{{"appid", prof.appid_num},
                   {"clienttime", now_ms},
                   {"mid", client.get("mid")},
                   {"action", std::string(action)},
                   {"recommend_source_locked", 0},
                   {"song_pool_id", 0},
                   {"callerid", 0},
                   {"m_type", 1},
                   {"platform", "ios"},
                   {"area_code", 1},
                   {"remain_songcnt", 0},
                   {"clientver", prof.clientver_num},
                   {"is_overplay", 0},
                   {"mode", "normal"},
                   {"key", client.params_key(query, std::to_string(now_ms))}};
        if (!hash.empty()) {
            body["hash"] = lower_hash(std::string(hash));
        }
        if (songid > 0) {
            body["songid"] = songid;
        }
        if (client.logged_in()) {
            body["userid"] = client.get("userid");
            body["kguid"] = client.get("userid");
            body["token"] = client.get("token");
        }
        co_return parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v2/personal_recommend", query, json::write(body), prof.android_salt,
                                                                          client.headers(query, "persnfm.service.kugou.com")),
                                                                  action == "play" ? net::Retry::network : net::Retry::never)),
                                 true);
    }

    Task<Result<std::vector<Track>>> Kugou::heartbeat(std::string id, std::string pid) {
        const auto mixsongid = co_await ok(co_await resolve_song_mixsongid(std::move(id)));
        Value::array_t client_playlist;
        if (logged_in()) {
            std::string liked_card = std::move(pid);
            if (liked_card.empty()) {
                if (auto resolved = co_await resolve_liked_list_id()) {
                    liked_card = std::move(*resolved);
                }
            }
            if (auto listid = account_list_id(liked_card)) {
                if (auto entries = co_await account_playlist_entries(*listid)) {
                    for (size_t i = 0; i < entries->size() && i < 30; ++i) {
                        client_playlist.emplace_back(Value{{"hash", lower_hash((*entries)[i].hash)}});
                    }
                }
            }
        }
        client.ensure_mid();
        const auto &prof = client.profile();
        auto query = client.common();
        const auto now_ms = unix_timestamp<std::chrono::milliseconds>();
        Value body{{"platform", "ios"},
                   {"clientver", prof.clientver_num},
                   {"clienttime", now_ms},
                   {"userid", logged_in() ? parse_uint64(client.get("userid")) : 0},
                   {"client_playlist", std::move(client_playlist)},
                   {"source_type", 2},
                   {"playlist_ver", 2},
                   {"area_code", 1},
                   {"appid", prof.appid_num},
                   {"key", client.params_key(query, std::to_string(now_ms))},
                   {"mid", client.get("mid")},
                   {"recommend_source", Value::array_t{Value{{"ID", parse_uint64(mixsongid)}}}}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/recommend", query, json::write(body), prof.android_salt,
                                                                                          client.headers(query, "songlistairec.kugou.com")))),
                                                 true));
        auto hashes = co_await ok(hashes_in(field(field(parsed, "data"), "song_list")));
        co_return co_await resolve_tracks(hashes);
    }

    Task<Result<std::vector<Track>>> Kugou::fm(std::string_view) {
        auto parsed = co_await ok(co_await personal_fm_call(client, "play", {}, 0));
        auto hashes = co_await ok(hashes_in(field(field(parsed, "data"), "song_list")));
        co_return co_await resolve_tracks(hashes);
    }

    Task<Result<void>> Kugou::fm_trash(Track track) {
        const auto hash = hash_id(track.id);
        if (hash.empty()) {
            co_return std::unexpected("Invalid KuGou Music song hash");
        }
        co_return (co_await personal_fm_call(client, "garbage", hash, parse_uint64(track.mid))).transform([](const auto &) {});
    }

    Task<Result<std::vector<Dislike>>> Kugou::dislikes(DislikeKind kind) {
        if (kind == DislikeKind::style) {
            co_return std::vector<Dislike>{};
        }
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        std::vector<Dislike> out;
        const bool singer = kind == DislikeKind::artist;
        const std::string_view label = singer ? "singer" : "song";
        const int source = singer ? 4 : 3;
        for (int page = 1; page <= 50; ++page) {
            auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"clienttime", unix_timestamp()}, {"token", client.get("token")}}), false, true));
            auto query = client.common();
            query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
            Value body{{"userid", parse_uint64(client.get("userid"))}, {"source", source}, {"label", std::string(label)}, {"p", std::move(p)}, {"page", page}, {"pagesize", 100}};
            auto hdrs = client.headers(query);
            hdrs.emplace_back("KG-TID: 473");
            auto parsed = co_await ok(parse_response(
                co_await ok(co_await client.send(request("https://relationuser.kugou.com/v2/get_list_items", query, json::write(body), client.sign_salt(), std::move(hdrs)))),
                true));
            const auto &data = field(parsed, "data");
            const auto total = count(field(data, "total"));
            const auto rows = array(field(data, "items"));
            if (rows.empty()) {
                break;
            }
            for (const auto &row : rows) {
                auto id = text(row, singer ? "singer_k" : "song_k");
                if (!singer) {
                    id = hash_id(std::move(id));
                }
                if (id.empty()) {
                    continue;
                }
                std::string name;
                if (auto meta = parse_json(text(row, singer ? "singer_v" : "song_v"))) {
                    name = text(*meta, "n");
                }
                out.push_back({.id = std::move(id), .name = std::move(name), .id_type = source, .source = Source::kugou, .kind = kind});
            }
            if (static_cast<int>(out.size()) >= total || rows.size() < 100) {
                break;
            }
        }
        co_return out;
    }

    Task<Result<void>> Kugou::set_dislike(Dislike item, bool on) {
        if (item.kind == DislikeKind::style) {
            co_return std::unexpected("KuGou Music supports song and artist exclusions only");
        }
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        const bool singer = item.kind == DislikeKind::artist;
        const std::string_view label = singer ? "singer" : "song";
        const int source = singer ? 4 : 3;
        std::string key = singer ? std::move(item.id) : lower_hash(hash_id(std::move(item.id)));
        if (key.empty()) {
            co_return std::unexpected("Invalid KuGou Music exclusion item");
        }
        const std::string ts = std::to_string(unix_timestamp());
        Value v_json{{"n", std::move(item.name)}, {"t", ts}};
        if (!singer) {
            v_json["m"] = "";
        }
        auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"clienttime", unix_timestamp()}, {"token", client.get("token")}}), false, true));
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"userid", parse_uint64(client.get("userid"))},
                   {"source", source},
                   {"label", std::string(label)},
                   {"items", Value::array_t{Value{{"k", std::move(key)}, {"v", json::write(v_json)}}}},
                   {"action", on ? "add" : "delete"},
                   {"p", std::move(p)}};
        auto hdrs = client.headers(query);
        hdrs.emplace_back("KG-TID: 473");
        (void)co_await ok(
            parse_response(co_await ok(co_await client.send(
                               request("https://relationuser.kugou.com/v1/edit_list_items", query, json::write(body), client.sign_salt(), std::move(hdrs)), net::Retry::never)),
                           true));
        co_return Result<void>{};
    }

    Task<Result<void>> Kugou::follow(std::string artist, bool on) {
        const auto singerid = parse_uint64(artist);
        if (!singerid) {
            co_return std::unexpected("Invalid KuGou Music artist ID");
        }
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        const auto now = unix_timestamp();
        const std::string temp_key = crypto::random_string(16, "0123456789abcdefghijklmnopqrstuvwxyz");
        const std::string aes_key = crypto::md5_hex(temp_key);
        const std::string_view iv = std::string_view(aes_key).substr(16, 16);
        const Value inner = on ? Value{{"singerid", singerid}, {"token", client.get("token")}} : Value{{"singerid", std::move(artist)}, {"token", client.get("token")}};
        const std::string encrypted = encoding::hex(crypto::aes_cbc_encrypt(aes_key, iv, json::write(inner)));
        auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"clienttime", now}, {"key", temp_key}}), false, false));
        auto query = client.common();
        query["clienttime"] = std::to_string(now);
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"plat", 0},
                   {"userid", parse_uint64(client.get("userid"))},
                   {"singerid", on ? Value(singerid) : Value(std::to_string(singerid))},
                   {"source", 7},
                   {"p", std::move(p)},
                   {"params", encrypted}};
        const std::string url = on ? "https://gateway.kugou.com/followservice/v3/follow_singer" : "https://gateway.kugou.com/followservice/v3/unfollow_singer";
        (void)co_await ok(
            parse_response(co_await ok(co_await client.send(request(url, query, json::write(body), client.sign_salt(), client.headers(query)), net::Retry::never)), true));
        co_return Result<void>{};
    }

    Task<Result<std::vector<Card>>> Kugou::followed_artists() {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        const auto now = unix_timestamp();
        auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"clienttime", now}, {"token", client.get("token")}}), true, true));
        auto query = client.common();
        query["clienttime"] = std::to_string(now);
        query["plat"] = "1";
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"merge", 2},   {"need_iden_type", 1}, {"ext_params", "k_pic,jumptype,singerid,score"}, {"userid", client.get("userid")}, {"type", 0},
                   {"id_type", 0}, {"p", std::move(p)}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v4/follow_list", query, json::write(body), client.sign_salt(),
                                                                                          client.headers(query, "relationuser.kugou.com")))),
                                                 true));
        const auto &data = response_data(parsed);
        const auto &rows = field(data, "lists").is_array() ? field(data, "lists") : field(data, "list");
        std::vector<Card> out;
        for (const auto &row : array(rows)) {
            const auto sid = text(first(row, {"singerid", "singer_id", "AuthorId"}));
            if (sid.empty() || sid == "0") {
                continue;
            }
            out.push_back({.kind = CardKind::artist,
                           .source = Source::kugou,
                           .id = sid,
                           .title = text(first(row, {"nickname", "singername", "name"})),
                           .cover = text(first(row, {"pic", "k_pic", "imgurl"})),
                           .commentable = false});
        }
        co_return out;
    }

    Task<Result<Profile>> Kugou::profile(std::string uid) {
        co_await ok(co_await client.ensure_account());
        const std::string target = uid.empty() ? client.get("userid") : std::move(uid);
        if (target != client.get("userid")) {
            co_return std::unexpected("KuGou Music supports viewing the signed-in account profile only");
        }
        co_await ok(co_await client.ensure_device());
        const auto now = unix_timestamp();
        auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"token", client.get("token")}, {"clienttime", now}}), true, true));
        auto query = client.common();
        query["clienttime"] = std::to_string(now);
        query["plat"] = "1";
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"visit_time", now}, {"usertype", 1}, {"p", std::move(p)}, {"userid", parse_uint64(target)}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v3/get_my_info", query, json::write(body), client.sign_salt(),
                                                                                          client.headers(query, "usercenter.kugou.com")))),
                                                 true));
        const auto &d = response_data(parsed);
        Profile out{.id = target,
                    .name = text(first(d, {"nickname", "username"})),
                    .avatar = text(first(d, {"pic", "avatar"})),
                    .background = text(first(d, {"bg_pic", "background"})),
                    .signature = text(first(d, {"descri", "intro", "signature"})),
                    .location = text(first(d, {"city", "province"})),
                    .follows = count(first(d, {"follows", "follow_count"}), -1),
                    .fans = count(first(d, {"fans", "fans_count"}), -1),
                    .vip = count(first(d, {"vip_type", "is_vip"})) > 0};
        if (!out.vip && (co_await concept_vip(client)).value_or(false)) {
            out.vip = true;
        }
        if (const auto reg = parse_uint64(text(d, "reg_time")); reg > 0 && now > static_cast<int64_t>(reg)) {
            out.days = static_cast<int>((now - static_cast<int64_t>(reg)) / 86400);
        }
        if (out.name.empty() && target == client.get("userid")) {
            out.name = client.get("nickname");
        }
        if (out.avatar.empty() && target == client.get("userid")) {
            out.avatar = client.get("avatar");
        }
        co_return out;
    }

    Task<Result<Ranking>> Kugou::ranking(std::string uid, bool all_time) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        const auto now = unix_timestamp();
        auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"clienttime", now}, {"token", client.get("token")}}), true, true));
        auto query = client.common();
        query["clienttime"] = std::to_string(now);
        query["plat"] = "0";
        const std::string target = uid.empty() ? client.get("userid") : std::move(uid);
        Value body{{"t_userid", target}, {"userid", client.get("userid")}, {"list_type", all_time ? 1 : 0}, {"area_code", 1}, {"cover", 2}, {"p", std::move(p)}};
        auto parsed = co_await ok(parse_response(
            co_await ok(co_await client.send(request("https://listenservice.kugou.com/v2/get_list", query, json::write(body), client.sign_salt(), client.headers(query)))), true));
        const auto &data = response_data(parsed);
        const auto rows = array(field(data, "lists").is_array() ? field(data, "lists") : field(data, "list"));
        std::vector<std::string> hashes;
        std::vector<int> plays;
        hashes.reserve(rows.size());
        plays.reserve(rows.size());
        for (const auto &row : rows) {
            const auto &song = field(row, "song").is_object() ? field(row, "song") : row;
            auto h = hash_id(text(first(song, {"hash", "filehash", "Hash", "hash_128"})));
            if (h.empty()) {
                h = hash_id(text(field(song, "audio_info"), "hash"));
            }
            if (h.empty()) {
                continue;
            }
            hashes.push_back(std::move(h));
            plays.push_back(std::max(0, count(first(row, {"pc", "play_count", "num", "count"}))));
        }
        Ranking out;
        if (hashes.empty()) {
            co_return out;
        }
        auto tracks = co_await ok(co_await metadata(hashes, 0, true));
        const int top = std::ranges::max(plays);
        out.tracks.reserve(tracks.size());
        out.plays.reserve(tracks.size());
        out.scores.reserve(tracks.size());
        for (size_t i = 0; i < tracks.size() && i < plays.size(); ++i) {
            if (tracks[i].id.empty()) {
                continue;
            }
            out.tracks.push_back(std::move(tracks[i]));
            out.plays.push_back(plays[i]);
            out.scores.push_back(top > 0 ? std::clamp(plays[i] * 100 / top, 1, 100) : 0);
        }
        co_return out;
    }

    Task<Result<std::vector<Track>>> Kugou::recent_plays() {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"token", client.get("token")}, {"userid", parse_uint64(client.get("userid"))}, {"source_classify", "app"}, {"to_subdivide_sr", 1}};
        auto parsed = co_await ok(parse_response(
            co_await ok(co_await client.send(request("https://gateway.kugou.com/playhistory/v1/get_songs", query, json::write(body), client.sign_salt(), client.headers(query)))),
            true));
        const auto &data = response_data(parsed);
        const auto rows = array(field(data, "songs").is_array() ? field(data, "songs") : field(data, "list"));
        struct RecentEntry {
            std::string hash;
            uint64_t played_at = 0;
        };
        std::vector<RecentEntry> entries;
        entries.reserve(rows.size());
        for (const auto &row : rows) {
            // op=0 marks a deletion tombstone in KuGou's playhistory log.
            if (!field(row, "op").is_null() && count(field(row, "op"), -1) == 0) {
                continue;
            }
            const auto &info = field(row, "info").is_object() ? field(row, "info") : row;
            auto h = hash_id(text(first(info, {"hash", "filehash", "Hash"})));
            if (!h.empty()) {
                entries.push_back({std::move(h), parse_uint64(text(row, "ot"))});
            }
        }
        if (entries.empty()) {
            co_return std::vector<Track>{};
        }
        std::ranges::stable_sort(entries, [](const RecentEntry &a, const RecentEntry &b) {
            return a.played_at > b.played_at;
        });
        std::vector<std::string> hashes;
        hashes.reserve(std::min<size_t>(entries.size(), 200));
        for (auto &entry : entries) {
            if (hashes.size() == 200) {
                break;
            }
            hashes.push_back(std::move(entry.hash));
        }
        co_return co_await resolve_tracks(hashes);
    }

    Task<void> Kugou::report_play(std::string id, std::string, int) {
        if (!logged_in()) {
            co_return;
        }
        const auto canonical = hash_id(id);
        std::string mixsong;
        if (!canonical.empty()) {
            if (auto it = mixsong_ids_.find(canonical); it != mixsong_ids_.end()) {
                mixsong = it->second;
            }
        }
        if (mixsong.empty()) {
            auto resolved = co_await resolve_song_mixsongid(std::move(id));
            if (!resolved) {
                co_return;
            }
            mixsong = std::move(*resolved);
        }
        const uint64_t mxid = parse_uint64(mixsong);
        if (!mxid) {
            co_return;
        }
        if (auto ready = co_await client.ensure_device(); !ready) {
            co_return;
        }
        auto query = client.common();
        query["plat"] = "3";
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"songs", Value::array_t{Value{{"mxid", mxid}, {"op", 1}, {"ot", unix_timestamp()}, {"pc", 1}}}},
                   {"token", client.get("token")},
                   {"userid", parse_uint64(client.get("userid"))}};
        (void)co_await client.send(request("https://gateway.kugou.com/playhistory/v1/upload_songs", query, json::write(body), client.sign_salt(), client.headers(query)),
                                   net::Retry::never);
    }

    Task<Result<CloudPage>> Kugou::cloud() {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        const auto &prof = client.profile();
        CloudPage out;
        for (int page = 1; page <= 50; ++page) {
            const std::string secret = crypto::random_string(6, "0123456789abcdefghijklmnopqrstuvwxyz");
            const std::string digest = crypto::md5_hex(secret);
            const std::string_view dv(digest);
            const std::string plain = json::write(Value{{"page", page}, {"pagesize", 100}, {"getkmr", 1}});
            const std::string encrypted = crypto::aes_cbc_encrypt(dv.substr(0, 16), dv.substr(16, 16), plain);
            auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"aes", secret}, {"uid", parse_uint64(client.get("userid"))}, {"token", client.get("token")}}), true, false));
            const std::string now = std::to_string(unix_timestamp());
            Params query{{"clienttime", now}, {"mid", client.get("mid")}, {"clientver", std::string(prof.clientver)}, {"appid", std::string(prof.appid)}, {"p", std::move(p)}};
            query["key"] = client.params_key(query, now);
            auto reply = co_await ok(co_await client.send(request("https://mcloudservice.kugou.com/v1/get_list", query, encrypted, {},
                                                                  {"User-Agent: Android712-AndroidPhone-11451-376-0-FeeCacheUpdate-wifi"}, "application/octet-stream")));
            auto decrypted = co_await ok(decrypt_cloud_response(reply, secret));
            auto parsed = co_await ok(parse_response(decrypted, true));
            const auto &data = response_data(parsed);
            if (page == 1) {
                const auto max_sz = static_cast<uint64_t>(std::max(0.0, json::number(first(data, {"max_size", "total_size"}))));
                if (max_sz > 0) {
                    out.total_bytes = max_sz;
                    if (!field(data, "used_size").is_null()) {
                        out.used_bytes = static_cast<uint64_t>(std::max(0.0, json::number(field(data, "used_size"))));
                    } else if (!field(data, "available_size").is_null()) {
                        const auto avail = static_cast<uint64_t>(std::max(0.0, json::number(field(data, "available_size"))));
                        out.used_bytes = avail <= max_sz ? max_sz - avail : 0;
                    }
                }
            }
            const auto rows = array(field(data, "list"));
            if (rows.empty()) {
                break;
            }
            for (const auto &row : rows) {
                auto h = hash_id(text(first(row, {"hash", "filehash", "Hash"})));
                if (h.empty()) {
                    continue;
                }
                Track t{.id = std::move(h),
                        .mid = text(first(row, {"audio_id", "id"})),
                        .media = text(first(row, {"album_audio_id", "mixsongid"})),
                        .title = text(first(row, {"name", "songname", "filename"})),
                        .artist = text(first(row, {"author_name", "singername", "singer"})),
                        .album = text(first(row, {"album_name", "albumname"})),
                        .album_id = text(first(row, {"album_id", "albumid"})),
                        .cover = text(first(row, {"pic", "img", "album_img"})),
                        .duration = static_cast<uint32_t>(std::max(0, row.contains("timelen") ? count(field(row, "timelen")) / 1000 : count(field(row, "duration")))),
                        .source = Source::kugou,
                        .cloud = true};
                if (t.title.empty()) {
                    continue;
                }
                if (t.artist.empty()) {
                    if (const auto dash = t.title.find(" - "); dash != t.title.npos) {
                        t.artist = t.title.substr(0, dash);
                        t.title = t.title.substr(dash + 3);
                    }
                }
                out.tracks.push_back(std::move(t));
            }
            const int total = count(field(data, "list_count"), -1);
            if (rows.size() < 100 || (total >= 0 && static_cast<int>(out.tracks.size()) >= total)) {
                break;
            }
        }
        co_return out;
    }

    Task<Result<void>> Kugou::remove_cloud(std::span<const Track> tracks) {
        if (tracks.empty()) {
            co_return Result<void>{};
        }
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        std::vector<std::string> hashes;
        hashes.reserve(tracks.size());
        for (const auto &t : tracks) {
            if (auto h = hash_id(t.id); !h.empty()) {
                hashes.push_back(lower_hash(std::move(h)));
            }
        }
        const auto &prof = client.profile();
        for (const auto &h : hashes) {
            const std::string secret = crypto::random_string(6, "0123456789abcdefghijklmnopqrstuvwxyz");
            const std::string digest = crypto::md5_hex(secret);
            const std::string_view dv(digest);
            const std::string plain = json::write(Value{{"hash", h}});
            const std::string encrypted = crypto::aes_cbc_encrypt(dv.substr(0, 16), dv.substr(16, 16), plain);
            auto p = co_await ok(client.rsa_encrypt(json::write(Value{{"aes", secret}, {"uid", parse_uint64(client.get("userid"))}, {"token", client.get("token")}}), true, false));
            const std::string now = std::to_string(unix_timestamp());
            Params query{{"clienttime", now}, {"mid", client.get("mid")}, {"clientver", std::string(prof.clientver)}, {"appid", std::string(prof.appid)}, {"p", std::move(p)}};
            query["key"] = client.params_key(query, now);
            auto reply = co_await ok(co_await client.send(request("https://mcloudservice.kugou.com/v1/del_single", query, encrypted, {},
                                                                  {"User-Agent: Android712-AndroidPhone-11451-376-0-FeeCacheUpdate-wifi"}, "application/octet-stream"),
                                                          net::Retry::never));
            auto decrypted = co_await ok(decrypt_cloud_response(reply, secret));
            (void)co_await ok(parse_response(decrypted, true));
        }
        co_return Result<void>{};
    }

    Task<Result<std::vector<Track>>> Kugou::radar() {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}, {"tagids", ""}});
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/everydayrec.service/everyday_style_recommend", query,
                                                                                          std::string("{}"), client.sign_salt(), client.headers(query)))),
                                                 true));
        const auto &data = response_data(parsed);
        const auto &rows = field(data, "song_list").is_array() ? field(data, "song_list") : field(data, "list");
        auto hashes = co_await ok(hashes_in(rows));
        co_return co_await resolve_tracks(hashes);
    }

} // namespace lyren::kugou
