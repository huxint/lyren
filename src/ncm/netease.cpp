#include "ncm/netease_internal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <iterator>
#include <map>
#include <ranges>
#include <unordered_map>

#include "core/i18n.hpp"
#include "core/json.hpp"
#include "core/time.hpp"

namespace lyren::ncm {

    namespace detail {
        struct SongsReply {
            std::optional<std::vector<NSong>> songs;
            std::optional<std::vector<NPrivilege>> privileges;
        };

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

        Person person(const NUser &u) {
            return {.id = std::to_string(u.userId),
                    .name = u.nickname.value_or(""),
                    .avatar = https(u.avatarUrl.value_or("")),
                    .signature = trimmed(u.signature),
                    .fans = u.followeds.value_or(-1),
                    .followed = u.followed.value_or(false),
                    .follows_me = u.mutual.value_or(false)};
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
    } // namespace detail

    using namespace detail;

    namespace {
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
        struct NProfile {
            uint64_t userId = 0;
            Str nickname, avatarUrl;
            int32_t vipType = 0;
        };
        struct AccountReply {
            std::optional<NProfile> profile;
        };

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

} // namespace lyren::ncm
