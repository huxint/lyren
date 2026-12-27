#include "qq/qq_internal.hpp"

#include <array>
#include <charconv>
#include <format>
#include <iterator>
#include <ranges>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/time.hpp"
#include "net/fetch.hpp"
#include "qq/auth.hpp"
#include "qq/crypto.hpp"

namespace lyren::qq {

    namespace detail {
        // Covers by mid: T001 is an artist's picture, T002 an album's.
        std::string photo(int kind, std::string_view mid) {
            return mid.empty() ? "" : std::format("https://y.gtimg.cn/music/photo_new/T00{}R300x300M000{}.jpg", kind, mid);
        }

        std::string_view nonempty(const Str &s) {
            return s && !s->empty() ? std::string_view(*s) : std::string_view{};
        }

        std::string first_nonempty(std::initializer_list<std::string_view> values) {
            for (std::string_view value : values) {
                if (!value.empty()) {
                    return std::string(value);
                }
            }
            return {};
        }

        Track track(const QSong &s) {
            Track t{.id = std::to_string(s.id), .mid = s.mid.value_or(""), .source = Source::qq};
            t.title = first_nonempty({nonempty(s.title), nonempty(s.name)});
            t.alias = s.subtitle.value_or("");
            if (s.file) {
                t.media = s.file->media_mid.value_or("");
            }
            if (s.singer) {
                set_track_artists(
                    t, *s.singer,
                    [](const QSinger &a) -> std::string_view {
                        return a.mid ? std::string_view(*a.mid) : std::string_view{};
                    },
                    [](const QSinger &a) -> std::string_view {
                        return a.name ? std::string_view(*a.name) : std::string_view{};
                    });
            }
            std::string_view cover_album;
            if (s.album) {
                t.album = first_nonempty({nonempty(s.album->title), nonempty(s.album->name)});
                t.album_id = s.album->mid.value_or("");
                cover_album = !nonempty(s.album->pmid).empty() ? nonempty(s.album->pmid) : std::string_view(t.album_id);
            }
            t.cover = cover_album.empty() ? photo(1, t.artist_id) : photo(2, cover_album);
            t.duration = s.interval;
            t.type = s.type;
            if (s.action && s.action->bits != 0 && (s.action->bits & 0xEu) == 0) {
                t.entitlement = Entitlement::unplayable;
            } else if (s.pay && s.pay->pay_play != 0 && s.pay->time_free == 0) {
                t.entitlement = s.pay->pay_album != 0 ? Entitlement::paid_album : Entitlement::vip;
            }
            return t;
        }

        std::vector<Track> tracks_of(const Vec<QSong> &songs) {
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

        std::vector<Track> tracks_of(const Vec<QSongInfo> &songs) {
            std::vector<Track> out;
            if (!songs) {
                return out;
            }
            out.reserve(songs->size());
            for (const auto &s : *songs) {
                if (s.songInfo) {
                    out.push_back(track(*s.songInfo));
                }
            }
            return out;
        }

        Result<QWrite> written(const Reply &reply) {
            return parse_data<QWrite>(reply).and_then([&](auto d) -> Result<QWrite> {
                int code = d.retCode != 0 ? d.retCode : d.result ? d.result->retCode : 0;
                if (code != 0) {
                    return std::unexpected(lyren::trf("QQ Music did not complete the operation ({})", code));
                }
                return d;
            });
        }

        Card album_card(std::string mid, std::string title, std::string_view date, int count) {
            std::string year(date.substr(0, 4));
            std::string cover = photo(2, mid);
            return {.kind = CardKind::album,
                    .source = Source::qq,
                    .id = std::move(mid),
                    .title = std::move(title),
                    .subtitle = std::move(year),
                    .cover = std::move(cover),
                    .count = count,
                    .count_kind = count > 0 ? Card::Count::songs : Card::Count::none};
        }

        Result<uint64_t> directory_id(std::string_view id) {
            if (id.starts_with("dir:")) {
                id.remove_prefix(4);
                uint64_t number = 0;
                const auto [end, ec] = std::from_chars(id.data(), id.data() + id.size(), number);
                if (ec == std::errc{} && end == id.data() + id.size()) {
                    return number;
                }
            }
            return std::unexpected("Invalid QQ Music playlist directory");
        }
    } // namespace detail

    using namespace detail;

    namespace {
        struct QSearchSinger {
            Str singerMID, singerName, singerPic;
            int songNum = 0;
        };
        struct QSearchAlbum {
            Str albummid, name, publish_date, singer;
            Vec<QSinger> singer_list;
            int song_num = 0;
        };
        struct QSearchList {
            Str dissid, dissname, logo, nickname;
            int songnum = 0;
        };
        struct QSearchUser {
            Str encrypt_uin, title, subtitle, pic;
        };
        struct QSearchBody {
            Vec<QSong> item_song;
            Vec<QSearchAlbum> item_album;
            Vec<QSearchSinger> singer;
            Vec<QSearchList> item_songlist;
            Vec<QSearchUser> item_user;
        };
        struct QSearchMeta {
            int sum = 0, nextpage = -1;
        };
        struct QSearch {
            std::optional<QSearchBody> body;
            std::optional<QSearchMeta> meta;
        };

        struct QUrl {
            Str filename, purl;
            int result = 0;
        };
        struct QVkey {
            Vec<std::string> sip;
            Vec<QUrl> midurlinfo;
        };
        struct QDetailValue {
            Str value;
        };
        struct QDetailBlock {
            Str title, type;
            Vec<QDetailValue> content;
        };
        struct QDetail {
            std::optional<QSong> track_info;
            Vec<QDetailBlock> info;
        };

