#include "qq/qq_internal.hpp"

#include <array>
#include <charconv>
#include <format>
#include <iterator>
#include <map>
#include <ranges>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/time.hpp"
#include "net/fetch.hpp"
#include "qq/auth.hpp"
#include "qq/crypto.hpp"

namespace lyren::qq {

    using namespace detail;

    namespace {
        struct QDiss {
            struct Info {
                Str picurl, desc;
                Vec<int> vec_tagid;
            };
            std::optional<Info> dirinfo;
        };
        struct QHomepageBase {
            Str Name, Avatar, BigAvatar, BackgroundImage;
        };
        struct QHomepageCount {
            int Num = -1;
        };
        struct QHomepageIp {
            Str Location;
        };
        struct QHomepageVip {
            int IsVip = 0, VipType = 0;
        };
        struct QHomepageInfo {
            std::optional<QHomepageBase> BaseInfo;
            std::optional<QHomepageCount> FansNum, FollowNum;
            std::optional<QHomepageIp> IP;
            std::optional<QHomepageVip> VipInfo;
            std::optional<int> IsFollowed;
        };
        struct QHomepageHeader {
            std::optional<QHomepageInfo> Info;
        };
        struct QProfileCard {
            Str HeadUrl, NickName, Signature;
        };
        struct QProfileReport {
            std::optional<QProfileCard> UserInfoCard;
        };
        struct Credentials {
            std::string_view openid, access_token, refresh_token;
            uint64_t musicid;
            std::string_view musickey;
            int onlyNeedAccessToken = 0, forceRefreshToken = 0;
        };
        struct WeChatCredentials {
            std::string_view openid, refresh_token, str_musicid, musickey, unionid, refresh_key;
            int loginMode = 2;
        };
        struct QSession {
            uint64_t musicid = 0;
            Str str_musicid, musickey, openid, access_token, refresh_token, refresh_key, unionid, encryptUin;
            int64_t expired_at = 0;
            int loginType = 0;
        };
        struct QUser {
            Str headurl, nick;
        };
        struct QUsers {
            int code = 0;
            std::optional<std::map<std::string, QUser>> map_userinfo;
        };
        struct QVipItem {
            int iVipFlag = 0, iSuperVip = 0, ieight = 0, itwelve = 0;
        };
        struct QVipQuery {
            std::optional<std::map<std::string, QVipItem>> infoMap;
        };

        struct QDirectory {
            int dirId = 0;
            uint64_t tid = 0;
            Str dirName, picUrl, bigpicUrl, albumPicUrl, dirPicUrl;
            int songNum = 0;
            bool invalid = false;
        };
        struct QDirectories {
            Vec<QDirectory> v_playlist;
        };
        struct QFavorite {
            uint64_t tid = 0;
            Str name, logo;
            int songnum = 0;
        };
        struct QFavorites {
            Vec<QFavorite> v_list;
            int total = 0, hasmore = 0;
        };
        struct QDiscItem {
            uint64_t Dissid = 0;
            Str Picurl, Title, Subtitle;
        };
        struct QDiscTab {
            Vec<QDiscItem> List;
        };
        struct QHomepageTabDetail {
            int HasMore = 0;
            std::optional<QDiscTab> DiscTab;
        };
        struct QAlbumFavorite {
            Str mid, name, logo;
            Vec<QSinger> v_singer;
            int songnum = 0;
        };
        struct QAlbumFavorites {
            Vec<QAlbumFavorite> v_list;
            int total = 0, hasmore = 0;
        };
        // Someone in a follow list, named by the encrypted account ID that profile requests take.
        struct QRelationUser {
            Str EncUin, Name, Desc, AvatarUrl;
            int FanNum = 0;
            bool IsFollow = false, BeFollowed = false;
        };
        struct QRelations {
            Vec<QRelationUser> List;
            int Total = 0;
            bool HasMore = false;
        };
        struct QFollowSinger {
            Str MID, Name, AvatarUrl;
            Str SingerMid, SingerName, SingerPic;
        };
        struct QFollowed {
            Vec<QFollowSinger> List;
            int Total = 0;
            std::optional<bool> HasMore;
        };
        struct QPlaylistWrite {
            std::optional<int> result;
            Vec<uint64_t> v_failedPlaylistId;
        };
        struct QPlaylistOrderWrite {
            std::optional<int> retCode;
        };

        Result<StringMap<std::string>> login_session(const Reply &reply) {
            return parse_data<QSession>(reply).and_then([&](auto s) -> Result<StringMap<std::string>> {
                std::string mid = s.musicid ? std::to_string(s.musicid) : s.str_musicid.value_or("");
                if (mid.empty() || s.musickey.value_or("").empty() || s.openid.value_or("").empty() || s.refresh_token.value_or("").empty()) {
                    return std::unexpected("QQ Music returned incomplete credentials");
                }
                const int login_type = s.loginType ? s.loginType : (s.musickey->starts_with("W_X") ? 1 : 2);
                StringMap<std::string> out{{"musicid", std::move(mid)},
                                           {"musickey", *s.musickey},
                                           {"openid", *s.openid},
                                           {"access_token", s.access_token.value_or("")},
                                           {"refresh_token", *s.refresh_token},
                                           {"unionid", s.unionid.value_or("")},
                                           {"expired_at", std::to_string(s.expired_at)},
                                           {"encrypt_uin", s.encryptUin.value_or("")},
                                           {"login_type", std::to_string(login_type)}};
                if (s.refresh_key && !s.refresh_key->empty()) {
                    out["refresh_key"] = *s.refresh_key;
                }
                return out;
            });
        }

        std::string song_ref_array(std::span<const Track> tracks) {
            std::string out = "[";
            for (size_t i = 0; i < tracks.size(); ++i) {
                std::format_to(std::back_inserter(out), R"({}{{"songId":{},"songType":{}}})", i ? "," : "", tracks[i].id, tracks[i].type);
            }
            out.push_back(']');
            return out;
        }

