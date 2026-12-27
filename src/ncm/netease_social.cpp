#include "ncm/netease_internal.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <ranges>
#include <tuple>

#include "core/i18n.hpp"
#include "core/json.hpp"
#include "core/time.hpp"

namespace lyren::ncm {

    using namespace detail;

    namespace {
        struct IdsReply {
            std::optional<std::vector<uint64_t>> ids;
        };
        struct NSubAlbum {
            uint64_t id = 0;
            Str name, picUrl;
            std::optional<std::vector<NArtist>> artists;
        };
        struct SubAlbumsReply {
            std::optional<std::vector<NSubAlbum>> data;
            std::optional<bool> hasMore;
        };
        struct SubArtistsReply {
            std::optional<std::vector<NArtistInfo>> data;
            std::optional<bool> hasMore;
        };
        struct CreateReply {
            std::optional<NPlaylist> playlist;
        };
        struct NCommentUser {
            uint64_t userId = 0;
            Str nickname, avatarUrl;
        };
        struct NReplied {
            std::optional<NCommentUser> user;
            Str content;
        };
        struct NComment {
            std::optional<NCommentUser> user;
            Str content, timeStr, contentPicUrl;
            uint64_t commentId = 0;
            int32_t likedCount = 0;
            std::optional<int32_t> replyCount;
            std::optional<bool> liked, owner;
            std::optional<std::vector<NReplied>> beReplied;
        };
        struct CommentsData {
            std::optional<std::vector<NComment>> comments;
            int32_t totalCount = 0;
            std::optional<bool> hasMore;
            Str cursor;
            int64_t time = -1; // floor replies continue with this timestamp
        };
        struct CommentsReply {
            std::optional<CommentsData> data;
            std::optional<NComment> comment;
        };
        struct NUserProfile {
            uint64_t userId = 0;
            Str nickname, avatarUrl, backgroundUrl, signature;
            int32_t follows = 0, followeds = 0, eventCount = 0, playlistCount = 0, vipType = 0, province = 0;
            std::optional<bool> followed, followMe;
        };
        struct UserDetailReply {
            int32_t level = 0, listenSongs = 0, createDays = -1;
            std::optional<NUserProfile> profile;
        };
        struct FollowsReply {
            int code = 0;
            Str message, msg;
            std::optional<std::vector<NUser>> follow, followeds;
            std::optional<bool> more;
            std::optional<int32_t> size;
        };

        struct NPic {
            Str originUrl;
            int32_t width = 0, height = 0;
        };
        struct NResourceInfo {
            Str name;
        };
        struct NCommentThread {
            std::optional<NResourceInfo> resourceInfo;
        };
        struct NEventInfo {
            std::optional<bool> liked;
            int32_t likedCount = 0, commentCount = 0, shareCount = 0;
            std::optional<NCommentThread> commentThread;
        };
        // A post. Its body is JSON in a string; a forwarded one is an object inside that body.
        struct NEvent {
            uint64_t id = 0;
            int32_t type = 0;
            int64_t eventTime = 0;
            std::optional<NUser> user;
            Str json, threadId;
            std::optional<std::vector<NPic>> pics;
            std::optional<NEventInfo> info;
            std::optional<bool> owner;
        };
        struct NEventBody {
            Str msg;
            std::optional<NSong> song;
            std::optional<NPlaylist> playlist;
            std::optional<NAlbumInfo> album;
            std::optional<NEvent> event;
        };
        struct EventsReply {
            std::optional<std::vector<NEvent>> events, event;
            std::optional<bool> more;
            int64_t lasttime = -1;
        };

        struct NRanked {
            int32_t playCount = 0, score = 0;
            std::optional<NSong> song;
        };
        struct RankingReply {
            std::optional<std::vector<NRanked>> weekData, allData;
        };

        std::string comment_thread(Subject subject, std::string_view id) {
            static constexpr std::array prefixes = {"R_SO_4_", "R_AL_3_", "A_PL_0_", "A_EV_2_"};
            return std::string(prefixes[static_cast<size_t>(subject)]) + std::string(id);
        }

