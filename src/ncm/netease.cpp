#include "ncm/netease.hpp"
#include "core/i18n.hpp"

#include <glaze/glaze.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <iterator>
#include <ranges>
#include <map>
#include <source_location>
#include <tuple>
#include <unordered_map>

#include "core/json.hpp"
#include "core/log.hpp"
#include "core/time.hpp"

namespace lyren::ncm {

    // Response models. NetEase sends null for many fields, so most are optional; unknown keys are skipped.
    namespace {

        using Str = std::optional<std::string>;
        using Strs = std::optional<std::vector<std::string>>;

        struct NArtist {
            uint64_t id = 0;
            Str name;
        };
        struct NAlbum {
            uint64_t id = 0;
            Str name, picUrl;
        };
        struct NQuality {
            int32_t br = 0;
        };
        struct NPrivilege {
            uint64_t id = 0;
            int st = 0, fee = 0, payed = 0;
            std::optional<bool> cs;
            Str plLevel, playMaxBrLevel, maxBrLevel;
        };
        // Newer endpoints use ar/al/dt, older ones artists/album/duration.
        struct NSong {
            uint64_t id = 0;
            Str name;
            std::optional<std::vector<NArtist>> ar, artists;
            std::optional<NAlbum> al, album;
            uint32_t dt = 0, duration = 0;
            int fee = 0;
            Strs alia, tns, alias, transNames;
            std::optional<NQuality> l, m, h, sq, hr;
            std::optional<NPrivilege> privilege;
        };
        struct NCreator {
            Str nickname;
            uint64_t userId = 0;
        };
        struct NPlaylist {
            uint64_t id = 0;
            Str name, coverImgUrl, picUrl, updateFrequency;
            int32_t trackCount = 0;
            std::optional<NCreator> creator;
            int specialType = 0;
            int privacy = 0;
            std::optional<bool> subscribed;
        };
        struct NAlbumInfo {
            uint64_t id = 0;
            Str name, picUrl;
            std::optional<NArtist> artist;
            std::optional<std::vector<NArtist>> artists;
            int64_t publishTime = 0;
            int32_t size = 0;
        };
        struct NArtistInfo {
            uint64_t id = 0;
            Str name, picUrl, img1v1Url;
            int32_t musicSize = 0, albumSize = 0;
        };

        // A listener as lists, searches and posts describe them.
        struct NUser {
            uint64_t userId = 0;
            Str nickname, avatarUrl, signature;
            std::optional<int32_t> followeds;
            std::optional<bool> followed, mutual;
        };

        struct SearchResult {
            std::optional<std::vector<NSong>> songs;
            std::optional<std::vector<NAlbumInfo>> albums;
            std::optional<std::vector<NArtistInfo>> artists;
            std::optional<std::vector<NPlaylist>> playlists;
            std::optional<std::vector<NUser>> userprofiles;
            int32_t songCount = 0, albumCount = 0, artistCount = 0, playlistCount = 0, userprofileCount = 0;
        };
        struct SearchReply {
            std::optional<SearchResult> result;
        };

        struct NTrial {
            double start = 0, end = 0;
        };
        struct NUrl {
            Str url, level, type, encodeType;
            int32_t br = 0, sr = 0;
            std::optional<NTrial> freeTrialInfo;
            std::optional<float> gain, peak;
        };
        struct UrlReply {
            std::optional<std::vector<NUrl>> data;
        };

        struct NLyric {
            Str lyric;
        };
        struct NLyricUser {
            Str nickname;
        };
        struct LyricReply {
            std::optional<NLyric> lrc, tlyric, yrc, ytlrc, romalrc, yromalrc;
            std::optional<NLyricUser> lyricUser, transUser;
        };

        struct NTrackId {
            uint64_t id = 0;
        };
        struct NPlaylistDetail {
            Str name, coverImgUrl, description;
            Strs tags;
            int64_t playCount = -1, subscribedCount = -1;
            int32_t trackCount = -1;
            int specialType = 0, privacy = 0;
            std::optional<bool> subscribed;
            std::optional<NCreator> creator;
            std::optional<std::vector<NSong>> tracks;
            std::optional<std::vector<NTrackId>> trackIds;
        };
        struct PlaylistReply {
            std::optional<NPlaylistDetail> playlist;
            std::optional<std::vector<NPrivilege>> privileges;
        };
        struct SongsReply {
            std::optional<std::vector<NSong>> songs;
            std::optional<std::vector<NPrivilege>> privileges;
        };
        struct NAlbumFull {
            Str name, picUrl, description, company;
            int64_t publishTime = 0;
            std::optional<std::vector<NArtist>> artists;
        };
        struct AlbumReply {
            std::optional<std::vector<NSong>> songs;
            std::optional<std::vector<NPrivilege>> privileges;
            std::optional<NAlbumFull> album;
        };
        struct ArtistReply {
            std::optional<std::vector<NSong>> hotSongs;
        };
        struct PlaylistsReply {
            std::optional<std::vector<NPlaylist>> playlist, result, list, recommend;
            bool more = false;
        };
        struct NewAlbumsReply {
            std::optional<std::vector<NAlbumInfo>> albums;
            int total = 0;
        };
        struct DailyData {
            std::optional<std::vector<NSong>> dailySongs;
        };
        struct DailyReply {
            std::optional<DailyData> data;
        };
        struct DislikeReply {
            std::optional<NSong> data;
        };
        struct SuggestMatch {
            Str keyword;
        };
        struct SuggestResult {
            std::optional<std::vector<SuggestMatch>> allMatch;
        };
        struct SuggestReply {
            std::optional<SuggestResult> result;
        };
        struct NHeartbeat {
            std::optional<NSong> songInfo;
        };
        struct HeartbeatReply {
            std::optional<std::vector<NHeartbeat>> data;
        };
        struct NRecord {
            std::optional<NSong> data;
        };
        struct RecordsData {
            std::optional<std::vector<NRecord>> list;
        };
        struct RecordsReply {
            std::optional<RecordsData> data;
        };
        struct FmReply {
            std::optional<std::vector<NSong>> data;
        };
        struct NCloud {
            std::optional<NSong> simpleSong;
        };
        struct CloudReply {
            std::optional<std::vector<NCloud>> data;
            std::optional<bool> hasMore;
            glz::raw_json size, maxSize;
        };
        struct TrashReply {
            std::optional<std::vector<NSong>> data, trashSongs;
        };
        struct IdsReply {
            std::optional<std::vector<uint64_t>> ids;
        };
        struct QrKeyReply {
            Str unikey;
        };
        struct QrCheckReply {
            Str nickname, avatarUrl;
        };
        struct SquareReply {
            std::optional<std::vector<NPlaylist>> playlists;
            int32_t total = 0;
        };
        struct NCategory {
            Str name;
            int category = 0;
            bool hot = false;
        };
        struct CatalogueReply {
            std::optional<std::vector<NCategory>> sub;
            std::optional<std::map<std::string, std::string>> categories;
        };
        struct NArtistHead {
            Str name, avatar;
            Strs alias, transNames;
            int32_t musicSize = 0, albumSize = 0;
        };
        struct NChorus {
            int64_t id = 0;
            double startTime = 0, endTime = 0;
        };
        struct ChorusReply {
            std::optional<std::vector<NChorus>> chorus;
        };
        struct ArtistHeadData {
            std::optional<NArtistHead> artist;
        };
        struct ArtistHeadReply {
            std::optional<ArtistHeadData> data;
        };
        struct FollowedReply {
            std::optional<bool> followed;
        };
        struct ArtistSongsReply {
            std::optional<std::vector<NSong>> songs;
            int32_t total = 0;
        };
        struct ArtistAlbumsReply {
            std::optional<std::vector<NAlbumInfo>> hotAlbums;
            std::optional<NArtistInfo> artist;
        };
        struct NSection {
            Str ti, txt;
        };
        struct IntroReply {
            Str briefDesc;
            std::optional<std::vector<NSection>> introduction;
        };
        struct CollectedReply {
            std::optional<bool> isSub;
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
        struct NProfile {
            uint64_t userId = 0;
            Str nickname, avatarUrl;
            int32_t vipType = 0;
        };
        struct AccountReply {
            std::optional<NProfile> profile;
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