        struct QLyric {
            Str lyric, trans, roma;
        };
        struct QSmartBox {
            struct Item {
                Str name;
            };
            struct Group {
                Vec<Item> itemlist;
            };
            struct Data {
                std::optional<Group> singer, song, album;
            };
            int code = 0;
            std::optional<Data> data;
        };

        struct QGridCreator {
            Str nick;
        };
        struct QCategory {
            uint32_t id = 0;
            Str name;
            uint8_t status = 0, source = 0;
        };
        struct QCategoryGroup {
            uint32_t group_id = 0;
            Str group_name;
            Vec<QCategory> v_item;
        };
        struct QCategories {
            Vec<QCategoryGroup> v_group;
        };
        struct QPlaylistCover {
            Str medium_url, default_url;
        };
        struct QPlaylistBasic {
            uint64_t tid = 0;
            Str title;
            std::optional<QGridCreator> creator;
            std::optional<QPlaylistCover> cover;
            int song_cnt = 0;
        };
        struct QCategoryItem {
            std::optional<QPlaylistBasic> basic;
        };
        struct QCategoryContent {
            int total_cnt = 0;
            Vec<QCategoryItem> v_item;
        };
        struct QCategoryPlaylists {
            std::optional<QCategoryContent> content;
        };
        struct QFeedItem {
            std::optional<QCategoryItem> Playlist;
        };
        struct QSquare {
            Vec<QFeedItem> List;
            int FromLimit = 0;
            bool HasMore = false;
        };
        struct QTrackEntry {
            std::optional<QSong> track;
        };
        struct QSimilar {
            Vec<QTrackEntry> vecSong;
        };
        struct QRadio {
            Vec<QSong> tracks;
        };
        struct QRadarSong {
            std::optional<QSong> Track;
        };
        struct QRadar {
            Vec<QRadarSong> VecSongs;
        };
        struct QRecentInner {
            Vec<QTrackEntry> songList;
        };
        struct QRecent {
            std::optional<int> code;
            std::optional<QRecentInner> data;
        };
        struct QNewSongs {
            Vec<QSong> songlist;
        };
        struct QNewAlbum {
            Str mid, name, release_time;
            Vec<QSinger> singers;
        };
        struct QNewAlbums {
            Vec<QNewAlbum> albums;
            int total = 0;
        };
        struct QDislikeItem {
            Str ID, Name, Img;
            std::optional<int> IdType;
        };
        struct QFeedback {
            std::optional<int> Retcode;
            Vec<QDislikeItem> Songs, Singers, Styles;
        };

        constexpr std::array dislike_fields = {"Songs", "Singers", "Styles"};
        constexpr std::array dislike_commands = {3, 2, 4};
        constexpr std::array dislike_cursors = {"SongLastid", "SingersLastid", "StyleLastid"};

        std::string strip_em(std::string_view s) {
            if (!s.contains("<em>") && !s.contains("</em>")) {
                return std::string(s);
            }
            std::string out;
            out.reserve(s.size());
            for (size_t i = 0; i < s.size();) {
                if (s.substr(i).starts_with("<em>")) {
                    i += 4;
                } else if (s.substr(i).starts_with("</em>")) {
                    i += 5;
                } else {
                    out += s[i++];
                }
            }
            return out;
        }

        void strip_em_in_place(std::string &s) {
            if (s.contains("<em>") || s.contains("</em>")) {
                s = strip_em(s);
            }
        }

        Card playlist_card(const QPlaylistBasic &p) {
            return {.source = Source::qq,
                    .id = std::to_string(p.tid),
                    .title = p.title.value_or(""),
                    .subtitle = p.creator ? p.creator->nick.value_or("") : "",
                    .cover = p.cover ? first_nonempty({nonempty(p.cover->medium_url), nonempty(p.cover->default_url)}) : "",
                    .count = p.song_cnt,
                    .count_kind = Card::Count::songs,
                    .collectable = true};
        }

        Result<std::vector<Track>> discovery_tracks(const Vec<QSong> &songs) {
            if (!songs) {
                return std::unexpected("QQ Music returned no song list");
            }
            for (const auto &song : *songs) {
                if (!song.id) {
                    return std::unexpected("QQ Music returned incomplete song details");
                }
            }
            return tracks_of(songs);
        }

        Result<QFeedback> feedback(const Reply &reply) {
            return parse_data<QFeedback>(reply).and_then([&](auto d) -> Result<QFeedback> {
                if (!d.Retcode) {
                    return std::unexpected("QQ Music returned no recommendation feedback result");
                }
                if (*d.Retcode != 0) {
                    return std::unexpected(lyren::trf("QQ Music recommendation feedback failed ({})", *d.Retcode));
                }
                return d;
            });
        }

        Task<Result<Track>> fetch_song_detail(Client &client, std::string param) {
            co_return parse_data<QDetail>(co_await client.call({{"music.pf_song_detail_svr", "get_song_detail", std::move(param)}})).and_then([](auto d) -> Result<Track> {
                if (!d.track_info) {
                    return std::unexpected("QQ Music returned no details for this song");
                }
                return track(*d.track_info);
            });
        }
    } // namespace

    Result<Categories> parse_categories(const Reply &reply) {
        return parse_data<QCategories>(reply).transform([&](auto d) -> Categories {
            Categories out;
            if (d.v_group) {
                for (const auto &group : *d.v_group) {
                    if (!group.v_item) {
                        continue;
                    }
                    std::vector<Category> entries;
                    for (const auto &item : *group.v_item) {
                        // AI categories have a separate content contract; only expose the installed reader.
                        if (item.status != 0 || item.source != 0 || !item.id || !item.name) {
                            continue;
                        }
                        entries.push_back({std::to_string(item.id), *item.name});
                        if (group.group_id == 1) {
                            out.hot.push_back(entries.back());
                        }
                    }
                    if (!entries.empty()) {
                        out.groups.emplace_back(group.group_name.value_or(""), std::move(entries));
                    }
                }
            }
            return out;
        });
    }