        // Province codes of user profiles (GB/T 2260), in both languages.
        std::string province(int code) {
            static constexpr std::array<std::tuple<int, std::string_view, std::string_view>, 34> names{{
                {110000, "Beijing", "北京"},
                {120000, "Tianjin", "天津"},
                {130000, "Hebei", "河北"},
                {140000, "Shanxi", "山西"},
                {150000, "Inner Mongolia", "内蒙古"},
                {210000, "Liaoning", "辽宁"},
                {220000, "Jilin", "吉林"},
                {230000, "Heilongjiang", "黑龙江"},
                {310000, "Shanghai", "上海"},
                {320000, "Jiangsu", "江苏"},
                {330000, "Zhejiang", "浙江"},
                {340000, "Anhui", "安徽"},
                {350000, "Fujian", "福建"},
                {360000, "Jiangxi", "江西"},
                {370000, "Shandong", "山东"},
                {410000, "Henan", "河南"},
                {420000, "Hubei", "湖北"},
                {430000, "Hunan", "湖南"},
                {440000, "Guangdong", "广东"},
                {450000, "Guangxi", "广西"},
                {460000, "Hainan", "海南"},
                {500000, "Chongqing", "重庆"},
                {510000, "Sichuan", "四川"},
                {520000, "Guizhou", "贵州"},
                {530000, "Yunnan", "云南"},
                {540000, "Tibet", "西藏"},
                {610000, "Shaanxi", "陕西"},
                {620000, "Gansu", "甘肃"},
                {630000, "Qinghai", "青海"},
                {640000, "Ningxia", "宁夏"},
                {650000, "Xinjiang", "新疆"},
                {710000, "Taiwan", "台湾"},
                {810000, "Hong Kong", "香港"},
                {820000, "Macao", "澳门"},
            }};
            auto it = std::ranges::find(names, code, [](const auto &n) {
                return std::get<0>(n);
            });
            return it == names.end() ? "" : std::string(language() == Language::zh ? std::get<2>(*it) : std::get<1>(*it));
        }

        Post post(const NEvent &e, bool nested = false) {
            Post out{.id = std::to_string(e.id), .time = e.eventTime, .owned = e.owner.value_or(false)};
            if (e.user) {
                out.author = person(*e.user);
            }
            constexpr std::string_view prefix = "A_EV_2_";
            out.thread = e.threadId && e.threadId->starts_with(prefix) ? e.threadId->substr(prefix.size()) : out.id + "_" + out.author.id;
            if (e.info) {
                out.liked = e.info->liked.value_or(false);
                out.likes = e.info->likedCount, out.comments = e.info->commentCount, out.forwards = e.info->shareCount;
            }
            if (e.pics) {
                for (const auto &pic : *e.pics) {
                    if (auto url = https(pic.originUrl.value_or("")); !url.empty()) {
                        out.pictures.push_back({std::move(url), pic.width, pic.height});
                    }
                }
            }
            NEventBody body;
            if (e.json && !glz::read<lax>(body, *e.json)) {
                out.text = trimmed(body.msg);
                if (body.song) {
                    out.track = track(*body.song);
                } else if (body.playlist) {
                    out.card = listed_playlist(*body.playlist);
                } else if (body.album) {
                    out.card = album_card(*body.album);
                }
                if (body.event && !nested) {
                    out.forwarded.push_back(post(*body.event, true));
                }
            }
            // Videos, programmes and the like: the service's own words for what is shared.
            if (!out.track && !out.card && out.forwarded.empty() && e.type != 35 && e.info && e.info->commentThread && e.info->commentThread->resourceInfo) {
                out.resource = trimmed(e.info->commentThread->resourceInfo->name);
            }
            return out;
        }
    } // namespace

    Result<PlaylistPage> parse_user_playlists(const Reply &reply, std::string_view uid, bool own) {
        return parse<PlaylistsReply>(reply).and_then([&](auto r) -> Result<PlaylistPage> {
            if (!r.playlist) {
                return std::unexpected("NetEase Music returned no playlists");
            }
            PlaylistPage out{.more = r.more && !r.playlist->empty()};
            for (const auto &p : *r.playlist) {
                Card c = playlist_card(p);
                c.owned = p.creator && std::to_string(p.creator->userId) == uid;
                c.collectable = c.collectable && (!own || !c.owned);
                if (p.specialType == 5 && c.owned) {
                    out.liked = std::move(c);
                } else {
                    out.playlists.push_back(std::move(c));
                }
            }
            return out;
        });
    }