        constexpr glz::opts lax{.error_on_unknown_keys = false};

        template <class T>
        Result<T> parse(const Reply &r, std::source_location origin = std::source_location::current()) {
            if (!r.error.empty()) {
                return std::unexpected(r.error);
            }
            T v{};
            if (auto e = glz::read<lax>(v, r.body)) {
                log::warn("ncm {} at line {}: {} at byte {} ({} bytes)", origin.function_name(), origin.line(), glz::format_error(e.ec), e.count, r.body.size());
                return std::unexpected("Could not parse server response");
            }
            return v;
        }

        std::string https(std::string url) {
            return canonical_image_url(std::move(url));
        }

        Entitlement entitlement_of(int fee, const std::optional<NPrivilege> &priv) {
            if (priv) {
                if (priv->cs.value_or(false)) {
                    return Entitlement::free;
                }
                if (priv->st < 0) {
                    return Entitlement::unplayable;
                }
                const int f = priv->fee ? priv->fee : fee;
                if (f == 4 && priv->payed == 0) {
                    return Entitlement::paid_album;
                }
                if (f == 1 && priv->payed == 0) {
                    return Entitlement::vip;
                }
                return Entitlement::free;
            }
            return fee == 4 ? Entitlement::paid_album : fee == 1 ? Entitlement::vip : Entitlement::free;
        }

        void attach_privileges(std::vector<NSong> &songs, const std::vector<NPrivilege> &privs) {
            std::unordered_map<uint64_t, const NPrivilege *> by_id;
            bool indexed = false;
            for (size_t i = 0; i < songs.size(); ++i) {
                if (songs[i].privilege) {
                    continue;
                }
                if (i < privs.size() && (privs[i].id == 0 || privs[i].id == songs[i].id)) {
                    songs[i].privilege = privs[i];
                    continue;
                }
                if (!indexed) {
                    indexed = true;
                    by_id.reserve(privs.size());
                    for (const auto &p : privs) {
                        if (p.id) {
                            by_id.try_emplace(p.id, &p);
                        }
                    }
                }
                if (auto it = by_id.find(songs[i].id); it != by_id.end()) {
                    songs[i].privilege = *it->second;
                }
            }
        }

        Track track(const NSong &s) {
            Track t{.id = std::to_string(s.id), .title = s.name.value_or("")};
            if (const auto &ar = s.ar ? s.ar : s.artists) {
                set_track_artists(
                    t, *ar,
                    [](const NArtist &a) {
                        return a.id ? std::to_string(a.id) : std::string{};
                    },
                    [](const NArtist &a) -> std::string_view {
                        return a.name ? std::string_view(*a.name) : std::string_view{};
                    });
            }
            if (const auto &al = s.al ? s.al : s.album) {
                t.album = al->name.value_or("");
                t.album_id = std::to_string(al->id);
                t.cover = https(al->picUrl.value_or(""));
            }
            for (const Strs *names : {&s.tns, &s.transNames, &s.alia, &s.alias}) {
                if (*names && !(*names)->empty()) {
                    t.alias = (*names)->front();
                    break;
                }
            }
            t.duration = static_cast<int>((s.dt > 0 ? s.dt : s.duration) / 1000);
            if (s.privilege && s.privilege->cs.value_or(false)) {
                t.cloud = true;
            }
            t.entitlement = entitlement_of(s.fee, s.privilege);
            return t;
        }

        std::vector<Track> tracks_of(const std::optional<std::vector<NSong>> &songs) {
            std::vector<Track> out;
            if (!songs) {
                return out;
            }
            out.reserve(songs->size());
            for (const auto &s : *songs) {
                out.push_back(track(s));
            }
            return out;
        }

        Card playlist_card(const NPlaylist &p) {
            Card c{.kind = CardKind::playlist, .id = std::to_string(p.id), .title = p.name.value_or("")};
            c.cover = https(p.coverImgUrl.value_or(p.picUrl.value_or("")));
            c.count = static_cast<int>(p.trackCount);
            c.subtitle = p.updateFrequency.value_or("");
            c.count_kind = p.updateFrequency ? Card::Count::none : Card::Count::songs;
            c.collectable = p.specialType != 5 && p.privacy != 10;
            c.hidden = p.privacy == 10;
            return c;
        }

        // Search results and the square name the creator too.
        Card listed_playlist(const NPlaylist &p) {
            Card c = playlist_card(p);
            if (p.creator && p.creator->nickname) {
                c.subtitle = *p.creator->nickname;
                c.count_kind = Card::Count::songs;
            }
            return c;
        }

        std::string names(const std::optional<std::vector<NArtist>> &artists) {
            std::string out;
            if (artists) {
                for (const auto &a : *artists) {
                    out += (out.empty() ? "" : " / ") + a.name.value_or("");
                }
            }
            return out;
        }