    Result<Batch> parse_square(const Reply &reply, int offset) {
        return parse_data<QSquare>(reply).and_then([&](auto d) -> Result<Batch> {
            Batch out;
            if (d.List) {
                out.cards.reserve(d.List->size());
                for (const auto &item : *d.List) {
                    if (!item.Playlist || !item.Playlist->basic || !item.Playlist->basic->tid) {
                        return std::unexpected("QQ Music returned an invalid recommended playlist");
                    }
                    out.cards.push_back(playlist_card(*item.Playlist->basic));
                }
            }
            const int end = offset + static_cast<int>(out.cards.size());
            out.total = d.HasMore && !out.cards.empty() ? std::max(d.FromLimit, end + 1) : end;
            out.next_offset = d.HasMore && !out.cards.empty() ? offset + 50 : -1;
            return out;
        });
    }

    Result<Batch> parse_category_playlists(const Reply &reply, int offset) {
        return parse_data<QCategoryPlaylists>(reply).and_then([&](auto d) -> Result<Batch> {
            Batch out;
            if (d.content) {
                out.total = d.content->total_cnt;
                out.next_offset = offset + 50 < out.total ? offset + 50 : -1;
                if (d.content->v_item) {
                    out.cards.reserve(d.content->v_item->size());
                    for (const auto &item : *d.content->v_item) {
                        if (!item.basic || !item.basic->tid) {
                            return std::unexpected("QQ Music returned an invalid category playlist");
                        }
                        out.cards.push_back(playlist_card(*item.basic));
                    }
                }
            }
            return out;
        });
    }

    Result<std::vector<Track>> parse_similar(const Reply &reply) {
        return parse_data<QSimilar>(reply).and_then([&](auto d) -> Result<std::vector<Track>> {
            std::vector<Track> out;
            if (d.vecSong) {
                out.reserve(d.vecSong->size());
                for (const auto &item : *d.vecSong) {
                    if (!item.track || !item.track->id || !item.track->mid) {
                        return std::unexpected("QQ Music returned incomplete related song details");
                    }
                    out.push_back(track(*item.track));
                }
            }
            return out;
        });
    }

    Result<std::vector<Track>> parse_radio(const Reply &reply) {
        return parse_data<QRadio>(reply).and_then([&](auto d) -> Result<std::vector<Track>> {
            return discovery_tracks(d.tracks);
        });
    }

    Result<std::vector<Track>> parse_radar(const Reply &reply) {
        return parse_data<QRadar>(reply).and_then([&](auto d) -> Result<std::vector<Track>> {
            if (!d.VecSongs) {
                return std::unexpected("QQ Music returned no radar songs");
            }
            std::vector<Track> out;
            out.reserve(d.VecSongs->size());
            for (const auto &song : *d.VecSongs) {
                if (!song.Track || !song.Track->id) {
                    return std::unexpected("QQ Music returned incomplete radar song details");
                }
                out.push_back(track(*song.Track));
            }
            return out;
        });
    }

    Result<std::vector<Track>> parse_recent_plays(const Reply &reply) {
        return parse_data<QRecent>(reply).and_then([](const QRecent &d) -> Result<std::vector<Track>> {
            if (d.code && *d.code != 0) {
                return std::unexpected(lyren::trf("QQ Music request failed ({})", *d.code));
            }
            if (!d.data || !d.data->songList) {
                return std::unexpected("QQ Music returned no recent plays");
            }
            std::vector<Track> out;
            out.reserve(d.data->songList->size());
            for (const auto &item : *d.data->songList) {
                if (!item.track || !item.track->id) {
                    return std::unexpected("QQ Music returned incomplete song details");
                }
                out.push_back(track(*item.track));
            }
            return out;
        });
    }

    Result<std::vector<Track>> parse_new_songs(const Reply &reply) {
        return parse_data<QNewSongs>(reply).and_then([&](auto d) -> Result<std::vector<Track>> {
            return discovery_tracks(d.songlist);
        });
    }

    Result<Batch> parse_new_albums(const Reply &reply, int offset) {
        return parse_data<QNewAlbums>(reply).and_then([&](auto d) -> Result<Batch> {
            if (!d.albums) {
                return std::unexpected("QQ Music returned no album list");
            }
            Batch out{.total = d.total, .next_offset = !d.albums->empty() && offset + 20 < d.total ? offset + 20 : -1};
            for (const auto &album : *d.albums) {
                if (!album.mid || album.mid->empty()) {
                    return std::unexpected("QQ Music returned incomplete album details");
                }
                std::string artists;
                if (album.singers) {
                    for (const auto &singer : *album.singers) {
                        artists += (artists.empty() ? "" : " / ") + singer.name.value_or("");
                    }
                }
                std::string year = album.release_time.value_or("").substr(0, 4);
                if (!year.empty()) {
                    artists += (artists.empty() ? "" : " · ") + year;
                }
                out.cards.push_back({.kind = CardKind::album,
                                     .source = Source::qq,
                                     .id = *album.mid,
                                     .title = album.name.value_or(""),
                                     .subtitle = std::move(artists),
                                     .cover = photo(2, *album.mid)});
            }
            return out;
        });
    }