    Task<Result<std::pair<Card, std::vector<Card>>>> Netease::user_playlists(std::string uid) {
        if (uid.empty()) {
            uid = uid_;
        }
        if (uid.empty()) {
            co_return std::unexpected("Sign in to NetEase Music and try again");
        }
        std::pair<Card, std::vector<Card>> out;
        const bool own = !uid_.empty() && uid == uid_;
        bool more = true;
        for (int offset = 0, page = 0; more && page < 100; offset += 100, ++page) {
            auto r = co_await ok(parse_user_playlists(
                co_await client.call("/api/user/playlist", std::format(R"("uid":{},"limit":100,"offset":{},"includeVideo":true)", uid, offset), Api::weapi), uid, own));
            if (!r.liked.id.empty()) {
                out.first = std::move(r.liked);
            }
            out.second.append_range(std::views::as_rvalue(r.playlists));
            more = r.more;
        }
        co_return out;
    }

    Task<Result<std::vector<std::string>>> Netease::liked_ids(std::string uid) {
        co_return parse<IdsReply>(co_await client.call("/api/song/like/get", std::format(R"("uid":{})", uid))).transform([&](auto r) -> std::vector<std::string> {
            std::vector<std::string> out;
            if (r.ids) {
                for (uint64_t id : *r.ids) {
                    out.push_back(std::to_string(id));
                }
            }
            return out;
        });
    }

    Task<Result<void>> Netease::like(Track track, bool on) {
        co_return done(co_await client.call("/api/radio/like", std::format(R"("alg":"itembased","trackId":{},"like":{},"time":"3")", track.id, on), Api::weapi, net::Retry::never));
    }

    Task<Result<void>> Netease::follow(std::string artist, bool on) {
        co_return done(co_await client.call(on ? "/api/artist/sub" : "/api/artist/unsub", std::format(R"("artistId":"{}","artistIds":"[{}]")", artist, artist), Api::weapi,
                                            net::Retry::never));
    }

    Task<Result<void>> Netease::collect(std::string album, bool on) {
        co_return done(co_await client.call(on ? "/api/album/sub" : "/api/album/unsub", std::format(R"("id":"{}")", album), Api::weapi, net::Retry::never));
    }

    Task<Result<std::vector<Card>>> Netease::collected_albums() {
        std::vector<Card> out;
        bool more = true;
        for (int offset = 0, page = 0; more && page < 100; offset += 100, ++page) {
            auto r = co_await ok(parse<SubAlbumsReply>(co_await client.call("/api/album/sublist", std::format(R"("limit":100,"offset":{},"total":true)", offset), Api::weapi)));
            if (r.data) {
                for (const auto &a : *r.data) {
                    out.push_back(
                        {.kind = CardKind::album, .id = std::to_string(a.id), .title = a.name.value_or(""), .subtitle = names(a.artists), .cover = https(a.picUrl.value_or(""))});
                }
            }
            more = r.hasMore.value_or(false) && r.data && !r.data->empty();
        }
        co_return out;
    }

    Task<Result<std::vector<Card>>> Netease::followed_artists() {
        std::vector<Card> out;
        bool more = true;
        for (int offset = 0, page = 0; more && page < 100; offset += 100, ++page) {
            auto r = co_await ok(parse<SubArtistsReply>(co_await client.call("/api/artist/sublist", std::format(R"("limit":100,"offset":{},"total":true)", offset), Api::weapi)));
            if (r.data) {
                for (const auto &a : *r.data) {
                    out.push_back({.kind = CardKind::artist,
                                   .id = std::to_string(a.id),
                                   .title = a.name.value_or(""),
                                   .cover = https(a.picUrl.value_or(a.img1v1Url.value_or(""))),
                                   .count = static_cast<int>(a.albumSize),
                                   .count_kind = Card::Count::albums});
                }
            }
            more = r.hasMore.value_or(false) && r.data && !r.data->empty();
        }
        co_return out;
    }