        bool is_own_uid(const Client &client, std::string_view uid) {
            const auto &own_id = client.get("musicid"), &own_enc = client.get("encrypt_uin");
            return uid.empty() || uid == own_id || (!own_enc.empty() && uid == own_enc);
        }
    } // namespace

    Result<FavoritePlaylistsPage> parse_favorite_playlists(const Reply &reply) {
        return parse_data<QFavorites>(reply).and_then([&](auto d) -> Result<FavoritePlaylistsPage> {
            FavoritePlaylistsPage out{.total = d.total, .more = d.hasmore != 0};
            if (d.v_list) {
                for (const auto &p : *d.v_list) {
                    if (!p.tid) {
                        return std::unexpected("QQ Music returned an invalid saved playlist");
                    }
                    out.playlists.push_back({.source = Source::qq,
                                             .id = std::to_string(p.tid),
                                             .title = p.name.value_or(""),
                                             .cover = p.logo.value_or(""),
                                             .count = p.songnum,
                                             .count_kind = Card::Count::songs,
                                             .collectable = true});
                }
            }
            return out;
        });
    }

    Result<void> parse_playlist_write(const Reply &reply) {
        return parse_data<QPlaylistWrite>(reply).and_then([&](auto d) -> Result<void> {
            if (!d.result || *d.result != 0 || (d.v_failedPlaylistId && !d.v_failedPlaylistId->empty())) {
                return std::unexpected("QQ Music did not complete the playlist operation");
            }
            return {};
        });
    }

    Result<void> parse_playlist_order_write(const Reply &reply) {
        return parse_data<QPlaylistOrderWrite>(reply).and_then([&](auto d) -> Result<void> {
            if (!d.retCode) {
                return std::unexpected("QQ Music returned no playlist order result");
            }
            if (*d.retCode != 0) {
                return std::unexpected(lyren::trf("QQ Music did not save the playlist order ({})", *d.retCode));
            }
            return {};
        });
    }

    Result<std::pair<Card, std::vector<Card>>> parse_user_playlists(const Reply &reply) {
        return parse_data<QDirectories>(reply).transform([](auto d) -> std::pair<Card, std::vector<Card>> {
            std::pair<Card, std::vector<Card>> out{{.source = Source::qq, .id = "dir:201", .title = "Liked songs", .owned = true}, {}};
            if (d.v_playlist) {
                for (const auto &p : *d.v_playlist) {
                    std::string cover = first_nonempty({nonempty(p.picUrl), nonempty(p.bigpicUrl), nonempty(p.albumPicUrl), nonempty(p.dirPicUrl)});
                    if (p.dirId == 201) {
                        out.first.count = p.songNum;
                        out.first.count_kind = p.songNum > 0 ? Card::Count::songs : Card::Count::none;
                        out.first.cover = std::move(cover);
                        out.first.thread = p.tid ? std::to_string(p.tid) : "";
                        out.first.commentable = p.tid != 0;
                        continue;
                    }
                    if (p.invalid || !p.dirId || p.dirName.value_or("").empty()) {
                        log::debug("qq skipping invalid playlist directory (dirId={})", p.dirId);
                        continue;
                    }
                    out.second.push_back({.source = Source::qq,
                                          .id = "dir:" + std::to_string(p.dirId),
                                          .title = *p.dirName,
                                          .cover = std::move(cover),
                                          .thread = p.tid ? std::to_string(p.tid) : "",
                                          .count = p.songNum,
                                          .count_kind = Card::Count::songs,
                                          .owned = true,
                                          .commentable = p.tid != 0,
                                          .collectable = false});
                }
            }
            return out;
        });
    }

    Result<FavoritePlaylistsPage> parse_profile_playlists(const Reply &reply) {
        return parse_data<QHomepageTabDetail>(reply).transform([](const QHomepageTabDetail &d) -> FavoritePlaylistsPage {
            FavoritePlaylistsPage out;
            if (!d.DiscTab || !d.DiscTab->List) {
                return out;
            }
            out.playlists.reserve(d.DiscTab->List->size());
            for (const auto &item : *d.DiscTab->List) {
                if (!item.Dissid) {
                    continue;
                }
                int count = 0;
                std::string subtitle;
                const auto raw_sub = trim(nonempty(item.Subtitle));
                auto [end, ec] = std::from_chars(raw_sub.data(), raw_sub.data() + raw_sub.size(), count);
                if (ec != std::errc{} || count <= 0 || !raw_sub.substr(static_cast<size_t>(end - raw_sub.data())).starts_with("首")) {
                    count = 0;
                    subtitle = std::string(raw_sub);
                }
                out.playlists.push_back({.source = Source::qq,
                                         .id = std::to_string(item.Dissid),
                                         .title = std::string(nonempty(item.Title)),
                                         .subtitle = std::move(subtitle),
                                         .cover = std::string(nonempty(item.Picurl)),
                                         .count = count,
                                         .count_kind = count > 0 ? Card::Count::songs : Card::Count::none,
                                         .owned = false,
                                         .commentable = true,
                                         .collectable = true});
            }
            out.more = d.HasMore != 0 && !out.playlists.empty();
            return out;
        });
    }