    Result<DislikesPage> parse_dislikes(const Reply &reply, DislikeKind kind) {
        return feedback(reply).and_then([&](auto d) -> Result<DislikesPage> {
            const auto &items = kind == DislikeKind::song ? d.Songs : kind == DislikeKind::artist ? d.Singers : d.Styles;
            if (!items) {
                return std::unexpected("QQ Music returned no dislike list");
            }
            DislikesPage out;
            for (const auto &item : *items) {
                if (!item.ID || item.ID->empty() || !item.IdType) {
                    return std::unexpected("QQ Music returned incomplete dislike details");
                }
                out.items.push_back({.id = *item.ID, .name = item.Name.value_or(""), .cover = item.Img.value_or(""), .id_type = *item.IdType, .source = Source::qq, .kind = kind});
            }
            if (!out.items.empty()) {
                out.cursor = out.items.back().id;
            }
            return out;
        });
    }

    Result<void> parse_dislike_write(const Reply &reply) {
        return feedback(reply).transform([](const auto &) {});
    }

    Qq::Qq(Loop &loop, net::Http &http, std::string base_url)
    : client(loop, http, std::move(base_url)),
      loop_(loop),
      http_(http) {
        capabilities = {.toplists = true,
                        .square = true,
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
                        .comments = {true, true, true},
                        .comment_sort = true,
                        .comment_replies = true,
                        .comment_likes = true,
                        .comment_post = true,
                        .comment_delete = true,
                        .qr_login = true,
                        .profiles = true,
                        .people = true,
                        .follow_users = true,
                        .profile_playlists = true};
        capabilities.search[4] = true;
        qr_methods = {{"qq", "QQ", "Scan with QQ, then confirm QQ Music sign-in"}, {"wechat", "WeChat", "Scan with WeChat, then confirm QQ Music sign-in"}};
        radio_modes = {{"99", "For you"}, {"101", "Easy listen"}, {"199", "Popular"}, {"127", "Classics"}, {"415", "Focus"}, {"211", "Quiet"}, {"269", "Workout"}};
        client.refresh_session = [this](bool force) {
            return renew(force);
        };
        reload_after_edit = true;
        radio_title = "Your radio";
        features.daily.songs = [this] {
            return daily_songs();
        };
        features.daily.playlists = [this] {
            return daily_playlists();
        };
        features.daily.dislike = [this](std::string id) -> Task<Result<std::optional<Track>>> {
            co_return (co_await dislike({.id = std::move(id), .source = Source::qq, .kind = DislikeKind::song}, true)).transform([] {
                return std::optional<Track>{};
            });
        };
        features.exclusions.list = [this](DislikeKind kind) {
            return dislikes(kind);
        };
        features.exclusions.set = [this](Dislike item, bool on) {
            return dislike(std::move(item), on);
        };
        release_categories[0] = {{"5", "Latest"}, {"1", "Mainland"}, {"6", "HK/TW"}, {"2", "Western"}, {"4", "Korea"}, {"3", "Japan"}};
        release_categories[1] = {{"1", "Mainland"}, {"2", "HK/TW"}, {"3", "Western"}, {"4", "Korea"}, {"5", "Japan"}};
        features.radar = [this] {
            return radar();
        };
        features.heartbeat = [this](std::string id, std::string pid) {
            return heartbeat(std::move(id), std::move(pid));
        };
        features.recent_plays = [this] {
            return recent_plays();
        };
        guid_ = std::to_string(1000000000 + crypto::random_u64() % 9000000000);
    }

    Task<Result<void>> Qq::fm_trash(Track track) {
        return dislike({.id = std::move(track.id), .name = std::move(track.title), .source = Source::qq}, true);
    }

    Task<Result<void>> Qq::initialize() {
        if (logged_in()) {
            co_return co_await renew();
        }
        co_return Result<void>{};
    }

    Task<Result<std::vector<Track>>> Qq::fm(std::string_view mode) {
        int station = 99;
        if (!mode.empty()) {
            int parsed = 0;
            const auto [end, ec] = std::from_chars(mode.data(), mode.data() + mode.size(), parsed);
            if (ec == std::errc{} && end == mode.data() + mode.size() && parsed > 0) {
                station = parsed;
            }
        }
        auto reply =
            co_await client.call({{"music.radioProxy.MbTrackRadioSvr", "get_radio_track", std::format(R"({{"id":{},"num":5,"from":0,"scene":0,"song_ids":[]}})", station)}});
        if (!client.logged_in() && reply.error.empty()) {
            if (auto r = parse<One<QRadio>>(reply); r && r->req_0 && r->req_0->code == 1000) {
                co_return std::unexpected("Sign in to QQ Music and try again");
            }
        }
        co_return parse_radio(reply);
    }

    Task<Result<std::vector<Track>>> Qq::radar() {
        co_return parse_radar(co_await client.call({{"music.recommend.TrackRelationServer", "GetRadarSong", R"({"Page":1,"ReqType":0,"FavSongs":[],"EntranceSongs":[]})"}}));
    }

    Task<Result<std::vector<Track>>> Qq::heartbeat(std::string id, std::string) {
        uint64_t seed = 0;
        const auto [end, ec] = std::from_chars(id.data(), id.data() + id.size(), seed);
        if (ec != std::errc{} || end != id.data() + id.size() || seed == 0) {
            co_return std::unexpected("Invalid song ID");
        }
        std::string favs;
        if (logged_in()) {
            auto page = parse_playlist(
                co_await client.call({{"music.musicasset.PlaylistDetailRead", "GetUniformSongDetailInfo",
                                       std::format(R"({{"uin":{},"dirid":201,"bPaged":true,"offset":0,"size":20}})", glz::write_json(client.get("musicid")).value())}}));
            if (page) {
                for (const auto &t : page->tracks) {
                    uint64_t fid = 0;
                    if (std::from_chars(t.id.data(), t.id.data() + t.id.size(), fid).ec == std::errc{} && fid != 0 && fid != seed) {
                        if (!favs.empty()) {
                            favs += ',';
                        }
                        favs += std::to_string(fid);
                    }
                }
            }
        }
        co_return parse_radar(co_await client.call(
            {{"music.recommend.TrackRelationServer", "GetRadarSong", std::format(R"({{"Page":1,"ReqType":0,"FavSongs":[{}],"EntranceSongs":[{}]}})", favs, seed)}}));
    }