        Card album_card(const NAlbumInfo &a) {
            std::string artist = a.artists ? names(a.artists) : a.artist ? a.artist->name.value_or("") : "";
            std::string year = a.publishTime > 0 ? std::format("{:%Y}", local_calendar(std::chrono::milliseconds(a.publishTime)).date) : "";
            return {.kind = CardKind::album,
                    .id = std::to_string(a.id),
                    .title = a.name.value_or(""),
                    .subtitle = artist.empty() ? year
                                : year.empty() ? artist
                                               : artist + " · " + year,
                    .cover = https(a.picUrl.value_or("")),
                    .count = static_cast<int>(a.size),
                    .count_kind = Card::Count::songs};
        }

        Result<void> done(const Reply &r) {
            if (!r.error.empty()) {
                return std::unexpected(r.error);
            }
            if (!r.has_code) {
                return std::unexpected("Could not parse server response");
            }
            return {};
        }

        std::string comment_thread(Subject subject, std::string_view id) {
            static constexpr std::array prefixes = {"R_SO_4_", "R_AL_3_", "A_PL_0_", "A_EV_2_"};
            return std::string(prefixes[static_cast<size_t>(subject)]) + std::string(id);
        }

        Person person(const NUser &u) {
            return {.id = std::to_string(u.userId),
                    .name = u.nickname.value_or(""),
                    .avatar = https(u.avatarUrl.value_or("")),
                    .signature = trimmed(u.signature),
                    .fans = u.followeds.value_or(-1),
                    .followed = u.followed.value_or(false),
                    .follows_me = u.mutual.value_or(false)};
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

        Task<Result<std::vector<NSong>>> song_details(Client &client, std::span<const NTrackId> ids) {
            std::vector<NSong> songs;
            for (auto batch : ids | std::views::chunk(500)) {
                const auto c = glz::write_json(batch).value();
                auto r = co_await ok(parse<SongsReply>(co_await client.call("/api/v3/song/detail", std::format(R"("c":{})", glz::write_json(c).value()), Api::weapi)));
                if (r.songs) {
                    if (r.privileges) {
                        attach_privileges(*r.songs, *r.privileges);
                    }
                    songs.append_range(std::views::as_rvalue(*r.songs));
                }
            }
            co_return songs;
        }

        PlaylistInfo playlist_detail(const NPlaylistDetail &p) {
            PlaylistInfo info;
            info.title = p.name.value_or("");
            info.cover = https(p.coverImgUrl.value_or(""));
            if (p.creator) {
                info.creator = p.creator->nickname.value_or("");
                if (p.creator->userId) {
                    info.creator_id = std::to_string(p.creator->userId);
                }
            }
            info.about = trimmed(p.description);
            if (p.tags) {
                info.tags.reserve(p.tags->size());
                for (const auto &tag : *p.tags) {
                    if (auto t = trimmed(tag); !t.empty()) {
                        info.tags.push_back(std::move(t));
                    }
                }
            }
            info.play_count = p.playCount;
            info.subscribed_count = p.subscribedCount;
            info.count = p.trackCount;
            info.collected = p.subscribed;
            info.collectable = p.specialType != 5 && p.privacy != 10;
            info.commentable = p.privacy != 10;
            info.hidden = p.privacy == 10;
            return info;
        }
    } // namespace

    Netease::Netease(Loop &loop, net::Http &http, std::string base_url)
    : client(loop, http, std::move(base_url)) {
        capabilities = {.toplists = true,
                        .square = true,
                        .square_sort = true,
                        .radio = true,
                        .radio_dislike = true,
                        .similar = true,
                        .artist_intro = true,
                        .artist_song_sort = true,
                        .song_credits = true,
                        .library = true,
                        .likes = true,
                        .playlist_edit = true,
                        .playlist_order = true,
                        .private_playlists = true,
                        .playlist_about = true,
                        .collect_playlists = true,
                        .collect_albums = true,
                        .follow_artists = true,
                        .comments = {true, true, true, true},
                        .comment_sort = true,
                        .comment_replies = true,
                        .comment_likes = true,
                        .comment_post = true,
                        .comment_delete = true,
                        .qr_login = true,
                        .profiles = true,
                        .people = true,
                        .follow_users = true,
                        .posts = true,
                        .post_write = true,
                        .ranking = true,
                        .profile_playlists = true};
        capabilities.search[4] = true;
        features.daily.songs = [this] {
            return daily();
        };
        features.daily.playlists = [this] {
            return daily_playlists();
        };
        features.daily.dislike = [this](std::string id) {
            return dislike_daily(std::move(id));
        };
        release_categories[0] = {{"0", "All"}, {"7", "Chinese"}, {"96", "Western"}, {"8", "Japan"}, {"16", "Korea"}};
        release_categories[1] = {{"ALL", "All"}, {"ZH", "Chinese"}, {"EA", "Western"}, {"JP", "Japan"}, {"KR", "Korea"}};
        features.reporting.start = [this](std::string id, std::string source) {
            return report_start(std::move(id), std::move(source));
        };
        features.reporting.play = [this](std::string id, std::string source, int seconds) {
            return report_play(std::move(id), std::move(source), seconds);
        };
        radio_modes = {{"DEFAULT", "Personal"},       {"FAMILIAR", "Familiar"},          {"EXPLORE", "Explore"},       {"SCENE:FOCUS", "Focus"},
                       {"SCENE:EXERCISE", "Workout"}, {"SCENE:NIGHT_EMO", "Late night"}, {"SCENE:SLEEP_HELP", "Sleep"}};
        features.exclusions.list = [this](DislikeKind kind) {
            return dislikes(kind);
        };
        features.exclusions.set = [this](Dislike item, bool on) {
            return set_dislike(std::move(item), on);
        };
        features.cloud.list = [this] {
            return cloud();
        };
        features.cloud.remove = [this](std::span<const Track> tracks) {
            return remove_cloud(tracks);
        };
        features.recent_plays = [this] {
            return recent_plays();
        };
        features.heartbeat = [this](std::string seed, std::string playlist) {
            return heartbeat(std::move(seed), std::move(playlist));
        };
        features.radar = [this] {
            return radar();
        };
    }

    Task<Result<void>> Netease::initialize() {
        client.ensure_fingerprint();
        if (client.logged_in()) {
            (void)co_await client.call("/api/login/token/refresh", "", Api::weapi, net::Retry::never);
        }
        co_return Result<void>{};
    }