    Task<Result<std::pair<Card, std::vector<Card>>>> Qq::user_playlists(std::string uid) {
        const bool own = is_own_uid(client, uid);
        if (!own) {
            std::pair<Card, std::vector<Card>> out{{.source = Source::qq}, {}};
            StringHashSet seen;
            const auto quoted = glz::write_json(uid).value();
            for (int page = 0; page < 4; ++page) {
                auto batch = co_await ok(parse_profile_playlists(co_await client.call(
                    {{"music.UnifiedHomepage.UnifiedHomepageSrv", "GetHomepageTabDetail", std::format(R"({{"uin":{},"TabID":"disc","PageSize":50,"PageNum":{}}})", quoted, page)}},
                    Comm::android)));
                size_t added = 0;
                for (auto &pl : batch.playlists) {
                    if (seen.insert(pl.id).second) {
                        out.second.push_back(std::move(pl));
                        ++added;
                    }
                }
                if (!batch.more || added == 0) {
                    break;
                }
            }
            co_return out;
        }
        auto out = co_await ok(parse_user_playlists(
            co_await client.call({{"music.musicasset.PlaylistBaseRead", "GetPlaylistByUin", std::format(R"({{"uin":{}}})", glz::write_json(client.get("musicid")).value())}})));
        auto favorites = co_await ok(co_await collected_playlists());
        out.second.insert(out.second.end(), std::make_move_iterator(favorites.begin()), std::make_move_iterator(favorites.end()));
        co_return out;
    }

    Task<Result<std::vector<Card>>> Qq::collected_playlists() {
        std::vector<Card> out;
        bool more = true;
        for (int offset = 0, page_n = 0; more && page_n < 100; ++page_n) {
            auto page = co_await ok(parse_favorite_playlists(
                co_await client.call({{"music.musicasset.PlaylistFavRead", "GetPlaylistFavInfo_v2",
                                       std::format(R"({{"uin":{},"offset":{},"size":100}})", glz::write_json(client.get("encrypt_uin")).value(), offset)}})));
            offset += static_cast<int>(page.playlists.size());
            more = !page.playlists.empty() && page.more && offset < page.total;
            out.append_range(std::views::as_rvalue(page.playlists));
        }
        co_return out;
    }

    Task<Result<void>> Qq::collect_playlist(std::string id, bool on) {
        co_return parse_playlist_write(co_await client.call({{"music.musicasset.PlaylistFavWrite", on ? "FavPlaylist" : "CancelFavPlaylist",
                                                              std::format(R"({{"uin":{},"v_playlistId":[{}]}})", glz::write_json(client.get("encrypt_uin")).value(), id)}},
                                                            Comm::app, net::Retry::never));
    }

    Task<Result<std::vector<std::string>>> Qq::liked_ids(std::string) {
        co_return (co_await tracks({.source = Source::qq, .id = "dir:201"})).transform([&](auto songs) -> std::vector<std::string> {
            std::vector<std::string> out;
            for (const auto &t : songs) {
                out.push_back(t.id);
            }
            return out;
        });
    }

    Task<Result<void>> Qq::like(Track track, bool on) {
        co_return co_await edit_playlist("dir:201", std::move(track), on);
    }

    Task<Result<void>> Qq::edit_playlist(std::string id, std::vector<Track> tracks, bool add) {
        const auto directory = co_await ok(directory_id(id));
        std::string param = std::format(R"({{"dirId":{},"bFmtUtf8":true,"v_songInfo":{}}})", directory, song_ref_array(tracks));
        // These write endpoints otherwise return Chinese messages in GBK, which is not valid UTF-8 JSON.
        co_return written(co_await client.call({{"music.musicasset.PlaylistDetailWrite", add ? "AddSonglist" : "DelSonglist", std::move(param)}}, Comm::app, net::Retry::never))
            .transform([](const auto &) {});
    }

    Task<Result<void>> Qq::reorder_playlist(std::string id, std::vector<Track> tracks) {
        const auto directory = co_await ok(directory_id(id));
        std::string param = std::format(R"({{"dirId":{},"v_songPair":{}}})", directory, song_ref_array(tracks));
        co_return parse_playlist_order_write(co_await client.call({{"music.musicasset.PlaylistDetailWrite", "SeqSonglist", std::move(param)}}, Comm::app, net::Retry::never));
    }

    Task<Result<Card>> Qq::create_playlist(std::string name, bool hidden) {
        co_return written(co_await client.call({{"music.musicasset.PlaylistBaseWrite", "AddPlaylist",
                                                 std::format(R"({{"dirName":{},"dirShow":{},"dirDesc":"","dirPicUrl":"","taglist":""}})",
                                                             glz::write_json(glz::escape_bytes_t{name}).value(), hidden ? 0 : 1)}},
                                               Comm::app, net::Retry::never))
            .and_then([&](auto r) -> Result<Card> {
                if (!r.result || !r.result->dirId) {
                    return std::unexpected("QQ Music returned no directory ID for the new playlist");
                }
                return Card{.source = Source::qq,
                            .id = "dir:" + std::to_string(r.result->dirId),
                            .title = std::move(name),
                            .count_kind = Card::Count::songs,
                            .owned = true,
                            .commentable = false};
            });
    }

    Task<Result<void>> Qq::update_playlist(std::string id, PlaylistUpdate update) {
        const auto directory = co_await ok(directory_id(id));
        // EditPlaylist replaces all four fields; read and retain the cover, description and tags first.
        auto d = co_await ok(parse_data<QDiss>(co_await client.call(
            {{"music.srfDissInfo.aiDissInfo", "uniform_get_Dissinfo", std::format(R"({{"dirid":{},"optype":3,"tag":1,"userinfo":0,"pic_dpi":300}})", directory)}})));
        if (!d.dirinfo) {
            co_return std::unexpected("QQ Music returned no playlist details");
        }
        std::string tags;
        if (d.dirinfo->vec_tagid) {
            for (int tag : *d.dirinfo->vec_tagid) {
                tags += (tags.empty() ? "" : ",") + std::to_string(tag);
            }
        }
        const std::string description = update.about ? *update.about : d.dirinfo->desc.value_or("");
        co_return written(co_await client.call({{"music.musicasset.PlaylistBaseWrite", "EditPlaylist",
                                                 std::format(R"({{"dirId":{},"mask":15,"dirNewName":{},"dirNewDesc":{},"dirNewPicUrl":{},"dirNewtaglist":"{}"}})", directory,
                                                             glz::write_json(glz::escape_bytes_t{update.name}).value(), glz::write_json(glz::escape_bytes_t{description}).value(),
                                                             glz::write_json(d.dirinfo->picurl.value_or("")).value(), tags)}},
                                               Comm::app, net::Retry::never))
            .transform([](const auto &) {});
    }