    Task<Result<std::vector<Track>>> Qq::recent_plays() {
        co_return parse_recent_plays(
            co_await client.call({{"music.musicasset.PlayRecentlyRead", "GetPlayRecentlyInfo", R"({"requestCnt":200,"type":2,"updateTime":0,"lastTime":0})"}}));
    }

    Task<Result<std::vector<Track>>> Qq::new_songs(std::string type) {
        co_return parse_new_songs(co_await client.call({{"newsong.NewSongServer", "get_new_song_info", std::format(R"({{"type":{}}})", type)}}));
    }

    Task<Result<Batch>> Qq::new_albums(std::string area, int offset) {
        co_return parse_new_albums(co_await client.call({{"newalbum.NewAlbumServer", "get_new_album_info", std::format(R"({{"area":{},"start":{},"num":20}})", area, offset)}}),
                                   offset);
    }

    Task<Result<Categories>> Qq::categories() {
        co_return parse_categories(co_await client.call({{"playlist.PlaylistAllCategoriesServer", "get_all_categories", R"({"qq":""})"}}));
    }

    Task<Result<Batch>> Qq::square(std::string category, int offset, bool) {
        constexpr int page_size = 50;
        if (category.empty()) {
            co_return parse_square(co_await client.call({{"music.playlist.PlaylistSquare", "GetRecommendFeed", std::format(R"({{"From":{},"Size":{}}})", offset, page_size)}}),
                                   offset);
        }
        co_return parse_category_playlists(
            co_await client.call({{"playlist.PlayListCategoryServer", "get_category_content",
                                   std::format(R"({{"caller":"0","category_id":{},"page":{},"use_page":1,"size":{}}})", category, offset / page_size, page_size)}}),
            offset);
    }

    Task<Result<std::vector<Track>>> Qq::similar(std::string id) {
        co_return parse_similar(co_await client.call({{"music.recommend.TrackRelationServer", "GetSimilarSongs", std::format(R"({{"songid":{}}})", id)}}));
    }

    Task<Result<std::vector<Dislike>>> Qq::dislikes(DislikeKind kind) {
        const auto index = static_cast<size_t>(kind);
        std::vector<Dislike> out;
        std::string cursor;
        constexpr int max_pages = 100;
        for (int page = 1;; ++page) {
            if (page > max_pages) {
                co_return std::unexpected("QQ Music returned too many dislike pages");
            }
            std::string param = std::format(R"({{"Cmd":{},"Page":{}}})", dislike_commands[index], page);
            if (!cursor.empty()) {
                param.pop_back();
                std::format_to(std::back_inserter(param), R"(,"{}":{}}})", dislike_cursors[index], glz::write_json(glz::escape_bytes_t{cursor}).value());
            }
            auto part = co_await ok(parse_dislikes(co_await client.call({{"music.feedback.FeedbackBlack", "GetDislikeList", std::move(param)}}), kind));
            if (part.items.empty()) {
                break;
            }
            if (part.cursor.empty() || part.cursor == cursor) {
                co_return std::unexpected("QQ Music returned a repeated dislike page");
            }
            cursor = std::move(part.cursor);
            out.append_range(std::views::as_rvalue(part.items));
        }
        co_return out;
    }

    Task<Result<void>> Qq::dislike(Dislike item, bool on) {
        const auto index = static_cast<size_t>(item.kind);
        std::string param = std::format(R"({{"{}":[{{"ID":{},"Name":{},"IdType":{}}}]}})", dislike_fields[index], glz::write_json(glz::escape_bytes_t{item.id}).value(),
                                        glz::write_json(glz::escape_bytes_t{item.name}).value(), on ? static_cast<int>(index) + 1 : item.id_type);
        co_return parse_dislike_write(
            co_await client.call({{"music.feedback.FeedbackBlack", on ? "AddDislike" : "CancelDislike", std::move(param)}}, Comm::app, net::Retry::never));
    }

    Result<std::vector<std::string>> parse_suggest(std::string_view body) {
        QSmartBox box;
        if (glz::read<lax>(box, body) || box.code != 0 || !box.data) {
            return std::vector<std::string>{};
        }
        std::vector<std::string> out;
        StringHashSet seen;
        auto collect = [&](const std::optional<QSmartBox::Group> &group) {
            if (!group || !group->itemlist) {
                return;
            }
            for (const auto &item : *group->itemlist) {
                if (out.size() >= 8) {
                    return;
                }
                if (item.name && !item.name->empty() && seen.insert(*item.name).second) {
                    out.push_back(*item.name);
                }
            }
        };
        collect(box.data->singer);
        collect(box.data->song);
        collect(box.data->album);
        return out;
    }

    Task<Result<std::vector<std::string>>> Qq::search_suggest(std::string query) {
        auto reply = co_await net::fetch_retry(
            loop_, http_,
            {.url = "https://c.y.qq.com/splcloud/fcgi-bin/smartbox_new.fcg?format=json&key=" + encoding::url_encode(query), .headers = {"Referer: https://y.qq.com/"}});
        if (!reply.error.empty() || reply.status < 200 || reply.status >= 300) {
            co_return std::vector<std::string>{};
        }
        co_return parse_suggest(reply.body);
    }