    Task<Result<Card>> Netease::create_playlist(std::string name, bool hidden) {
        co_return parse<CreateReply>(
            co_await client.call("/api/playlist/create",
                                 std::format(R"("name":{},"privacy":"{}","type":"NORMAL")", glz::write_json(glz::escape_bytes_t{name}).value(), hidden ? 10 : 0), Api::weapi,
                                 net::Retry::never))
            .and_then([&](auto r) -> Result<Card> {
                if (!r.playlist) {
                    return std::unexpected("No playlist returned");
                }
                Card c = playlist_card(*r.playlist);
                c.owned = true;
                return c;
            });
    }

    Task<Result<void>> Netease::update_playlist(std::string id, PlaylistUpdate update) {
        co_await ok(done(co_await client.call("/api/playlist/update/name", std::format(R"("id":"{}","name":{})", id, glz::write_json(glz::escape_bytes_t{update.name}).value()),
                                              Api::eapi, net::Retry::never)));
        if (update.about) {
            co_await ok(
                done(co_await client.call("/api/playlist/desc/update", std::format(R"("id":"{}","desc":{})", id, glz::write_json(glz::escape_bytes_t{*update.about}).value()),
                                          Api::eapi, net::Retry::never)));
        }
        if (update.hidden && !*update.hidden) {
            (void)co_await client.call("/api/playlist/update/privacy", std::format(R"("id":{},"privacy":0)", id), Api::eapi, net::Retry::never);
        }
        co_return Result<void>{};
    }

    Task<Result<void>> Netease::delete_playlist(std::string id) {
        co_return done(co_await client.call("/api/playlist/remove", std::format(R"("ids":"[{}]")", id), Api::weapi, net::Retry::never));
    }

    Task<Result<void>> Netease::edit_playlist(std::string id, std::vector<Track> tracks, bool add) {
        std::vector<std::string> ids;
        ids.reserve(tracks.size());
        for (auto &track : tracks) {
            ids.push_back(std::move(track.id));
        }
        auto fields = [&](std::string_view ids) {
            return std::format(R"("op":"{}","pid":"{}","trackIds":{},"imme":"true")", add ? "add" : "del", id, glz::write_json(ids).value());
        };
        Reply r = co_await client.call("/api/playlist/manipulate/tracks", fields(glz::write_json(ids).value()), Api::eapi, net::Retry::never);
        // The server sometimes answers 512 for a single id; listing it twice goes through.
        if (r.code == 512 && ids.size() == 1) {
            ids.push_back(ids.front());
            r = co_await client.call("/api/playlist/manipulate/tracks", fields(glz::write_json(ids).value()), Api::eapi, net::Retry::never);
        }
        if (r.code == 502 && add) {
            co_return std::unexpected("This song is already in the playlist");
        }
        co_return done(r);
    }

    Task<Result<std::vector<Card>>> Netease::collected_playlists() {
        auto user = co_await ok(co_await account());
        auto playlists = co_await ok(co_await user_playlists(user.id));
        std::erase_if(playlists.second, [](const Card &card) {
            return card.owned;
        });
        co_return std::move(playlists.second);
    }

    Task<Result<void>> Netease::collect_playlist(std::string id, bool on) {
        co_return done(co_await client.call(on ? "/api/playlist/subscribe" : "/api/playlist/unsubscribe", std::format(R"("id":{})", id), Api::weapi, net::Retry::never));
    }

    Task<Result<void>> Netease::reorder_playlist(std::string id, std::vector<Track> tracks) {
        std::vector<std::string> ids;
        ids.reserve(tracks.size());
        for (const auto &track : tracks) {
            ids.push_back(track.id);
        }
        co_return done(
            co_await client.call("/api/playlist/manipulate/tracks",
                                 std::format(R"("pid":{},"trackIds":{},"op":"update")", glz::write_json(id).value(), glz::write_json(glz::write_json(ids).value()).value()),
                                 Api::eapi, net::Retry::never));
    }