    Task<Result<void>> Qq::delete_playlist(std::string id) {
        const auto directory = co_await ok(directory_id(id));
        co_return written(co_await client.call({{"music.musicasset.PlaylistBaseWrite", "DelPlaylist", std::format(R"({{"dirId":{}}})", directory)}}, Comm::app, net::Retry::never))
            .transform([](const QWrite &) {});
    }

    Task<Result<void>> Qq::collect(std::string mid, bool on) {
        co_return written(co_await client.call({{"music.musicasset.AlbumFavWrite", on ? "FavAlbum" : "CancelFavAlbum",
                                                 std::format(R"({{"uin":{},"v_albumMid":[{}]}})", glz::write_json(client.get("musicid")).value(), glz::write_json(mid).value())}},
                                               Comm::app, net::Retry::never))
            .transform([](const auto &) {});
    }

    Result<FavoriteAlbumsPage> parse_favorite_albums(const Reply &reply) {
        return parse_data<QAlbumFavorites>(reply).and_then([](auto d) -> Result<FavoriteAlbumsPage> {
            FavoriteAlbumsPage out{.total = d.total, .more = d.hasmore != 0};
            if (d.v_list) {
                out.albums.reserve(d.v_list->size());
                for (const auto &a : *d.v_list) {
                    if (a.mid.value_or("").empty()) {
                        return std::unexpected("QQ Music returned an invalid saved album");
                    }
                    std::string artists;
                    if (a.v_singer) {
                        for (const auto &s : *a.v_singer) {
                            if (const auto name = nonempty(s.name); !name.empty()) {
                                artists += (artists.empty() ? "" : " / ") + std::string(name);
                            }
                        }
                    }
                    out.albums.push_back({.kind = CardKind::album,
                                          .source = Source::qq,
                                          .id = *a.mid,
                                          .title = a.name.value_or(""),
                                          .subtitle = std::move(artists),
                                          .cover = nonempty_or(a.logo,
                                                               [&] {
                                                                   return photo(2, *a.mid);
                                                               }),
                                          .count = a.songnum,
                                          .count_kind = a.songnum > 0 ? Card::Count::songs : Card::Count::none});
                }
            }
            return out;
        });
    }

    Task<Result<std::vector<Card>>> Qq::collected_albums() {
        std::vector<Card> out;
        bool more = true;
        const std::string uin = glz::write_json(client.get("musicid")).value();
        for (int offset = 0, page_n = 0; more && page_n < 100; ++page_n) {
            auto page = co_await ok(parse_favorite_albums(
                co_await client.call({{"music.musicasset.AlbumFavRead", "GetAlbumFavInfo", std::format(R"({{"uin":{},"offset":{},"size":100}})", uin, offset)}})));
            offset += static_cast<int>(page.albums.size());
            more = !page.albums.empty() && page.more && (page.total <= 0 || offset < page.total);
            out.insert(out.end(), std::make_move_iterator(page.albums.begin()), std::make_move_iterator(page.albums.end()));
        }
        co_return out;
    }

    Task<Result<void>> Qq::follow(std::string mid, bool on) {
        co_return written(co_await client.call({{"Concern.ConcernSystemServer", "cgi_concern_user_v2",
                                                 std::format(R"({{"opertype":{},"source":0,"encrypt_singerid":1,"userinfo":{{"usertype":1,"userid":{}}}}})", on ? 0 : 1,
                                                             glz::write_json(mid).value())}},
                                               Comm::app, net::Retry::never))
            .transform([](const auto &) {});
    }

    Task<Result<void>> Qq::follow_user(std::string uid, bool on) {
        co_return written(co_await client.call({{"Concern.ConcernSystemServer", "cgi_concern_user_v2",
                                                 std::format(R"({{"opertype":{},"source":0,"userinfo":{{"usertype":0,"userid":{}}}}})", on ? 0 : 1, glz::write_json(uid).value())}},
                                               Comm::app, net::Retry::never))
            .transform([](const auto &) {});
    }

    Result<PeoplePage> parse_people(const Reply &reply, int from) {
        return parse_data<QRelations>(reply).and_then([&](auto d) -> Result<PeoplePage> {
            PeoplePage out{.total = d.Total};
            if (!d.List) {
                return out;
            }
            for (const auto &u : *d.List) {
                if (u.EncUin.value_or("").empty()) {
                    return std::unexpected("QQ Music returned a listener without an ID");
                }
                out.people.push_back({.id = *u.EncUin,
                                      .name = u.Name.value_or(""),
                                      .avatar = u.AvatarUrl.value_or(""),
                                      .signature = u.Desc.value_or(""),
                                      .fans = u.FanNum,
                                      .followed = u.IsFollow,
                                      .follows_me = u.BeFollowed});
            }
            out.more = d.HasMore && !d.List->empty();
            if (out.more) {
                out.cursor = std::to_string(from + static_cast<int>(d.List->size()));
            }
            return out;
        });
    }