    Task<Result<std::vector<std::string>>> Netease::search_suggest(std::string query) {
        co_return parse<SuggestReply>(co_await client.call("/api/search/suggest/keyword", std::format(R"("s":{})", glz::write_json(glz::escape_bytes_t{query}).value())))
            .transform([](SuggestReply r) {
                std::vector<std::string> out;
                if (r.result && r.result->allMatch) {
                    out.reserve(r.result->allMatch->size());
                    for (const auto &m : *r.result->allMatch) {
                        if (m.keyword && !m.keyword->empty()) {
                            out.push_back(*m.keyword);
                        }
                    }
                }
                return out;
            });
    }

    Task<Result<Batch>> Netease::search(std::string query, SearchKind kind, int offset, int limit) {
        if (!capabilities.supports_search(kind)) {
            co_return std::unexpected("Unsupported search category");
        }
        static constexpr std::array types = {1, 10, 100, 1000, 1002};
        co_return parse<SearchReply>(
            co_await client.call("/api/cloudsearch/pc", std::format(R"("s":{},"type":{},"limit":{},"offset":{},"total":true)", glz::write_json(glz::escape_bytes_t{query}).value(),
                                                                    types[static_cast<int>(kind)], limit, offset)))
            .transform([&](auto r) -> Batch {
                Batch page;
                if (!r.result) {
                    return page;
                }
                const SearchResult &res = *r.result;
                switch (kind) {
                    case SearchKind::tracks:
                        page.tracks = tracks_of(res.songs);
                        page.total = static_cast<int>(res.songCount);
                        break;
                    case SearchKind::albums:
                        if (res.albums) {
                            for (const auto &a : *res.albums) {
                                page.cards.push_back(album_card(a));
                            }
                        }
                        page.total = static_cast<int>(res.albumCount);
                        break;
                    case SearchKind::artists:
                        if (res.artists) {
                            for (const auto &a : *res.artists) {
                                page.cards.push_back({.kind = CardKind::artist,
                                                      .id = std::to_string(a.id),
                                                      .title = a.name.value_or(""),
                                                      .cover = https(a.picUrl.value_or(a.img1v1Url.value_or(""))),
                                                      .count = static_cast<int>(a.musicSize),
                                                      .count_kind = Card::Count::songs});
                            }
                        }
                        page.total = static_cast<int>(res.artistCount);
                        break;
                    case SearchKind::playlists:
                        if (res.playlists) {
                            for (const auto &p : *res.playlists) {
                                page.cards.push_back(listed_playlist(p));
                            }
                        }
                        page.total = static_cast<int>(res.playlistCount);
                        break;
                    case SearchKind::users:
                        if (res.userprofiles) {
                            for (const auto &u : *res.userprofiles) {
                                page.cards.push_back(user_card(person(u)));
                            }
                        }
                        page.total = static_cast<int>(res.userprofileCount);
                        break;
                }
                if (offset + limit < page.total) {
                    page.next_offset = offset + limit;
                }
                return page;
            });
    }