    Task<Result<CommentPage>> Netease::comments(Subject subject, std::string id, bool hot, int page, std::string cursor) {
        // Hot comments page by an offset, the newest by the time of the last one; the server hands back either.
        if (cursor.empty()) {
            cursor = hot ? "normalHot#0" : "0";
        }
        co_return parse_comments(
            co_await client.call("/api/v2/resource/comments", std::format(R"("threadId":"{}","pageNo":{},"showInner":true,"pageSize":20,"cursor":{},"sortType":{})",
                                                                          comment_thread(subject, id), page, glz::write_json(glz::escape_bytes_t{cursor}).value(), hot ? 2 : 3)));
    }

    Result<CommentPage> parse_comments(const Reply &reply, bool replies) {
        return parse<CommentsReply>(reply).and_then([&](auto r) -> Result<CommentPage> {
            if (!r.data) {
                return std::unexpected("NetEase Music returned no comment list");
            }
            CommentPage out;
            const CommentsData &d = *r.data;
            out.total = d.totalCount;
            out.more = d.hasMore.value_or(false);
            out.cursor = replies ? std::to_string(d.time) : d.cursor.value_or("");
            if (d.comments) {
                for (const auto &c : *d.comments) {
                    if (c.commentId == 0) {
                        return std::unexpected("NetEase Music returned a comment without an ID");
                    }
                    Comment &m = out.comments.emplace_back();
                    m.id = std::to_string(c.commentId);
                    if (c.user) {
                        m.user = c.user->nickname.value_or(""), m.avatar = https(c.user->avatarUrl.value_or(""));
                        m.user_id = c.user->userId ? std::to_string(c.user->userId) : "";
                    }
                    m.text = trimmed(c.content);
                    m.time = c.timeStr.value_or("");
                    m.likes = c.likedCount;
                    m.liked = c.liked.value_or(false);
                    m.owned = c.owner.value_or(false);
                    m.replies = c.replyCount.value_or(0);
                    m.image = https(c.contentPicUrl.value_or(""));
                    if (c.beReplied && !c.beReplied->empty()) {
                        const NReplied &b = c.beReplied->front();
                        m.reply_user = b.user ? b.user->nickname.value_or("") : "";
                        m.reply = trimmed(b.content);
                    }
                }
            }
            if (out.more && !out.comments.empty() && (replies ? d.time < 0 : out.cursor.empty())) {
                return std::unexpected("NetEase Music returned no comment pagination cursor");
            }
            return out;
        });
    }

    Task<Result<CommentPage>> Netease::comment_replies(Subject subject, std::string id, std::string root, int, std::string cursor) {
        co_return parse_comments(
            co_await client.call("/api/resource/comment/floor/get",
                                 std::format(R"("threadId":"{}","parentCommentId":"{}","time":{},"limit":20)", comment_thread(subject, id), root, cursor.empty() ? "-1" : cursor),
                                 Api::weapi),
            true);
    }

    Task<Result<void>> Netease::like_comment(Subject subject, std::string id, std::string comment, bool on) {
        co_return done(co_await client.call(on ? "/api/v1/comment/like" : "/api/v1/comment/unlike",
                                            std::format(R"("threadId":"{}","commentId":"{}")", comment_thread(subject, id), comment), Api::weapi, net::Retry::never));
    }

    Result<std::string> parse_comment_post(const Reply &reply) {
        return parse<CommentsReply>(reply).and_then([&](auto r) -> Result<std::string> {
            if (!r.comment || r.comment->commentId == 0) {
                return std::unexpected("NetEase Music returned no posted comment ID");
            }
            return std::to_string(r.comment->commentId);
        });
    }

    Task<Result<std::string>> Netease::post_comment(Subject subject, std::string id, std::string content, std::string reply, std::string) {
        std::string fields = std::format(R"("threadId":"{}","content":{})", comment_thread(subject, id), glz::write_json(glz::escape_bytes_t{content}).value());
        if (!reply.empty()) {
            fields += std::format(R"(,"commentId":"{}")", reply);
        }
        co_return parse_comment_post(
            co_await client.call(reply.empty() ? "/api/resource/comments/add" : "/api/resource/comments/reply", std::move(fields), Api::eapi, net::Retry::never));
    }