    Result<Profile> parse_profile(const Reply &reply, std::string_view uid) {
        return parse<Two<QHomepageHeader, QProfileReport>>(reply).and_then([uid](auto r) -> Result<Profile> {
            const auto head = take_data(r.req_0);
            const auto report = take_data(r.req_1);
            if (!head && !report) {
                return std::unexpected(head.error());
            }
            Profile out{.id = std::string(uid)};
            if (head && head->Info) {
                const auto &info = *head->Info;
                if (info.BaseInfo) {
                    const auto &base = *info.BaseInfo;
                    out.name = std::string(nonempty(base.Name));
                    out.avatar = first_nonempty({nonempty(base.BigAvatar), nonempty(base.Avatar)});
                    out.background = std::string(nonempty(base.BackgroundImage));
                }
                if (info.FollowNum && info.FollowNum->Num >= 0) {
                    out.follows = info.FollowNum->Num;
                }
                if (info.FansNum && info.FansNum->Num >= 0) {
                    out.fans = info.FansNum->Num;
                }
                if (info.IP) {
                    out.location = std::string(trim(nonempty(info.IP->Location)));
                }
                if (info.VipInfo) {
                    out.vip = info.VipInfo->IsVip > 0 || info.VipInfo->VipType > 0;
                }
                if (info.IsFollowed) {
                    out.followed = *info.IsFollowed != 0;
                }
            }
            if (report && report->UserInfoCard) {
                const auto &card = *report->UserInfoCard;
                if (out.name.empty()) {
                    out.name = std::string(nonempty(card.NickName));
                }
                if (out.avatar.empty()) {
                    out.avatar = std::string(nonempty(card.HeadUrl));
                }
                out.signature = std::string(trim(nonempty(card.Signature)));
            }
            return out;
        });
    }

    Task<Result<Profile>> Qq::profile(std::string uid) {
        const uint64_t gen = client.session_gen;
        const bool own = is_own_uid(client, uid);
        const auto &target = own ? client.get("encrypt_uin") : uid;
        const std::string profile_id = uid.empty() ? client.get("musicid") : uid;
        std::optional<Profile> profile;
        if (!target.empty()) {
            const auto quoted = glz::write_json(target).value();
            auto parsed =
                parse_profile(co_await client.call({{"music.UnifiedHomepage.UnifiedHomepageSrv", "GetHomepageHeader", std::format(R"({{"uin":{},"IsQueryTabDetail":0}})", quoted)},
                                                    {"music.recommend.UserProfileSettingSvr", "GetProfileReport", std::format(R"({{"VisitAccount":{}}})", quoted)}},
                                                   Comm::android),
                              profile_id);
            if (gen != client.session_gen || !own || (parsed && !parsed->name.empty() && !parsed->avatar.empty())) {
                co_return parsed;
            }
            if (parsed) {
                profile = std::move(*parsed);
            }
        }
        auto acc = co_await account();
        if (gen != client.session_gen) {
            co_return std::unexpected("QQ Music session changed; retry the action");
        }
        if (!acc) {
            if (profile) {
                co_return std::move(*profile);
            }
            co_return std::unexpected(std::move(acc.error()));
        }
        if (!profile) {
            profile.emplace();
            profile->id = std::move(acc->id);
        }
        if (profile->name.empty()) {
            profile->name = std::move(acc->name);
        }
        if (profile->avatar.empty()) {
            profile->avatar = std::move(acc->avatar);
        }
        if (!profile->vip) {
            profile->vip = acc->vip;
        }
        co_return std::move(*profile);
    }

    Task<Result<PeoplePage>> Qq::people(std::string uid, bool fans, std::string cursor) {
        int from = 0;
        if (!cursor.empty()) {
            auto parsed = std::from_chars(cursor.data(), cursor.data() + cursor.size(), from);
            if (parsed.ec != std::errc{} || parsed.ptr != cursor.data() + cursor.size() || from < 0) {
                co_return std::unexpected("Invalid pagination cursor");
            }
        }
        // The signed-in account's own lists take no host; anyone else is named by the encrypted ID.
        std::string host = is_own_uid(client, uid) ? "" : std::format(R"(,"HostUin":{})", glz::write_json(uid).value());
        co_return parse_people(
            co_await client.call({{"music.concern.RelationList", fans ? "GetFansList" : "GetFollowUserList", std::format(R"({{"From":{},"Size":30{}}})", from, host)}}), from);
    }

    Result<FollowedArtistsPage> parse_followed_artists(const Reply &reply, int from) {
        return parse_data<QFollowed>(reply).and_then([from](const QFollowed &d) -> Result<FollowedArtistsPage> {
            FollowedArtistsPage out{.total = d.Total};
            if (!d.List) {
                return out;
            }
            out.artists.reserve(d.List->size());
            for (const auto &a : *d.List) {
                std::string mid = first_nonempty({nonempty(a.MID), nonempty(a.SingerMid)});
                if (mid.empty()) {
                    return std::unexpected("QQ Music returned an invalid followed artist");
                }
                std::string cover = first_nonempty({nonempty(a.AvatarUrl), nonempty(a.SingerPic)});
                if (cover.empty()) {
                    cover = photo(1, mid);
                }
                out.artists.push_back({.kind = CardKind::artist,
                                       .source = Source::qq,
                                       .id = std::move(mid),
                                       .title = first_nonempty({nonempty(a.Name), nonempty(a.SingerName)}),
                                       .cover = std::move(cover)});
            }
            const int next = from + static_cast<int>(out.artists.size());
            out.more = !out.artists.empty() && (d.HasMore ? *d.HasMore : next < d.Total);
            return out;
        });
    }

    Task<Result<std::vector<Card>>> Qq::followed_artists() {
        std::vector<Card> out;
        bool more = true;
        for (int from = 0; more;) {
            auto page = co_await ok(
                parse_followed_artists(co_await client.call({{"music.concern.RelationList", "GetFollowSingerList", std::format(R"({{"From":{},"Size":100}})", from)}}), from));
            from += static_cast<int>(page.artists.size());
            more = page.more;
            out.insert(out.end(), std::make_move_iterator(page.artists.begin()), std::make_move_iterator(page.artists.end()));
        }
        co_return out;
    }

    Task<Result<QrCode>> Qq::qr_start() {
        co_return co_await qr_start("qq");
    }