    Task<Result<Batch>> Qq::search(std::string query, SearchKind kind, int offset, int limit) {
        if (!capabilities.supports_search(kind)) {
            co_return std::unexpected("Unsupported search category");
        }
        static constexpr std::array types = {0, 2, 1, 3, 8}; // songs, albums, artists, playlists, users
        std::string param = std::format(R"({{"query":{},"search_type":{},"page_num":{},"num_per_page":{},"searchid":"{}"}})", glz::write_json(glz::escape_bytes_t{query}).value(),
                                        types[static_cast<int>(kind)], offset / limit + 1, limit, crypto::random_u64() % 100000000000000);
        auto reply = co_await client.call({{"music.search.SearchCgiService", "DoSearchForQQMusicMobile", param}});
        if (reply.error.empty() && reply.needs_login && kind != SearchKind::users) {
            // Mobile and Lite enforce separate 2001 gates while sharing the same item_* response shape for non-user kinds.
            reply = co_await client.call({{"music.search.SearchCgiService", "DoSearchForQQMusicLite", param}}, Comm::app, net::Retry::network, false);
        }
        co_return parse_search(reply, kind, limit);
    }

    Result<Batch> parse_search(const Reply &reply, SearchKind kind, int limit) {
        if (std::to_underlying(kind) >= 5) {
            return std::unexpected("Unsupported search category");
        }
        return parse_data<QSearch>(reply).transform([&](auto d) -> Batch {
            Batch out{.total = d.meta ? d.meta->sum : 0, .next_offset = d.meta && d.meta->nextpage > 0 ? (d.meta->nextpage - 1) * limit : -1};
            if (!d.body) {
                return out;
            }
            const QSearchBody &b = *d.body;
            switch (kind) {
                case SearchKind::tracks:
                    out.tracks = tracks_of(b.item_song);
                    for (auto &t : out.tracks) {
                        strip_em_in_place(t.title);
                        strip_em_in_place(t.alias);
                        strip_em_in_place(t.album);
                        strip_em_in_place(t.artist);
                        for (auto &a : t.artists) {
                            strip_em_in_place(a.name);
                        }
                    }
                    break;
                case SearchKind::albums:
                    if (b.item_album) {
                        for (const auto &a : *b.item_album) {
                            Card c = album_card(a.albummid.value_or(""), strip_em(a.name.value_or("")), a.publish_date.value_or(""), a.song_num);
                            std::string artist;
                            if (a.singer_list) {
                                for (const auto &s : *a.singer_list) {
                                    if (s.name && !s.name->empty()) {
                                        if (!artist.empty()) {
                                            artist += " / ";
                                        }
                                        artist += strip_em(*s.name);
                                    }
                                }
                            }
                            if (artist.empty()) {
                                artist = strip_em(a.singer.value_or(""));
                            }
                            const std::string_view year = a.publish_date ? std::string_view(*a.publish_date).substr(0, 4) : std::string_view{};
                            c.subtitle = year.empty() ? std::move(artist) : artist.empty() ? std::string(year) : std::format("{} · {}", artist, year);
                            out.cards.push_back(std::move(c));
                        }
                    }
                    break;
                case SearchKind::artists:
                    if (b.singer) {
                        for (const auto &a : *b.singer) {
                            out.cards.push_back({.kind = CardKind::artist,
                                                 .source = Source::qq,
                                                 .id = a.singerMID.value_or(""),
                                                 .title = strip_em(a.singerName.value_or("")),
                                                 .cover = nonempty_or(a.singerPic,
                                                                      [&] {
                                                                          return photo(1, a.singerMID.value_or(""));
                                                                      }),
                                                 .count = a.songNum,
                                                 .count_kind = Card::Count::songs});
                        }
                    }
                    break;
                case SearchKind::playlists:
                    if (b.item_songlist) {
                        for (const auto &p : *b.item_songlist) {
                            out.cards.push_back({.kind = CardKind::playlist,
                                                 .source = Source::qq,
                                                 .id = p.dissid.value_or(""),
                                                 .title = strip_em(p.dissname.value_or("")),
                                                 .subtitle = strip_em(p.nickname.value_or("")),
                                                 .cover = p.logo.value_or(""),
                                                 .count = p.songnum,
                                                 .count_kind = Card::Count::songs,
                                                 .collectable = true});
                        }
                    }
                    break;
                case SearchKind::users:
                    if (b.item_user) {
                        for (const auto &u : *b.item_user) {
                            if (u.encrypt_uin.value_or("").empty()) {
                                continue;
                            }
                            out.cards.push_back({.kind = CardKind::user,
                                                 .source = Source::qq,
                                                 .id = *u.encrypt_uin,
                                                 .title = strip_em(u.title.value_or("")),
                                                 .subtitle = strip_em(u.subtitle.value_or("")),
                                                 .cover = u.pic.value_or("")});
                        }
                    }
                    break;
            }
            return out;
        });
    }