    Task<Result<void>> Netease::delete_comment(Subject subject, std::string id, std::string comment) {
        co_return done(co_await client.call("/api/resource/comments/delete", std::format(R"("threadId":"{}","commentId":"{}")", comment_thread(subject, id), comment), Api::eapi,
                                            net::Retry::never));
    }

    Result<Profile> parse_profile(const Reply &reply) {
        return parse<UserDetailReply>(reply).and_then([&](auto r) -> Result<Profile> {
            if (!r.profile || !r.profile->userId) {
                return std::unexpected("NetEase Music returned no such listener");
            }
            const NUserProfile &u = *r.profile;
            return Profile{.id = std::to_string(u.userId),
                           .name = u.nickname.value_or(""),
                           .avatar = https(u.avatarUrl.value_or("")),
                           .background = https(u.backgroundUrl.value_or("")),
                           .signature = trimmed(u.signature),
                           .location = province(u.province),
                           .level = r.level,
                           .follows = u.follows,
                           .fans = u.followeds,
                           .posts = u.eventCount,
                           .playlists = u.playlistCount,
                           .listened = r.listenSongs,
                           .days = r.createDays,
                           .vip = u.vipType > 0,
                           .followed = u.followed.value_or(false),
                           .follows_me = u.followMe.value_or(false)};
        });
    }

    Result<PeoplePage> parse_people(const Reply &reply, bool fans, int offset) {
        return parse<FollowsReply>(reply).and_then([&](auto r) -> Result<PeoplePage> {
            const auto &list = fans ? r.followeds : r.follow;
            if (!list) {
                // A hidden list comes back with the service's reason.
                std::string message = r.message.value_or(r.msg.value_or(""));
                return std::unexpected(message.empty() ? "NetEase Music returned no follow list" : std::move(message));
            }
            PeoplePage out{.total = fans && r.size ? *r.size : -1, .more = r.more.value_or(false) && !list->empty()};
            for (const auto &u : *list) {
                out.people.push_back(person(u));
            }
            if (out.more) {
                out.cursor = std::to_string(offset + static_cast<int>(list->size()));
            }
            return out;
        });
    }

    Result<PostPage> parse_posts(const Reply &reply) {
        return parse<EventsReply>(reply).and_then([&](auto r) -> Result<PostPage> {
            const auto &list = r.events ? r.events : r.event;
            if (!list) {
                return std::unexpected("NetEase Music returned no posts");
            }
            PostPage out{.more = r.more.value_or(false) && !list->empty()};
            for (const auto &e : *list) {
                if (e.id) {
                    out.posts.push_back(post(e));
                }
            }
            if (out.more) {
                if (r.lasttime < 0) {
                    return std::unexpected("NetEase Music returned no post pagination cursor");
                }
                out.cursor = std::to_string(r.lasttime);
            }
            return out;
        });
    }

    Result<Ranking> parse_ranking(const Reply &reply, bool all_time) {
        if (reply.code == -2) {
            return Ranking{.hidden = true};
        }
        return parse<RankingReply>(reply).and_then([&](auto r) -> Result<Ranking> {
            const auto &list = all_time ? r.allData : r.weekData;
            if (!list) {
                return std::unexpected("NetEase Music returned no listening ranking");
            }
            Ranking out;
            for (const auto &entry : *list) {
                if (entry.song) {
                    out.tracks.push_back(track(*entry.song));
                    out.plays.push_back(entry.playCount);
                    out.scores.push_back(std::clamp(entry.score, 0, 100));
                }
            }
            return out;
        });
    }

    Task<Result<Profile>> Netease::profile(std::string uid) {
        co_return parse_profile(co_await client.call("/api/v1/user/detail/" + uid, "", Api::weapi));
    }