    Task<Result<QrCode>> Qq::qr_start(std::string_view method) {
        uint64_t gen = ++qr_gen_;
        qr_method_ = method == "wechat" ? "wechat" : "qq";
        wx_uuid_.clear();
        wx_last_ = 0;
        if (qr_method_ == "wechat") {
            auto page = co_await net::fetch{loop_,
                                            http_,
                                            {.url = "https://open.weixin.qq.com/connect/qrconnect?" +
                                                    encoding::query_string({{"appid", "wx48db31d50e334801"},
                                                                            {"redirect_uri", "https://y.qq.com/portal/wx_redirect.html?login_type=2&surl=https://y.qq.com/"},
                                                                            {"response_type", "code"},
                                                                            {"scope", "snsapi_login"},
                                                                            {"state", "STATE"},
                                                                            {"href", "https://y.qq.com/mediastyle/music_v17/src/css/popup_wechat.css"}}) +
                                                    "#wechat_redirect"}};
            if (gen != qr_gen_) {
                co_return std::unexpected("QR sign-in was canceled");
            }
            if (!page.error.empty() || page.status != 200) {
                co_return std::unexpected("Could not connect to the WeChat sign-in service");
            }
            std::string uuid = wx_qr_uuid(page.body);
            if (uuid.empty()) {
                co_return std::unexpected("WeChat sign-in page returned no QR token");
            }
            auto qr = co_await net::fetch{
                loop_, http_, {.url = "https://open.weixin.qq.com/connect/qrcode/" + uuid, .headers = {"Referer: https://open.weixin.qq.com/connect/qrconnect"}}};
            if (gen != qr_gen_) {
                co_return std::unexpected("QR sign-in was canceled");
            }
            if (!qr.error.empty() || qr.status != 200 || qr.body.empty()) {
                co_return std::unexpected("WeChat sign-in service returned no QR code");
            }
            wx_uuid_ = std::move(uuid);
            co_return QrCode{.image = std::move(qr.body)};
        }
        net::CookieJar cookies;
        auto page = co_await net::fetch{
            loop_,
            http_,
            {.url = "https://xui.ptlogin2.qq.com/cgi-bin/xlogin?" +
                    encoding::query_string(
                        {{"appid", "716027609"}, {"daid", "383"}, {"pt_3rd_aid", "100497308"}, {"style", "40"}, {"s_url", "https://graph.qq.com/oauth2.0/login_jump"}}),
             .cookie_jar = cookies}};
        if (gen != qr_gen_) {
            co_return std::unexpected("QR sign-in was canceled");
        }
        if (!page.error.empty() || page.status != 200) {
            co_return std::unexpected("Could not connect to the QQ sign-in service");
        }
        cookies = std::move(page.cookie_jar);
        std::string js_version = qr_version(page.body);
        if (js_version.empty()) {
            co_return std::unexpected("QQ sign-in page returned no client version");
        }
        auto qr = co_await net::fetch{loop_,
                                      http_,
                                      {.url = "https://ssl.ptlogin2.qq.com/ptqrshow?" + encoding::query_string({{"appid", "716027609"},
                                                                                                                {"e", "2"},
                                                                                                                {"l", "M"},
                                                                                                                {"s", "3"},
                                                                                                                {"d", "72"},
                                                                                                                {"v", "4"},
                                                                                                                {"t", std::to_string(unix_timestamp<std::chrono::milliseconds>())},
                                                                                                                {"daid", "383"},
                                                                                                                {"pt_3rd_aid", "100497308"},
                                                                                                                {"u1", "https://graph.qq.com/oauth2.0/login_jump"}}),
                                       .headers = {"Referer: https://xui.ptlogin2.qq.com/"},
                                       .cookie_jar = cookies}};
        if (gen != qr_gen_) {
            co_return std::unexpected("QR sign-in was canceled");
        }
        if (!qr.error.empty() || qr.status != 200 || !qr.body.starts_with("\x89PNG\r\n\x1a\n")) {
            co_return std::unexpected("QQ sign-in service returned no QR code");
        }
        cookies = std::move(qr.cookie_jar);
        if (cookies.get("qrsig", "ssl.ptlogin2.qq.com", "/ptqrlogin").empty()) {
            co_return std::unexpected("QQ sign-in service returned no QR token");
        }
        qr_cookies_ = std::move(cookies);
        js_version_ = std::move(js_version);
        oauth_state_ = crypto::random_hex(32);
        co_return QrCode{.image = std::move(qr.body)};
    }