    Task<Result<Stream>> Qq::stream(Track t, Quality quality) {
        if (t.mid.empty()) {
            co_return std::unexpected("QQ Music returned no playback details for this song");
        }
        // Down from the quality asked for; the preview clip comes last, for songs that need a membership.
        struct File {
            const char *prefix, *ext, *format, *level;
            int nominal_kbps;
        };
        static constexpr auto files = std::to_array<File>({{"AI00", "flac", "flac", "master", 0},
                                                           {"RS01", "flac", "flac", "hires", 0},
                                                           {"F000", "flac", "flac", "lossless", 0},
                                                           {"O800", "ogg", "ogg", "exhigh", 320},
                                                           {"M800", "mp3", "mp3", "exhigh", 320},
                                                           {"O600", "ogg", "ogg", "higher", 192},
                                                           {"M500", "mp3", "mp3", "standard", 128},
                                                           {"C400", "m4a", "aac", "aac96", 96},
                                                           {"RS02", "mp3", "mp3", "standard", 128}});
        size_t first = quality == Quality::master     ? 0
                       : quality == Quality::hires    ? 1
                       : quality == Quality::lossless ? 2
                       : quality == Quality::exhigh   ? 3
                       : quality == Quality::higher   ? 5
                                                      : 6;
        const std::string mid_json = glz::write_json(t.mid).value();
        const std::string detail = std::format(R"({{"song_mid":{}}})", mid_json);
        std::optional<QSong> prefetched;
        if (t.media.empty()) {
            // Song MID and media MID can differ; requesting vkeys with song MID can yield a 404 URL.
            auto resolved = parse_data<QDetail>(co_await client.call({{"music.pf_song_detail_svr", "get_song_detail", detail}}));
            if (!resolved) {
                co_return std::unexpected(resolved.error());
            }
            if (!resolved->track_info || !resolved->track_info->file || resolved->track_info->file->media_mid.value_or("").empty()) {
                co_return std::unexpected("QQ Music returned no playback details for this song");
            }
            t.media = *resolved->track_info->file->media_mid;
            prefetched = std::move(*resolved->track_info);
        }
        std::string mids, types, names;
        for (size_t i = first; i < files.size(); ++i) {
            std::string_view sep = i == first ? "" : ",";
            std::format_to(std::back_inserter(mids), "{}{}", sep, mid_json);
            std::format_to(std::back_inserter(types), "{}{}", sep, t.type);
            std::format_to(std::back_inserter(names), "{}{}", sep, glz::write_json(std::format("{}{}.{}", files[i].prefix, t.media, files[i].ext)).value());
        }
        std::string uin = client.logged_in() ? client.get("musicid") : "0";
        std::string vkey = std::format(R"({{"uin":{},"guid":{},"songmid":[{}],"songtype":[{}],"filename":[{}],"ctx":0}})", glz::write_json(uin).value(),
                                       glz::write_json(guid_).value(), mids, types, names);
        // The details carry the loudness; reuse the prefetched detail when media MID was resolved above.
        std::vector<Rpc> parts{{"music.vkey.GetVkey", "UrlGetVkey", std::move(vkey)}};
        if (!prefetched) {
            parts.push_back({"music.pf_song_detail_svr", "get_song_detail", detail});
        }
        co_return parse<Two<QVkey, QDetail>>(co_await client.call(std::move(parts))).and_then([&](auto r) -> Result<Stream> {
            if (!client.logged_in() && r.req_0 && (r.req_0->code == 104009 || r.req_0->code == 1000)) {
                return std::unexpected("Sign in to QQ Music and try again");
            }
            return take_data(r.req_0).and_then([&](auto v) -> Result<Stream> {
                if (!v.sip || v.sip->empty() || !v.midurlinfo) {
                    return std::unexpected("This song is unavailable (membership or licensing restriction)");
                }
                auto sip = std::ranges::find_if(*v.sip, [](const std::string &h) {
                    return !h.empty();
                });
                if (sip == v.sip->end()) {
                    return std::unexpected("This song is unavailable (membership or licensing restriction)");
                }
                for (size_t i = first; i < files.size(); ++i) {
                    std::string name = std::format("{}{}.{}", files[i].prefix, t.media, files[i].ext);
                    auto u = std::ranges::find_if(*v.midurlinfo, [&](const QUrl &x) {
                        return x.filename == name && x.result == 0 && x.purl && !x.purl->empty();
                    });
                    if (u == v.midurlinfo->end()) {
                        continue;
                    }
                    std::string host = *sip;
                    if (host.starts_with("http://")) {
                        host.insert(4, "s");
                    }
                    // The RS02 preview file always holds the song's first 60 s, whatever the detail's try_begin/b_30s
                    // windows say (they mark the highlight segment QQ's own player offers), so its lyrics need no offset.
                    Stream s{.url = host + *u->purl,
                             .level = files[i].level,
                             .format = files[i].format,
                             .bitrate = files[i].nominal_kbps,
                             .trial = std::string_view(files[i].prefix) == "RS02"};
                    const QSong *song = prefetched ? &*prefetched : nullptr;
                    Result<QDetail> fetched_detail;
                    if (!song) {
                        fetched_detail = take_data(r.req_1);
                        if (fetched_detail && fetched_detail->track_info) {
                            song = &*fetched_detail->track_info;
                        }
                    }
                    if (song) {
                        if (song->file && song->file->try_end > song->file->try_begin) {
                            s.highlight_from = song->file->try_begin / 1000.0, s.highlight_to = song->file->try_end / 1000.0;
                        }
                        if (s.bitrate == 0 && song->file && song->interval > 0) {
                            uint64_t bytes = 0;
                            const std::string_view pfx = files[i].prefix;
                            if (pfx == "AI00" && song->file->size_new && !song->file->size_new->empty()) {
                                bytes = (*song->file->size_new)[0];
                            } else if (pfx == "RS01") {
                                bytes = song->file->size_hires;
                            } else if (pfx == "F000") {
                                bytes = song->file->size_flac;
                            }
                            if (bytes > 0) {
                                s.bitrate = static_cast<int>((bytes * 8) / (uint64_t(song->interval) * 1000));
                            }
                        }
                        // A clip's loudness is not the song's.
                        if (song->volume && !s.trial) {
                            s.gain = song->volume->gain, s.peak = song->volume->peak;
                        }
                    }
                    if (s.trial) {
                        s.available_qualities = quality_bit(Quality::standard);
                    } else {
                        uint8_t avail = 0;
                        if (song && song->file) {
                            const auto &f = *song->file;
                            avail = ((f.size_128mp3 || f.size_96aac) ? quality_bit(Quality::standard) : 0) | (f.size_192ogg ? quality_bit(Quality::higher) : 0) |
                                    ((f.size_320mp3 || f.size_320ogg) ? quality_bit(Quality::exhigh) : 0) | (f.size_flac ? quality_bit(Quality::lossless) : 0) |
                                    (f.size_hires ? quality_bit(Quality::hires) : 0) | (f.size_new && !f.size_new->empty() && (*f.size_new)[0] ? quality_bit(Quality::master) : 0);
                        }
                        if (!avail) {
                            avail = platform_qualities(Source::qq);
                        }
                        uint8_t tried = 0, ok_mask = 0;
                        for (size_t k = first; k + 1 < files.size(); ++k) {
                            if (const auto tier_q = parse_quality_level(files[k].level)) {
                                const uint8_t bit = quality_bit(*tier_q);
                                tried |= bit;
                                const std::string fname = std::format("{}{}.{}", files[k].prefix, t.media, files[k].ext);
                                if (std::ranges::any_of(*v.midurlinfo, [&](const QUrl &x) {
                                        return x.filename == fname && x.result == 0 && x.purl && !x.purl->empty();
                                    })) {
                                    ok_mask |= bit;
                                }
                            }
                        }
                        avail = (avail & static_cast<uint8_t>(~(tried & ~ok_mask))) | ok_mask;
                        if (const auto g = parse_quality_level(s.level)) {
                            avail |= quality_bit(*g);
                        }
                        s.available_qualities = avail;
                    }
                    return s;
                }
                return std::unexpected("This song is unavailable (membership or licensing restriction)");
            });
        });
    }