    Task<Result<Stream>> Netease::stream(Track t, Quality quality) {
        static constexpr std::array levels = {"standard", "higher", "exhigh", "lossless", "hires", "jymaster"};
        // Cloud-drive uploads only resolve through the older endpoint.
        std::vector<Task<Reply>> tasks;
        tasks.reserve(3);
        tasks.push_back(
            t.cloud ? client.call("/api/song/enhance/player/url", std::format(R"("ids":"[{}]","br":999000)", t.id))
                    : client.call_xeapi("/api/song/enhance/player/url/v1", {{"ids", "[" + t.id + "]"}, {"level", levels[static_cast<int>(quality)]}, {"encodeType", "flac"}}));
        const bool numeric_song = !t.id.empty() && std::ranges::all_of(t.id, [](unsigned char c) {
            return std::isdigit(c);
        });
        if (numeric_song) {
            tasks.push_back(client.call("/api/song/chorus", std::format(R"("ids":"[{}]")", t.id)));
            if (!t.cloud) {
                tasks.push_back(client.call("/api/v3/song/detail", std::format(R"("c":"[{{\"id\":{}}}]")", t.id), Api::weapi));
            }
        }
        auto replies = co_await when_all(std::move(tasks));
        co_return parse<UrlReply>(replies[0]).and_then([&](auto r) -> Result<Stream> {
            if (!r.data || r.data->empty() || !r.data->front().url || r.data->front().url->empty()) {
                return std::unexpected("This song is unavailable (membership or licensing restriction)");
            }
            const NUrl &u = r.data->front();
            Stream out{.url = https(*u.url),
                       .level = u.level.value_or(""),
                       .format = ascii_lower(u.type.value_or(u.encodeType.value_or(""))),
                       .bitrate = u.br > 0 ? u.br / 1000 : 0,
                       .sample_rate = u.sr,
                       .trial_start = u.freeTrialInfo ? u.freeTrialInfo->start : 0,
                       .gain = u.gain.value_or(0.f),
                       .peak = u.peak.value_or(0.f),
                       .trial = u.freeTrialInfo.has_value()};
            if (numeric_song) {
                if (auto c = parse<ChorusReply>(replies[1]); c && c->chorus && !c->chorus->empty()) {
                    const auto &h = c->chorus->front();
                    if (h.startTime >= 0 && h.endTime > h.startTime) {
                        out.highlight_from = h.startTime / 1000.0;
                        out.highlight_to = h.endTime / 1000.0;
                    }
                }
                if (!t.cloud && !out.trial && replies.size() > 2) {
                    if (auto d = parse<SongsReply>(replies[2]); d && d->songs && !d->songs->empty()) {
                        const auto &song = d->songs->front();
                        uint8_t avail = (song.l ? quality_bit(Quality::standard) : 0) | (song.m ? quality_bit(Quality::higher) : 0) | (song.h ? quality_bit(Quality::exhigh) : 0) |
                                        (song.sq ? quality_bit(Quality::lossless) : 0) | (song.hr ? quality_bit(Quality::hires) : 0);
                        std::optional<Quality> cap;
                        if (d->privileges && !d->privileges->empty()) {
                            const auto &pr = d->privileges->front();
                            const auto pl = pr.plLevel ? parse_quality_level(*pr.plLevel) : std::nullopt;
                            const auto pmax = pr.playMaxBrLevel ? parse_quality_level(*pr.playMaxBrLevel) : std::nullopt;
                            const auto mmax = pr.maxBrLevel ? parse_quality_level(*pr.maxBrLevel) : std::nullopt;
                            if (pl == Quality::master || pmax == Quality::master || mmax == Quality::master) {
                                avail |= quality_bit(Quality::master);
                            }
                            cap = pl ? pl : pmax;
                        }
                        if (cap) {
                            const uint8_t up_to = static_cast<uint8_t>((1u << (static_cast<uint8_t>(*cap) + 1u)) - 1u);
                            avail = avail ? (avail & up_to) : up_to;
                        }
                        if (avail) {
                            if (const auto g = parse_quality_level(out.level)) {
                                avail |= quality_bit(*g);
                            }
                            out.available_qualities = avail;
                        }
                    }
                }
            }
            return out;
        });
    }

    Task<Result<std::vector<LyricLine>>> Netease::lyrics(Track t) {
        co_return parse<LyricReply>(co_await client.call("/api/song/lyric/v1", std::format(R"("id":{},"cp":false,"tv":0,"lv":0,"rv":0,"kv":0,"yv":0,"ytv":0,"yrv":0)", t.id)))
            .transform([](const LyricReply &r) {
                auto text = [](const std::optional<NLyric> &l) -> std::string_view {
                    return l && l->lyric ? std::string_view{*l->lyric} : std::string_view{};
                };
                const auto lrc = text(r.lrc), yrc = text(r.yrc), ytlrc = text(r.ytlrc), yromalrc = text(r.yromalrc);
                // The word-timed translation and romanization follow the yrc line starts.
                return parse_lyrics(lrc, yrc.empty() || ytlrc.empty() ? text(r.tlyric) : ytlrc, yrc, yrc.empty() || yromalrc.empty() ? text(r.romalrc) : yromalrc);
            });
    }

    Task<Result<PlaylistInfo>> Netease::playlist(Card card) {
        auto r = co_await ok(parse<PlaylistReply>(co_await client.call("/api/v6/playlist/detail", std::format(R"("id":{},"n":100000,"s":8)", card.id))));
        if (!r.playlist) {
            co_return std::unexpected("NetEase Music returned no playlist details");
        }
        if (r.playlist->tracks && r.privileges) {
            attach_privileges(*r.playlist->tracks, *r.privileges);
        }
        PlaylistInfo info = playlist_detail(*r.playlist);
        const auto &p = *r.playlist;
        const auto ids = p.trackIds ? std::span(*p.trackIds) : std::span<const NTrackId>{};
        const auto songs = p.tracks ? std::span(*p.tracks) : std::span<const NSong>{};
        if (ids.empty() || std::ranges::equal(ids, songs, {}, &NTrackId::id, &NSong::id)) {
            info.tracks = tracks_of(p.tracks);
        } else {
            // trackIds gives the order even when details are sparse, repeated or unavailable.
            std::unordered_map<uint64_t, const NSong *> by_id;
            by_id.reserve(ids.size());
            for (const auto &song : songs) {
                by_id.try_emplace(song.id, &song);
            }
            std::vector<NTrackId> missing;
            for (auto entry : ids) {
                if (by_id.try_emplace(entry.id, nullptr).second) {
                    missing.push_back(entry);
                }
            }
            auto more = co_await ok(co_await song_details(client, missing));
            for (const auto &song : more) {
                by_id[song.id] = &song;
            }
            info.tracks.reserve(ids.size());
            for (auto entry : ids) {
                if (const auto *song = by_id.at(entry.id)) {
                    info.tracks.push_back(track(*song));
                }
            }
        }
        info.count = std::max<int>(info.count, static_cast<int>(info.tracks.size()));
        co_return info;
    }

    Task<Result<std::vector<Track>>> Netease::tracks(Card card) {
        if (card.kind == CardKind::album) {
            co_return (co_await album(card.id)).transform([&](auto r) -> std::vector<Track> {
                return std::move(r.tracks);
            });
        }
        if (card.kind == CardKind::artist) {
            co_return parse<ArtistReply>(co_await client.call("/api/v1/artist/" + card.id, "", Api::weapi)).transform([&](auto r) -> std::vector<Track> {
                return tracks_of(r.hotSongs);
            });
        }
        co_return (co_await playlist(std::move(card))).transform([](PlaylistInfo r) {
            return std::move(r.tracks);
        });
    }

    Task<Result<Track>> Netease::track_detail(std::string id) {
        NTrackId entry;
        auto [end, ec] = std::from_chars(id.data(), id.data() + id.size(), entry.id);
        if (ec != std::errc{} || end != id.data() + id.size()) {
            co_return std::unexpected("Invalid song ID");
        }
        auto songs = co_await ok(co_await song_details(client, std::span(&entry, 1)));
        if (songs.empty()) {
            co_return std::unexpected("NetEase Cloud Music returned no details for this song");
        }
        co_return track(songs.front());
    }

    Task<Result<QrCode>> Netease::qr_start() {
        co_return parse<QrKeyReply>(co_await client.call("/api/login/qrcode/unikey", R"("type":3)")).and_then([&](auto r) -> Result<QrCode> {
            if (!r.unikey) {
                return std::unexpected("Could not get a QR code");
            }
            qr_key_ = *r.unikey;
            return QrCode{.text = "https://music.163.com/login?codekey=" + qr_key_};
        });
    }

    Task<Result<QrStatus>> Netease::qr_poll() {
        static constexpr std::array qr_codes{800, 801, 802, 803};
        Reply reply =
            co_await client.call("/api/login/qrcode/client/login", std::format(R"("key":{},"type":3)", glz::write_json(qr_key_).value()), Api::eapi, net::Retry::network, qr_codes);
        co_return parse<QrCheckReply>(reply).and_then([&](auto r) -> Result<QrStatus> {
            QrStatus s;
            switch (reply.code) {
                case 800:
                    s.state = QrState::expired;
                    break;
                case 801:
                    s.state = QrState::waiting;
                    break;
                case 802:
                    s.state = QrState::scanned;
                    s.nickname = r.nickname.value_or("");
                    s.avatar = https(r.avatarUrl.value_or(""));
                    break;
                case 803:
                    uid_.clear();
                    s.state = QrState::confirmed;
                    break;
                default:
                    return std::unexpected("Sign-in failed (" + std::to_string(reply.code) + ')');
            }
            return s;
        });
    }

    Task<Result<Account>> Netease::account() {
        const std::string login = client.get("MUSIC_U");
        Reply reply = co_await client.call("/api/w/nuser/account/get", "", Api::weapi);
        auto r = parse<AccountReply>(reply);
        // QR logins cannot be refreshed; once the session is gone the user has to scan again.
        if (reply.code == 301 || (r && !r->profile)) {
            if (login == client.get("MUSIC_U")) {
                client.clear_login();
                uid_.clear();
            }
            co_return std::unexpected("NetEase Music session expired; scan again to sign in");
        }
        co_return std::move(r).transform([this, &login](const AccountReply &r) {
            std::string id = std::to_string(r.profile->userId);
            if (login == client.get("MUSIC_U")) {
                uid_ = r.profile->userId ? id : std::string{};
            }
            return Account{.id = std::move(id), .name = r.profile->nickname.value_or(""), .avatar = https(r.profile->avatarUrl.value_or("")), .vip = r.profile->vipType > 0};
        });
    }

    Task<void> Netease::logout() {
        const std::string login = client.get("MUSIC_U");
        co_await client.call("/api/logout", "", Api::eapi, net::Retry::never);
        if (login == client.get("MUSIC_U")) {
            client.clear_login();
            uid_.clear();
        }
    }

    namespace {
        std::vector<Card> playlist_cards(const std::optional<std::vector<NPlaylist>> &items) {
            std::vector<Card> out;
            if (items) {
                out.reserve(items->size());
                for (const auto &p : *items) {
                    out.push_back(playlist_card(p));
                }
            }
            return out;
        }
    } // namespace

    Task<Result<std::vector<Card>>> Netease::recommended_playlists() {
        co_return parse<PlaylistsReply>(co_await client.call("/api/personalized/playlist", R"("limit":30,"total":true,"n":1000)", Api::weapi)).transform([](auto r) {
            return playlist_cards(r.result);
        });
    }

    Task<Result<std::vector<Card>>> Netease::toplists() {
        co_return parse<PlaylistsReply>(co_await client.call("/api/toplist", "")).transform([](auto r) {
            return playlist_cards(r.list);
        });
    }

    Result<std::vector<Track>> parse_new_songs(const Reply &reply) {
        return parse<FmReply>(reply).and_then([&](auto r) -> Result<std::vector<Track>> {
            if (!r.data) {
                return std::unexpected("NetEase Music returned no new songs");
            }
            return tracks_of(r.data);
        });
    }

    Result<Batch> parse_new_albums(const Reply &reply, int offset) {
        return parse<NewAlbumsReply>(reply).and_then([&](auto r) -> Result<Batch> {
            if (!r.albums) {
                return std::unexpected("NetEase Music returned no new albums");
            }
            Batch out{.total = r.total, .next_offset = !r.albums->empty() && offset + 20 < r.total ? offset + 20 : -1};
            for (const auto &a : *r.albums) {
                out.cards.push_back(album_card(a));
            }
            return out;
        });
    }

    Task<Result<std::vector<Track>>> Netease::new_songs(std::string area) {
        co_return parse_new_songs(co_await client.call("/api/v1/discovery/new/songs", std::format(R"("areaId":{},"total":true)", area), Api::weapi));
    }

    Task<Result<Batch>> Netease::new_albums(std::string area, int offset) {
        co_return parse_new_albums(
            co_await client.call("/api/album/new", std::format(R"("area":{},"limit":20,"offset":{},"total":true)", glz::write_json(area).value(), offset), Api::weapi), offset);
    }

    Task<Result<std::vector<Track>>> Netease::daily() {
        co_return parse<DailyReply>(co_await client.call("/api/v3/discovery/recommend/songs", "", Api::weapi)).transform([&](auto r) -> std::vector<Track> {
            return r.data ? tracks_of(r.data->dailySongs) : std::vector<Track>{};
        });
    }

    Task<Result<std::vector<Card>>> Netease::daily_playlists() {
        co_return parse<PlaylistsReply>(co_await client.call("/api/v1/discovery/recommend/resource", "", Api::weapi)).transform([](auto r) {
            return playlist_cards(r.recommend);
        });
    }

    Task<Result<std::optional<Track>>> Netease::dislike_daily(std::string id) {
        co_return parse<DislikeReply>(
            co_await client.call("/api/v2/discovery/recommend/dislike", std::format(R"("resId":{},"resType":4,"sceneType":1)", id), Api::weapi, net::Retry::never))
            .transform([&](auto r) -> std::optional<Track> {
                if (!r.data) {
                    return std::nullopt;
                }
                return track(*r.data);
            });
    }

    Task<Result<std::vector<Track>>> Netease::heartbeat(std::string seed, std::string playlist) {
        co_return parse<HeartbeatReply>(co_await client.call("/api/playmode/intelligence/list",
                                                             std::format(R"("songId":{},"type":"fromPlayOne","playlistId":{},"startMusicId":{},"count":1)", seed, playlist, seed)))
            .transform([&](auto r) -> std::vector<Track> {
                std::vector<Track> out;
                if (r.data) {
                    for (const auto &d : *r.data) {
                        if (d.songInfo) {
                            out.push_back(track(*d.songInfo));
                        }
                    }
                }
                return out;
            });
    }

    Task<Result<std::vector<Track>>> Netease::similar(std::string id) {
        co_return parse<SongsReply>(co_await client.call("/api/v1/discovery/simiSong", std::format(R"("songid":{},"limit":50,"offset":0)", id), Api::weapi))
            .transform([&](auto r) -> std::vector<Track> {
                return tracks_of(r.songs);
            });
    }

    Task<Result<std::vector<Track>>> Netease::radar() {
        co_return (co_await playlist({.source = Source::netease, .id = "3136952023"})).transform([](PlaylistInfo info) {
            return std::move(info.tracks);
        });
    }

    Task<Result<std::vector<Track>>> Netease::recent_plays() {
        co_return parse<RecordsReply>(co_await client.call("/api/play-record/song/list", R"("limit":100)", Api::weapi)).transform([&](auto r) -> std::vector<Track> {
            std::vector<Track> out;
            if (r.data && r.data->list) {
                for (const auto &rec : *r.data->list) {
                    if (rec.data) {
                        out.push_back(track(*rec.data));
                    }
                }
            }
            return out;
        });
    }

    Task<Result<std::vector<Track>>> Netease::fm(std::string_view mode) {
        std::string fields;
        if (mode.starts_with("SCENE:")) {
            fields = std::format(R"("mode":"SCENE_RCMD","subMode":"{}")", mode.substr(6));
        } else if (!mode.empty() && mode != "DEFAULT") {
            fields = std::format(R"("mode":"{}")", mode);
        }
        co_return parse<FmReply>(co_await client.call("/api/v1/radio/get", fields, fields.empty() ? Api::weapi : Api::eapi)).transform([&](auto r) -> std::vector<Track> {
            return tracks_of(r.data);
        });
    }

    Task<Result<void>> Netease::fm_trash(Track track) {
        co_return done(co_await client.call("/api/radio/trash/add", std::format(R"("songId":{},"alg":"RT","time":25)", track.id), Api::weapi, net::Retry::never));
    }

    Task<Result<std::vector<Dislike>>> Netease::dislikes(DislikeKind kind) {
        if (kind != DislikeKind::song) {
            co_return std::vector<Dislike>{};
        }
        auto r = co_await ok(parse<TrashReply>(co_await client.call("/api/v1/radio/trash/get", R"("addTime":-1,"limit":500)")));
        std::vector<Dislike> out;
        const auto &songs = r.data ? r.data : r.trashSongs;
        if (songs) {
            out.reserve(songs->size());
            for (const auto &s : *songs) {
                if (!s.id) {
                    continue;
                }
                const auto &al = s.al ? s.al : s.album;
                out.push_back({.id = std::to_string(s.id),
                               .name = s.name.value_or(""),
                               .cover = al ? https(al->picUrl.value_or("")) : std::string{},
                               .source = Source::netease,
                               .kind = DislikeKind::song});
            }
        }
        co_return out;
    }

    Task<Result<void>> Netease::set_dislike(Dislike item, bool on) {
        if (item.kind != DislikeKind::song) {
            co_return std::unexpected("NetEase Music supports song exclusions only");
        }
        if (on) {
            co_return co_await fm_trash(Track{.id = std::move(item.id), .source = Source::netease});
        }
        co_return done(co_await client.call("/api/v1/radio/trash/del", std::format(R"("songIds":"[{}]")", item.id), Api::eapi, net::Retry::never));
    }

    Task<Result<CloudPage>> Netease::cloud() {
        auto parse_raw_u64 = [](std::string_view raw) -> uint64_t {
            raw = trim(raw);
            if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"') {
                raw = raw.substr(1, raw.size() - 2);
            }
            uint64_t v = 0;
            const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), v);
            return ec == std::errc{} && ptr == raw.data() + raw.size() ? v : 0;
        };
        CloudPage out;
        bool more = true;
        for (int offset = 0, page = 0; more && page < 100; offset += 500, ++page) {
            auto r = co_await ok(parse<CloudReply>(co_await client.call("/api/v1/cloud/get", std::format(R"("limit":500,"offset":{})", offset), Api::weapi)));
            if (page == 0) {
                out.used_bytes = parse_raw_u64(r.size.str);
                out.total_bytes = parse_raw_u64(r.maxSize.str);
            }
            if (r.data) {
                for (const auto &c : *r.data) {
                    if (c.simpleSong) {
                        out.tracks.push_back(track(*c.simpleSong));
                        out.tracks.back().cloud = true;
                        out.tracks.back().entitlement = Entitlement::free;
                    }
                }
            }
            more = r.hasMore.value_or(false) && r.data && !r.data->empty();
        }
        co_return out;
    }

    Task<Result<void>> Netease::remove_cloud(std::span<const Track> tracks) {
        std::string ids;
        for (const auto &t : tracks) {
            if (t.id.empty() || !std::ranges::all_of(t.id, [](unsigned char c) {
                    return std::isdigit(c);
                })) {
                continue;
            }
            if (!ids.empty()) {
                ids.push_back(',');
            }
            ids.append(t.id);
        }
        if (ids.empty()) {
            co_return Result<void>{};
        }
        co_return done(co_await client.call("/api/cloud/del", std::format(R"("songIds":[{}])", ids), Api::weapi, net::Retry::never));
    }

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

    Task<Result<Categories>> Netease::categories() {
        co_return parse<CatalogueReply>(co_await client.call("/api/playlist/catalogue", "")).transform([&](auto r) -> Categories {
            Categories out;
            if (!r.sub || !r.categories) {
                return out;
            }
            for (const auto &[key, heading] : *r.categories) {
                auto &g = out.groups.emplace_back(heading, std::vector<Category>{});
                for (const auto &c : *r.sub) {
                    if (std::to_string(c.category) == key) {
                        g.second.push_back({c.name.value_or(""), c.name.value_or("")});
                    }
                }
            }
            for (const auto &c : *r.sub) {
                if (c.hot) {
                    out.hot.push_back({c.name.value_or(""), c.name.value_or("")});
                }
            }
            return out;
        });
    }

    Task<Result<Batch>> Netease::square(std::string category, int offset, bool newest) {
        if (category.empty()) {
            category = "\u5168\u90e8";
        }
        co_return parse<SquareReply>(co_await client.call("/api/playlist/list",
                                                          std::format(R"("cat":{},"order":"{}","limit":50,"offset":{},"total":true)",
                                                                      glz::write_json(glz::escape_bytes_t{category}).value(), newest ? "new" : "hot", offset),
                                                          Api::weapi))
            .transform([&](auto r) -> Batch {
                Batch out{.total = static_cast<int>(r.total), .next_offset = offset + 50 < r.total ? offset + 50 : -1};
                if (r.playlists) {
                    for (const auto &p : *r.playlists) {
                        out.cards.push_back(listed_playlist(p));
                    }
                }
                return out;
            });
    }

    Task<Result<ArtistInfo>> Netease::artist(std::string id) {
        auto r = co_await ok(parse<ArtistHeadReply>(co_await client.call("/api/artist/head/info/get", std::format(R"("id":{})", id))));
        if (!r.data || !r.data->artist) {
            co_return std::unexpected("Artist not found");
        }
        const NArtistHead &a = *r.data->artist;
        ArtistInfo out{.name = a.name.value_or(""), .avatar = https(a.avatar.value_or("")), .songs = static_cast<int>(a.musicSize), .albums = static_cast<int>(a.albumSize)};
        for (const Strs *list : {&a.transNames, &a.alias}) {
            if (*list) {
                for (const auto &n : **list) {
                    out.alias += (out.alias.empty() ? "" : " / ") + n;
                }
            }
        }
        if (logged_in()) {
            if (auto f = parse<FollowedReply>(co_await client.call("/api/artist/detail/dynamic", std::format(R"("id":{})", id))); f && f->followed) {
                out.followed = *f->followed;
            }
        }
        co_return out;
    }

    Task<Result<Batch>> Netease::artist_songs(std::string id, int offset, bool newest) {
        co_return parse<ArtistSongsReply>(
            co_await client.call("/api/v1/artist/songs",
                                 std::format(R"("id":{},"private_cloud":"true","work_type":1,"order":"{}","offset":{},"limit":100)", id, newest ? "time" : "hot", offset)))
            .transform([&](auto r) -> Batch {
                return Batch{.tracks = tracks_of(r.songs), .total = static_cast<int>(r.total), .next_offset = offset + 100 < r.total ? offset + 100 : -1};
            });
    }

    Task<Result<Batch>> Netease::artist_albums(std::string id, int offset) {
        co_return parse<ArtistAlbumsReply>(co_await client.call("/api/artist/albums/" + id, std::format(R"("limit":30,"offset":{},"total":true)", offset), Api::weapi))
            .transform([&](auto r) -> Batch {
                Batch out{.total = r.artist ? static_cast<int>(r.artist->albumSize) : 0};
                out.next_offset = offset + 30 < out.total ? offset + 30 : -1;
                if (r.hotAlbums) {
                    for (const auto &a : *r.hotAlbums) {
                        out.cards.push_back(album_card(a));
                    }
                }
                return out;
            });
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Netease::artist_intro(std::string id) {
        co_return parse<IntroReply>(co_await client.call("/api/artist/introduction", std::format(R"("id":{})", id), Api::weapi))
            .transform([&](auto r) -> std::vector<std::pair<std::string, std::string>> {
                std::vector<std::pair<std::string, std::string>> out;
                if (std::string brief = trimmed(r.briefDesc); !brief.empty()) {
                    out.emplace_back("", std::move(brief));
                }
                if (r.introduction) {
                    for (const auto &s : *r.introduction) {
                        out.emplace_back(trimmed(s.ti), trimmed(s.txt));
                    }
                }
                return out;
            });
    }

    Task<Result<AlbumInfo>> Netease::album(std::string id) {
        auto r = co_await ok(parse<AlbumReply>(co_await client.call("/api/v1/album/" + id, "", Api::weapi)));
        if (r.songs && r.privileges) {
            attach_privileges(*r.songs, *r.privileges);
        }
        AlbumInfo out{.id = id, .thread = id, .tracks = tracks_of(r.songs)};
        if (const auto &a = r.album) {
            out.title = a->name.value_or("");
            out.artist = names(a->artists);
            if (a->artists && !a->artists->empty()) {
                out.artist_id = std::to_string(a->artists->front().id);
            }
            if (a->publishTime > 0) {
                out.date = std::format("{:%F}", local_calendar(std::chrono::milliseconds(a->publishTime)).date);
            }
            out.company = a->company.value_or("");
            out.about = trimmed(a->description);
            // Album tracks often come without a cover of their own.
            std::string cover = https(a->picUrl.value_or(""));
            out.cover = cover;
            for (auto &t : out.tracks) {
                if (t.cover.empty()) {
                    t.cover = cover;
                }
            }
        }
        if (logged_in()) {
            if (auto c = parse<CollectedReply>(co_await client.call("/api/album/detail/dynamic", std::format(R"("id":{})", id), Api::weapi)); c && c->isSub) {
                out.collected = *c->isSub;
            }
        }
        co_return out;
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

    Task<Result<SongCredits>> Netease::song_credits(Track t) {
        SongCredits out;
        auto lrc_res = parse<LyricReply>(co_await client.call("/api/song/lyric/v1", std::format(R"("id":{},"cp":false,"tv":0,"lv":0,"rv":0,"kv":0,"yv":0,"ytv":0,"yrv":0)", t.id)));
        if (lrc_res) {
            const std::string_view raw = lrc_res->lrc && lrc_res->lrc->lyric ? std::string_view(*lrc_res->lrc->lyric) : std::string_view{};
            for (size_t pos = 0; pos < raw.size();) {
                const size_t nl = raw.find('\n', pos);
                std::string_view line = trim(raw.substr(pos, nl == raw.npos ? raw.npos : nl - pos));
                pos = nl == raw.npos ? raw.size() : nl + 1;
                if (line.empty()) {
                    continue;
                }
                if (line.starts_with('{')) {
                    json::Value obj;
                    if (!json::read_lax(obj, line)) {
                        continue;
                    }
                    std::string joined;
                    for (const auto &seg : json::array(json::field(obj, "c"))) {
                        joined += json::text_view(json::field(seg, "tx"));
                    }
                    if (const auto colon = joined.find(':'); colon != joined.npos) {
                        const auto role = normalize_credit_role(trim(std::string_view(joined).substr(0, colon)));
                        const auto val = trim(std::string_view(joined).substr(colon + 1));
                        if (!role.empty() && !val.empty()) {
                            out.entries.emplace_back(std::string(role), std::string(val));
                        }
                    } else if (const auto fcolon = joined.find("："); fcolon != joined.npos) {
                        const auto role = normalize_credit_role(trim(std::string_view(joined).substr(0, fcolon)));
                        const auto val = trim(std::string_view(joined).substr(fcolon + 3));
                        if (!role.empty() && !val.empty()) {
                            out.entries.emplace_back(std::string(role), std::string(val));
                        }
                    }
                    continue;
                }
                if (line.starts_with('[')) {
                    const size_t rb = line.find(']');
                    if (rb == line.npos) {
                        continue;
                    }
                    line = trim(line.substr(rb + 1));
                }
                // Stop scanning plain LRC once past early credit lines.
                if (out.entries.size() >= 12) {
                    break;
                }
                size_t sep = line.find(" : ");
                size_t sep_len = 3;
                if (sep == line.npos) {
                    sep = line.find("：");
                    sep_len = 3;
                }
                if (sep != line.npos && sep <= 24) {
                    const auto role = normalize_credit_role(trim(line.substr(0, sep)));
                    const auto val = trim(line.substr(sep + sep_len));
                    if (!role.empty() && !val.empty()) {
                        out.entries.emplace_back(std::string(role), std::string(val));
                    }
                } else if (!out.entries.empty()) {
                    break;
                }
            }
            if (lrc_res->lyricUser && lrc_res->lyricUser->nickname && !lrc_res->lyricUser->nickname->empty()) {
                out.entries.emplace_back("Lyrics contributor", *lrc_res->lyricUser->nickname);
            }
            if (lrc_res->transUser && lrc_res->transUser->nickname && !lrc_res->transUser->nickname->empty()) {
                out.entries.emplace_back("Translation contributor", *lrc_res->transUser->nickname);
            }
        }
        co_return out;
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