    Task<Result<QrStatus>> Qq::qr_poll() {
        uint64_t gen = qr_gen_;
        if (qr_method_ == "wechat") {
            if (wx_uuid_.empty()) {
                co_return QrStatus{.state = QrState::expired};
            }
            std::vector<std::pair<std::string_view, std::string>> params{{"uuid", wx_uuid_}, {"_", std::to_string(unix_timestamp<std::chrono::milliseconds>())}};
            if (wx_last_ != 0) {
                params.emplace_back("last", std::to_string(wx_last_));
            }
            std::vector<std::pair<std::string_view, std::string_view>> qv;
            qv.reserve(params.size());
            for (const auto &[k, v] : params) {
                qv.emplace_back(k, v);
            }
            auto poll = co_await net::fetch{
                loop_, http_, {.url = "https://lp.open.weixin.qq.com/connect/l/qrconnect?" + encoding::query_string(qv), .headers = {"Referer: https://open.weixin.qq.com/"}}};
            if (gen != qr_gen_) {
                co_return QrStatus{};
            }
            if (!poll.error.empty()) {
                if (poll.error.contains("timed out") || poll.error.contains("Timeout")) {
                    co_return QrStatus{};
                }
                co_return std::unexpected("Could not check WeChat QR code status");
            }
            if (poll.status != 200) {
                co_return std::unexpected("Could not check WeChat QR code status");
            }
            auto wx = co_await ok(wx_qr_poll_result(poll.body));
            if (wx.code == 408) {
                co_return QrStatus{};
            }
            if (wx.code == 404) {
                wx_last_ = 404;
                co_return QrStatus{.state = QrState::scanned};
            }
            if (wx.code == 402 || wx.code == 403) {
                co_return QrStatus{.state = QrState::expired};
            }
            if (wx.code != 405 || wx.wx_code.empty()) {
                co_return std::unexpected(lyren::trf("WeChat QR sign-in failed ({})", wx.code));
            }
            auto reply =
                co_await client.call({{"music.login.LoginServer", "Login", std::format(R"({{"code":{},"strAppid":"wx48db31d50e334801"}})", glz::write_json(wx.wx_code).value())}},
                                     Comm::wechat, net::Retry::never);
            if (gen != qr_gen_) {
                co_return QrStatus{};
            }
            client.session = co_await ok(login_session(reply));
            client.session["login_type"] = "1";
            ++client.session_gen;
            renew_after_ = Clock::now() + 30min;
            wx_uuid_.clear();
            wx_last_ = 0;
            if (client.on_session) {
                client.on_session();
            }
            co_return QrStatus{.state = QrState::confirmed};
        }
        auto cookies = qr_cookies_;
        std::string state = oauth_state_;
        auto poll = co_await net::fetch{loop_,
                                        http_,
                                        {.url = "https://ssl.ptlogin2.qq.com/ptqrlogin?" +
                                                encoding::query_string({{"u1", "https://graph.qq.com/oauth2.0/login_jump"},
                                                                        {"ptqrtoken", std::to_string(hash33(cookies.get("qrsig", "ssl.ptlogin2.qq.com", "/ptqrlogin")))},
                                                                        {"ptredirect", "0"},
                                                                        {"h", "1"},
                                                                        {"t", "1"},
                                                                        {"g", "1"},
                                                                        {"from_ui", "1"},
                                                                        {"ptlang", "2052"},
                                                                        {"action", "0-0-" + std::to_string(unix_timestamp<std::chrono::milliseconds>())},
                                                                        {"js_ver", js_version_},
                                                                        {"js_type", "1"},
                                                                        {"pt_uistyle", "40"},
                                                                        {"aid", "716027609"},
                                                                        {"daid", "383"},
                                                                        {"pt_3rd_aid", "100497308"},
                                                                        {"login_sig", cookies.get("pt_login_sig", "xui.ptlogin2.qq.com", "/cgi-bin/xlogin")}}),
                                         .headers = {"Referer: https://xui.ptlogin2.qq.com/"},
                                         .cookie_jar = cookies}};
        if (gen != qr_gen_) {
            co_return QrStatus{};
        }
        if (!poll.error.empty() || poll.status != 200) {
            co_return std::unexpected("Could not check QQ QR code status");
        }
        cookies = std::move(poll.cookie_jar);
        qr_cookies_ = cookies;
        auto args = co_await ok(qr_callback(poll.body));
        if (args[0] == "66") {
            co_return QrStatus{};
        }
        if (args[0] == "67") {
            co_return QrStatus{.state = QrState::scanned, .nickname = args[5]};
        }
        if (args[0] == "65") {
            co_return QrStatus{.state = QrState::expired};
        }
        if (args[0] != "0") {
            co_return std::unexpected(lyren::trf("QQ QR sign-in failed ({})", args[0]));
        }
        auto confirm = co_await ok(qr_confirmation(args[2]));
        confirm.cookie_jar = std::move(cookies);
        auto checked = co_await net::fetch{loop_, http_, std::move(confirm)};
        if (gen != qr_gen_) {
            co_return QrStatus{};
        }
        std::string p_skey = checked.cookie_jar.get("p_skey", "graph.qq.com", "/oauth2.0/authorize");
        if (!checked.error.empty() || checked.status >= 400 || p_skey.empty()) {
            std::vector<std::string> cookie_names;
            for (std::string_view cookie : checked.cookies) {
                if (auto eq = cookie.find('='); eq != cookie.npos) {
                    cookie_names.emplace_back(cookie.substr(0, eq));
                }
            }
            log::warn("qq login confirmation: HTTP {}, URL {}, {} bytes, cookie names {}", checked.status, checked.url.substr(0, checked.url.find_first_of("?#")),
                      checked.body.size(), cookie_names);
            if (!checked.error.empty() || checked.status >= 400) {
                co_return std::unexpected("QQ sign-in confirmation failed; scan again");
            }
            co_return std::unexpected("QQ sign-in returned no authorization credentials; scan again");
        }
        auto authorized = co_await net::fetch{loop_,
                                              http_,
                                              {.url = "https://graph.qq.com/oauth2.0/authorize",
                                               .body = encoding::query_string({{"response_type", "code"},
                                                                               {"client_id", "100497308"},
                                                                               {"redirect_uri", "https://y.qq.com/wk_v17/common_login.html?type=QQ"},
                                                                               {"scope", "get_user_info"},
                                                                               {"state", state},
                                                                               {"switch", ""},
                                                                               {"from_ptlogin", "1"},
                                                                               {"src", "1"},
                                                                               {"update_auth", "1"},
                                                                               {"openapi", "1010"},
                                                                               {"g_tk", std::to_string(hash33(p_skey, 5381))},
                                                                               {"auth_time", std::to_string(unix_timestamp<std::chrono::milliseconds>())},
                                                                               {"ui", crypto::random_hex(32)}}),
                                               .headers = {"Content-Type: application/x-www-form-urlencoded", "Referer: https://graph.qq.com/", "Origin: https://graph.qq.com"},
                                               .follow_redirects = false,
                                               .cookie_jar = std::move(checked.cookie_jar)}};
        if (gen != qr_gen_) {
            co_return QrStatus{};
        }
        if (!authorized.error.empty() || authorized.status < 300 || authorized.status >= 400) {
            co_return std::unexpected("QQ authorization was not completed; scan again");
        }
        std::string code = query_value(authorized.location, "code");
        if (code.empty() || query_value(authorized.location, "state") != state) {
            co_return std::unexpected("QQ authorization state did not match; scan again");
        }
        auto reply = co_await client.call({{"QQConnectLogin.LoginServer", "QQLogin",
                                            std::format(R"({{"onlyNeedAccessToken":0,"forceRefreshToken":0,"appid":100497308,"code":{}}})", glz::write_json(code).value())}},
                                          Comm::linux, net::Retry::never);
        if (gen != qr_gen_) {
            co_return QrStatus{};
        }
        client.session = co_await ok(login_session(reply));
        ++client.session_gen;
        renew_after_ = Clock::now() + 30min;
        qr_cookies_ = {};
        if (client.on_session) {
            client.on_session();
        }
        co_return QrStatus{.state = QrState::confirmed, .nickname = args[5]};
    }