    Result<SongCredits> parse_song_credits(const Reply &reply) {
        return parse_data<QDetail>(reply).transform([](const QDetail &d) -> SongCredits {
            SongCredits out;
            bool has_album = false;
            if (d.info) {
                for (const auto &block : *d.info) {
                    const std::string_view type = nonempty(block.type);
                    const std::string title = trimmed(block.title);
                    if (type == "lyric" || type == "OPERN" || (type == "JUMP_TO_SINGER" && title == "演唱者") || !block.content) {
                        continue;
                    }
                    std::string joined;
                    for (const auto &item : *block.content) {
                        const std::string val = trimmed(item.value);
                        if (!val.empty()) {
                            if (!joined.empty()) {
                                joined += type == "SPECIAL_DISPLAY" || type == "desc" ? "\n" : " / ";
                            }
                            joined += val;
                        }
                    }
                    if (joined.empty()) {
                        continue;
                    }
                    if (type == "SPECIAL_DISPLAY" || type == "desc") {
                        if (!out.about.empty()) {
                            out.about += "\n\n";
                        }
                        if (!title.empty() && title != "简介") {
                            out.about += title + ": ";
                        }
                        out.about += joined;
                    } else if (!title.empty()) {
                        const std::string_view norm = normalize_credit_role(title);
                        if (norm == "Album") {
                            has_album = true;
                        }
                        out.entries.emplace_back(std::string(norm), std::move(joined));
                    }
                }
            }
            if (!has_album && d.track_info && d.track_info->album) {
                const auto album = first_nonempty({nonempty(d.track_info->album->title), nonempty(d.track_info->album->name)});
                if (!album.empty()) {
                    out.entries.insert(out.entries.begin(), std::pair<std::string, std::string>{"Album", std::string(album)});
                }
            }
            return out;
        });
    }

    Task<Result<SongCredits>> Qq::song_credits(Track t) {
        std::string param;
        if (!t.mid.empty()) {
            param = std::format(R"({{"song_mid":{}}})", glz::write_json(t.mid).value());
        } else if (!t.id.empty() && std::ranges::all_of(t.id, [](unsigned char c) {
                       return c >= '0' && c <= '9';
                   })) {
            param = std::format(R"({{"song_id":{}}})", t.id);
        } else if (!t.id.empty()) {
            param = std::format(R"({{"song_mid":{}}})", glz::write_json(t.id).value());
        } else {
            co_return std::unexpected("Invalid song ID");
        }
        co_return parse_song_credits(co_await client.call({{"music.pf_song_detail_svr", "get_song_detail", std::move(param)}}));
    }

    Task<Result<Track>> Qq::track_detail(std::string id) {
        if (id.empty()) {
            co_return std::unexpected("Invalid song ID");
        }
        const bool numeric = std::ranges::all_of(id, [](unsigned char c) {
            return c >= '0' && c <= '9';
        });
        co_return co_await (numeric ? fetch_song_detail(client, std::format(R"({{"song_id":{}}})", id)) : song_detail(std::move(id)));
    }

    Task<Result<Track>> Qq::song_detail(std::string mid) {
        co_return co_await fetch_song_detail(client, std::format(R"({{"song_mid":{}}})", glz::write_json(mid).value()));
    }

    Task<Result<std::vector<LyricLine>>> Qq::lyrics(Track t) {
        std::string param = std::format(R"({{"songId":{},"type":{},"crypt":1,"qrc":1,"trans":1,"roma":1,"lrc_t":0,"qrc_t":0,"trans_t":0,"roma_t":0}})", t.id, t.type);
        co_return parse<One<QLyric>>(co_await client.call({{"music.musichallSong.PlayLyricInfo", "GetPlayLyricInfo", param}}))
            .and_then([&](auto r) -> Result<std::vector<LyricLine>> {
                // The service reports songs without a lyric resource as 24001.
                if (r.req_0 && r.req_0->code == 24001) {
                    return std::vector<LyricLine>{};
                }
                return take_data(r.req_0).and_then([&](auto d) -> Result<std::vector<LyricLine>> {
                    std::string text = qrc_decode(d.lyric.value_or("")), trans = qrc_decode(d.trans.value_or("")), roma = qrc_decode(d.roma.value_or(""));
                    return parse_qrc(text, trans, roma);
                });
            });
    }

} // namespace lyren::qq