    Task<Result<PeoplePage>> Netease::people(std::string uid, bool fans, std::string cursor) {
        int offset = 0;
        if (!cursor.empty()) {
            const auto [end, ec] = std::from_chars(cursor.data(), cursor.data() + cursor.size(), offset);
            if (ec != std::errc{} || end != cursor.data() + cursor.size() || offset < 0) {
                co_return std::unexpected("Invalid page cursor");
            }
        }
        if (fans) {
            co_return parse_people(
                co_await client.call("/api/user/getfolloweds/" + uid, std::format(R"("userId":{},"time":"0","limit":30,"offset":{},"getcounts":"true")", uid, offset)), true,
                offset);
        }
        co_return parse_people(co_await client.call("/api/user/getfollows/" + uid, std::format(R"("offset":{},"limit":30,"order":true)", offset), Api::weapi), false, offset);
    }

    Task<Result<void>> Netease::follow_user(std::string uid, bool on) {
        co_return done(co_await client.call(std::format("/api/user/{}/{}", on ? "follow" : "delfollow", uid), "", Api::weapi, net::Retry::never));
    }

    Task<Result<PostPage>> Netease::posts(std::string uid, std::string cursor) {
        co_return parse_posts(co_await client.call("/api/event/get/" + uid, std::format(R"("getcounts":true,"time":{},"limit":20,"total":false)", cursor.empty() ? "-1" : cursor)));
    }

    Task<Result<PostPage>> Netease::feed(std::string cursor) {
        co_return parse_posts(co_await client.call("/api/v1/event/get", std::format(R"("pagesize":20,"lasttime":{})", cursor.empty() ? "-1" : cursor), Api::weapi));
    }

    Task<Result<void>> Netease::like_post(Post post, bool on) {
        co_return done(co_await client.call(on ? "/api/resource/like" : "/api/resource/unlike", std::format(R"("threadId":"{}")", comment_thread(Subject::post, post.thread)),
                                            Api::weapi, net::Retry::never));
    }

    Task<Result<void>> Netease::delete_post(std::string id) {
        co_return done(co_await client.call("/api/event/delete", std::format(R"("id":{})", glz::write_json(id).value()), Api::weapi, net::Retry::never));
    }

    Task<Result<void>> Netease::share(std::string text, std::optional<Track> track) {
        co_return done(co_await client.call(
            "/api/share/friends/resource",
            std::format(R"("type":"{}","msg":{},"id":"{}")", track ? "song" : "noresource", glz::write_json(glz::escape_bytes_t{text}).value(), track ? track->id : ""), Api::weapi,
            net::Retry::never));
    }

    Task<Result<void>> Netease::forward(Post post, std::string text) {
        co_return done(co_await client.call("/api/event/forward",
                                            std::format(R"("forwards":{},"id":{},"eventUserId":{})", glz::write_json(glz::escape_bytes_t{text}).value(),
                                                        glz::write_json(post.id).value(), glz::write_json(post.author.id).value()),
                                            Api::weapi, net::Retry::never));
    }

    Task<Result<Ranking>> Netease::ranking(std::string uid, bool all_time) {
        co_return parse_ranking(co_await client.call("/api/v1/play/record", std::format(R"("uid":{},"type":{})", uid, all_time ? 0 : 1), Api::weapi), all_time);
    }

    // Listening reports encode every value as a string; a completed play record ends with "playend".
    Task<void> Netease::report_start(std::string id, std::string source) {
        std::string logs = std::format(R"([{{"action":"startplay","json":{{"id":"{}","type":"song","mainsite":"1","mainsiteWeb":"1","content":"id={}"}}}}])", id, source);
        co_await client.call("/api/feedback/weblog", std::format(R"("logs":{})", glz::write_json(logs).value()), Api::clientlog, net::Retry::never);
    }

    Task<void> Netease::report_play(std::string id, std::string source, int seconds) {
        std::string logs = std::format(R"([{{"action":"play","json":{{"download":0,"end":"playend","id":"{}","sourceId":"{}","time":"{}","type":"song","wifi":0,)"
                                       R"("source":"list","mainsite":"1","mainsiteWeb":"1","content":"id={}"}}}}])",
                                       id, source, seconds, source);
        co_await client.call("/api/feedback/weblog", std::format(R"("logs":{})", glz::write_json(logs).value()), Api::clientlog, net::Retry::never);
    }

} // namespace lyren::ncm