    Task<Result<void>> Qq::renew(bool force) {
        const auto gen = client.session_gen;
        for (;;) {
            auto state = renewal_;
            if (!state) {
                if (!force && Clock::now() < renew_after_) {
                    co_return Result<void>{};
                }
                state = renewal_ = std::make_shared<Renewal>(gen);
                renewal_task_ = run_renewal(state);
                renewal_task_.await_suspend({}).resume();
            }
            struct Wait {
                Renewal &state;
                std::coroutine_handle<> handle{};
                ~Wait() {
                    if (handle) {
                        std::erase(state.waiters, handle);
                    }
                }
                bool await_ready() const {
                    return state.result.has_value();
                }
                void await_suspend(std::coroutine_handle<> h) {
                    state.waiters.push_back(handle = h);
                }
                void await_resume() {
                    handle = {};
                }
            };
            co_await Wait{*state};
            if (gen == state->generation && (gen == client.session_gen || !*state->result)) {
                co_return *state->result;
            }
            if (gen != client.session_gen) {
                co_return std::unexpected("QQ Music session changed; retry the action");
            }
        }
    }

    Task<void> Qq::run_renewal(std::shared_ptr<Renewal> state) {
        state->result = co_await renew_once();
        if (state->generation == client.session_gen) {
            renew_after_ = Clock::now() + (*state->result ? 30min : 30s);
        }
        renewal_.reset();
        // Resume after this worker has returned. A waiter may start another renewal or cancel a sibling.
        if (!state->waiters.empty()) {
            loop_.defer([state] {
                std::ranges::reverse(state->waiters);
                while (!state->waiters.empty()) {
                    auto next = state->waiters.back();
                    state->waiters.pop_back();
                    next.resume();
                }
            });
        }
    }

    Task<Result<void>> Qq::renew_once() {
        if (!logged_in()) {
            co_return std::unexpected("QQ Music session expired; scan again");
        }
        const bool is_wechat = client.get("login_type") == "1" || client.get("musickey").starts_with("W_X");
        Reply reply;
        if (is_wechat) {
            const WeChatCredentials credentials{client.get("openid"),   client.get("refresh_token"), client.get("musicid"),
                                                client.get("musickey"), client.get("unionid"),       client.get("refresh_key")};
            if (credentials.str_musicid.empty()) {
                co_return std::unexpected("QQ Music returned incomplete credentials");
            }
            reply = co_await client.call({{"music.login.LoginServer", "Login", *glz::write_json(credentials)}}, Comm::wechat, net::Retry::never);
        } else {
            const Credentials credentials{client.get("openid"), client.get("access_token"), client.get("refresh_token"), client.music_id(), client.get("musickey")};
            if (!credentials.musicid) {
                co_return std::unexpected("QQ Music returned incomplete credentials");
            }
            reply = co_await client.call({{"QQConnectLogin.LoginServer", "QQLogin", *glz::write_json(credentials)}}, Comm::linux, net::Retry::never);
        }
        if (reply.needs_login) {
            co_await logout();
            co_return std::unexpected("QQ Music session expired; scan again");
        }
        co_return login_session(reply).transform([&](auto session) -> void {
            if (is_wechat) {
                session["login_type"] = "1";
            }
            for (std::string_view key : {"refresh_key", "unionid", "encrypt_uin"}) {
                if (lyren::get(session, key).empty()) {
                    if (const auto &prev = client.get(key); !prev.empty()) {
                        session[std::string(key)] = prev;
                    }
                }
            }
            client.session = std::move(session);
            if (client.on_session) {
                client.on_session();
            }
            return;
        });
    }

    Task<Result<Account>> Qq::account() {
        std::string uid = client.get("musicid");
        const std::string quoted = glz::write_json(uid).value();
        co_return parse<Two<QUsers, QVipQuery>>(co_await client.call({{"userInfo.BaseUserInfoServer", "get_user_baseinfo_v2", std::format(R"({{"vec_uin":[{}]}})", quoted)},
                                                                      {"userInfo.VipQueryServer", "SRFVipQuery_V2", std::format(R"({{"uin_list":[{}]}})", quoted)}}))
            .and_then([&](auto r) -> Result<Account> {
                return take_data(r.req_0).and_then([&](const QUsers &d) -> Result<Account> {
                    if (d.code != 0 || !d.map_userinfo || !d.map_userinfo->contains(uid)) {
                        return std::unexpected("QQ Music returned no account details");
                    }
                    const auto &u = d.map_userinfo->at(uid);
                    bool vip = false;
                    if (r.req_1 && r.req_1->code == 0 && r.req_1->data && r.req_1->data->infoMap) {
                        if (auto it = r.req_1->data->infoMap->find(uid); it != r.req_1->data->infoMap->end()) {
                            const auto &m = it->second;
                            vip = m.iVipFlag > 0 || m.iSuperVip > 0 || m.ieight > 0 || m.itwelve > 0;
                        }
                    }
                    return Account{.id = uid, .name = u.nick.value_or(""), .avatar = u.headurl.value_or(""), .vip = vip};
                });
            });
    }

    Task<void> Qq::logout() {
        cancel_login();
        ++client.session_gen;
        renew_after_ = {};
        client.session.clear();
        if (client.on_session) {
            client.on_session();
        }
        co_return;
    }

} // namespace lyren::qq
