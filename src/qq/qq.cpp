#include "qq/qq.hpp"

#include <glaze/glaze.hpp>

#include <array>
#include <charconv>
#include <format>
#include <iterator>
#include <ranges>
#include <source_location>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/i18n.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "net/fetch.hpp"
#include "qq/crypto.hpp"
#include "qq/auth.hpp"

namespace lyren::qq {

    // Response models: only what is read; unknown keys are skipped.
    namespace {

        using Str = std::optional<std::string>;
        template <class T>
        using Vec = std::optional<std::vector<T>>;

        // Each part of a request answers with its own code.
        template <class T>
        struct Part {
            int code = 0;
            std::optional<T> data;
        };
        template <class A>
        struct One {
            std::optional<Part<A>> req_0;
        };
        template <class A, class B>
        struct Two {
            std::optional<Part<A>> req_0;
            std::optional<Part<B>> req_1;
        };
        template <class A, class B, class C>
        struct Three {
            std::optional<Part<A>> req_0;
            std::optional<Part<B>> req_1;
            std::optional<Part<C>> req_2;
        };

        struct QSinger {
            Str mid, name;
        };
        struct QAlbumRef {
            Str mid, pmid, name, title;
        };
        struct QFile {
            Str media_mid;
            uint32_t try_begin = 0, try_end = 0;
            uint64_t size_128mp3 = 0, size_192ogg = 0, size_320mp3 = 0, size_320ogg = 0, size_96aac = 0, size_flac = 0, size_hires = 0;
            Vec<uint64_t> size_new;
        };
        struct QPay {
            int pay_play = 0, pay_album = 0, time_free = 0;
        };
        struct QAction {
            uint64_t bits = 0;
            struct glaze {
                static constexpr auto value = glz::object("switch", &QAction::bits);
            };
        };
        struct QVolume {
            float gain = 0, peak = 0;
        };
        struct QSong {
            uint64_t id = 0;
            Str mid, name, title, subtitle;
            Vec<QSinger> singer;
            std::optional<QAlbumRef> album;
            uint32_t interval = 0;
            int type = 0;
            std::optional<QFile> file;
            std::optional<QPay> pay;
            std::optional<QAction> action;
            std::optional<QVolume> volume;
        };
        // Song lists wrap each song.
        struct QSongInfo {
            std::optional<QSong> songInfo;
        };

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

        struct QDiss {
            Vec<QSong> songlist;
            int total_song_num = 0;
            struct Tag {
                Str name;
            };
            struct Creator {
                Str nick, encrypt_uin;
            };
            struct Info {
                uint64_t id = 0;
                Str title, picurl, picurl2, logo, desc, host_nick, encrypt_uin;
                std::optional<int64_t> listennum, ordernum;
                int songnum = 0;
                Vec<int> vec_tagid;
                Vec<std::string> vec_tagname;
                Vec<Tag> tag;
                std::optional<Creator> creator;
            };
            std::optional<Info> dirinfo;
        };
        struct QSongList {
            Vec<QSongInfo> songList;
            int totalNum = 0;
        };
        struct QTopDetail {
            struct Meta {
                Str title, frontPicUrl, mbFrontLogoUrl, intro;
                std::optional<int64_t> listenNum;
                int totalNum = 0;
            };
            std::optional<Meta> data;
            Vec<QSong> songInfoList;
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
        struct QGrid {
            uint64_t id = 0;
            Str title, picurl;
            std::optional<QGridCreator> creator;
        };
        struct QModule {
            Vec<QGrid> grids;
        };
        struct QRecommend {
            Vec<QModule> modules;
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
        struct QTop {
            int topId = 0;
            Str title, frontPicUrl, updateTips;
        };
        struct QTopGroup {
            Vec<QTop> toplist;
        };
        struct QToplists {
            Vec<QTopGroup> group;
        };

        struct QAlbumBasic {
            Str albumMid, albumName, publishDate, desc;
            uint64_t albumID = 0;
        };
        struct QCompany {
            Str name;
        };
        struct QAlbumSinger {
            Str mid, name;
        };
        struct QAlbumSingers {
            Vec<QAlbumSinger> singerList;
        };
        struct QAlbumDetail {
            std::optional<QAlbumBasic> basicInfo;
            std::optional<QCompany> company;
            std::optional<QAlbumSingers> singer;
        };

        struct QSingerBasic {
            Str name;
        };
        struct QSingerEx {
            Str desc, foreign_name;
        };
        struct QSingerPic {
            Str pic;
        };
        struct QSingerEntry {
            std::optional<QSingerBasic> basic_info;
            std::optional<QSingerEx> ex_info;
            std::optional<QSingerPic> pic;
            Str wiki;
        };
        struct QSingerDetail {
            Vec<QSingerEntry> singer_list;
        };
        struct QAlbumEntry {
            Str albumMid, albumName, publishDate;
            int totalNum = 0;
        };
        struct QAlbumList {
            Vec<QAlbumEntry> albumList;
            int total = 0;
        };

        struct QReplied {
            Str Nick, Content;
        };
        struct QComment {
            Str Nick, Avatar, Content, SeqNo, CmId, RankScore, Pic, PicSize, EmoPic, EncryptUin;
            int64_t PubTime = 0;
            int PraiseNum = 0, ReplyCnt = 0, IsPraised = 0, IsSelf = 0;
            Vec<QReplied> RepliedComments;
        };
        struct QCommentList {
            Vec<QComment> Comments;
            int HasMore = 0, Total = 0;
        };
        struct QComments {
            std::optional<QCommentList> CommentList;
            int SubCode = 0;
        };
        struct QCommentPost {
            int SubCode = 0;
            Str Msg, AddedCmId, VerifyUrl;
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
        struct QFeedMisc {
            Str dirid;
        };
        struct QFeedCard {
            Str id, title, sub_title, cover;
            int type = 0, jumptype = 0;
            std::optional<QFeedMisc> miscellany;
        };
        struct QFeedNiche {
            Vec<QFeedCard> v_card;
        };
        struct QFeedShelf {
            Vec<QFeedNiche> v_niche;
        };
        struct QFeed {
            Vec<QFeedShelf> v_shelf;
        };
        struct QAssetSongs {
            Vec<glz::raw_json_view> list; // only used while parse_playlist's reply is alive
            bool hasmore = false;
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
        struct QWriteResult {
            int dirId = 0, retCode = 0;
        };
        struct QWrite {
            int retCode = 0;
            std::optional<QWriteResult> result;
        };
        struct QPlaylistWrite {
            std::optional<int> result;
            Vec<uint64_t> v_failedPlaylistId;
        };
        struct QPlaylistOrderWrite {
            std::optional<int> retCode;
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

        constexpr glz::opts lax{.error_on_unknown_keys = false};

        template <class T>
        Result<T> parse(const Reply &r, std::source_location origin = std::source_location::current()) {
            if (!r.error.empty()) {
                return std::unexpected(r.error);
            }
            T v{};
            if (auto e = glz::read<lax>(v, r.body)) {
                log::warn("qq {} at line {}: {} at byte {} ({} bytes)", origin.function_name(), origin.line(), glz::format_error(e.ec), e.count, r.body.size());
                return std::unexpected("Could not parse QQ Music response");
            }
            return v;
        }

        // Moves a part's data out of the reply, or returns why it has none.
        template <class T>
        Result<T> take_data(std::optional<Part<T>> &p, std::source_location origin = std::source_location::current()) {
            if (!p) {
                return std::unexpected("QQ Music returned no data");
            }
            if (p->code != 0) {
                log::warn("qq {} at line {}: code {}", origin.function_name(), origin.line(), p->code);
            }
            if (p->code == 2001) {
                return std::unexpected("Sign in to QQ Music and try again");
            }
            if (p->code != 0) {
                return std::unexpected(lyren::trf("QQ Music request failed ({})", p->code));
            }
            if (!p->data) {
                return std::unexpected("QQ Music returned no data");
            }
            return std::move(*p->data);
        }

        template <class T>
        Result<T> parse_data(const Reply &reply, std::source_location origin = std::source_location::current()) {
            return parse<One<T>>(reply, origin).and_then([origin](One<T> r) {
                return take_data(r.req_0, origin);
            });
        }

        // Covers by mid: T001 is an artist's picture, T002 an album's.
        std::string photo(int kind, std::string_view mid) {
            return mid.empty() ? "" : std::format("https://y.gtimg.cn/music/photo_new/T00{}R300x300M000{}.jpg", kind, mid);
        }

        std::string_view nonempty(const Str &s) {
            return s && !s->empty() ? std::string_view(*s) : std::string_view{};
        }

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

        std::string first_nonempty(std::initializer_list<std::string_view> values) {
            for (std::string_view value : values) {
                if (!value.empty()) {
                    return std::string(value);
                }
            }
            return {};
        }

        template <class Fallback>
        std::string nonempty_or(const Str &s, Fallback &&fallback) {
            if (s && !s->empty()) {
                return *s;
            }
            return std::forward<Fallback>(fallback)();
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

        Result<std::vector<Track>> asset_tracks(const Vec<glz::raw_json_view> &songs) {
            std::vector<Track> out;
            if (!songs) {
                return out;
            }
            out.reserve(songs->size());
            for (size_t i = 0; i < songs->size(); ++i) {
                std::string_view json = (*songs)[i].str;
                std::string_view path = "direct";
                if (json.contains("\"songInfo\"")) {
                    if (auto view = glz::get_view_json<"/songInfo">(json)) {
                        json = {view->data(), view->size()};
                        path = "songInfo";
                    }
                }
                if (path == "direct" && json.contains("\"track\"")) {
                    if (auto view = glz::get_view_json<"/track">(json)) {
                        json = {view->data(), view->size()};
                        path = "track";
                    }
                }
                QSong s;
                if (auto e = glz::read<lax>(s, json)) {
                    log::warn("qq playlist item {} ({}): {} at byte {} ({} bytes)", i, path, glz::format_error(e.ec), e.count, json.size());
                    return std::unexpected("Could not parse QQ Music song details");
                }
                if (s.id == 0) {
                    log::warn("qq playlist item {} ({}): missing song id", i, path);
                    return std::unexpected("QQ Music returned incomplete song details");
                }
                out.push_back(track(s));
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

        // Comment times use the day and year relative to today.
        std::string when(int64_t seconds, std::chrono::year_month_day today) {
            const auto a = local_calendar(std::chrono::seconds(seconds));
            if (a.date == today) {
                return std::format("{:%R}", a.time);
            }
            if (a.date.year() == today.year()) {
                return std::format("{}/{}", unsigned(a.date.month()), unsigned(a.date.day()));
            }
            return std::format("{}/{}/{}", int(a.date.year()), unsigned(a.date.month()), unsigned(a.date.day()));
        }

        // The text of the next <tag><![CDATA[…]]></tag> in s after at, moving at past it; at becomes npos when there is none.
        std::string cdata(std::string_view s, std::string_view tag, size_t &at) {
            std::string open = '<' + std::string(tag) + "><![CDATA[";
            size_t b = s.find(open, at), e = b == s.npos ? b : s.find("]]>", b);
            if (e == s.npos) {
                at = s.npos;
                return {};
            }
            b += open.size();
            at = e + 3;
            return std::string(s.substr(b, e - b));
        }

        // Toplists share no ids with playlists; they are told apart by this prefix.
        constexpr std::string_view top_prefix = "top:";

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

        PlaylistInfo playlist_detail(const QDiss::Info &d, bool owned) {
            PlaylistInfo info;
            info.title = d.title.value_or("");
            info.cover = first_nonempty({nonempty(d.picurl), nonempty(d.picurl2), nonempty(d.logo)});
            info.creator = d.creator && !d.creator->nick.value_or("").empty() ? *d.creator->nick : d.host_nick.value_or("");
            info.creator_id = d.creator && !d.creator->encrypt_uin.value_or("").empty() ? *d.creator->encrypt_uin : d.encrypt_uin.value_or("");
            info.about = trimmed(d.desc);
            if (d.tag && !d.tag->empty()) {
                info.tags.reserve(d.tag->size());
                for (const auto &t : *d.tag) {
                    if (auto name = trimmed(t.name); !name.empty()) {
                        info.tags.push_back(std::move(name));
                    }
                }
            } else if (d.vec_tagname) {
                info.tags.reserve(d.vec_tagname->size());
                for (const auto &t : *d.vec_tagname) {
                    if (auto name = trim(t); !name.empty()) {
                        info.tags.emplace_back(name);
                    }
                }
            }
            if (d.listennum) {
                info.play_count = std::max<int64_t>(0, *d.listennum);
            }
            if (d.ordernum) {
                info.subscribed_count = std::max<int64_t>(0, *d.ordernum);
            }
            info.count = d.songnum;
            info.collectable = !owned;
            return info;
        }

        std::string strip_br(std::string s) {
            for (size_t pos = 0; (pos = s.find("<br>", pos)) != s.npos;) {
                s.replace(pos, 4, "\n");
                ++pos;
            }
            return std::string(trim(s));
        }

    } // namespace

    Result<PlaylistPage> parse_playlist(const Reply &reply) {
        return parse_data<QAssetSongs>(reply).and_then([&](auto d) -> Result<PlaylistPage> {
            return asset_tracks(d.list).transform([&](auto tracks) -> PlaylistPage {
                return PlaylistPage{std::move(tracks), d.hasmore};
            });
        });
    }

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

    Result<void> parse_playlist_write(const Reply &reply) {
        return parse_data<QPlaylistWrite>(reply).and_then([&](auto d) -> Result<void> {
            if (!d.result || *d.result != 0 || (d.v_failedPlaylistId && !d.v_failedPlaylistId->empty())) {
                return std::unexpected("QQ Music did not complete the playlist operation");
            }
            return {};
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

    namespace {
        Task<Result<Track>> fetch_song_detail(Client &client, std::string param) {
            co_return parse_data<QDetail>(co_await client.call({{"music.pf_song_detail_svr", "get_song_detail", std::move(param)}})).and_then([](auto d) -> Result<Track> {
                if (!d.track_info) {
                    return std::unexpected("QQ Music returned no details for this song");
                }
                return track(*d.track_info);
            });
        }

        template <class Fn>
        void visit_feed_cards(const QFeed &d, Fn &&fn) {
            if (!d.v_shelf) {
                return;
            }
            for (const auto &shelf : *d.v_shelf) {
                if (!shelf.v_niche) {
                    continue;
                }
                for (const auto &niche : *shelf.v_niche) {
                    if (!niche.v_card) {
                        continue;
                    }
                    for (const auto &c : *niche.v_card) {
                        if (!fn(c)) {
                            return;
                        }
                    }
                }
            }
        }

        std::pair<int, std::string> comment_target(Subject subject, std::string id) {
            if (id.starts_with(top_prefix)) {
                return {4, id.substr(top_prefix.size())};
            }
            return {subject == Subject::song ? 1 : subject == Subject::album ? 2 : 3, std::move(id)};
        }

        std::string song_ref_array(std::span<const Track> tracks) {
            std::string out = "[";
            for (size_t i = 0; i < tracks.size(); ++i) {
                std::format_to(std::back_inserter(out), R"({}{{"songId":{},"songType":{}}})", i ? "," : "", tracks[i].id, tracks[i].type);
            }
            out.push_back(']');
            return out;
        }
    } // namespace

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

    Task<Result<PlaylistInfo>> Qq::playlist(Card card) {
        if (card.id.starts_with("dir:")) {
            const auto directory = co_await ok(directory_id(card.id));
            const std::string uin_json = glz::write_json(client.get("musicid")).value();
            const Reply reply = co_await client.call(
                {{"music.musicasset.PlaylistDetailRead", "GetUniformSongDetailInfo",
                  std::format(R"({{"uin":{},"dirid":{},"bPaged":true,"offset":0,"size":100}})", uin_json, directory)},
                 {"music.srfDissInfo.aiDissInfo", "uniform_get_Dissinfo", std::format(R"({{"dirid":{},"optype":3,"tag":1,"userinfo":1,"pic_dpi":300}})", directory)}});
            auto first = co_await ok(parse<Two<QAssetSongs, QDiss>>(reply));
            auto page0 = co_await ok(take_data(first.req_0).and_then([](auto d) {
                return asset_tracks(d.list).transform([more = d.hasmore](auto songs) {
                    return PlaylistPage{std::move(songs), more};
                });
            }));
            PlaylistInfo info;
            if (auto meta = take_data(first.req_1); meta && meta->dirinfo) {
                info = playlist_detail(*meta->dirinfo, true);
            }
            info.collectable = false;
            info.tracks = std::move(page0.tracks);
            bool more = !info.tracks.empty() && page0.more;
            for (int offset = static_cast<int>(info.tracks.size()), page_n = 0; more && page_n < 100; ++page_n) {
                auto page = co_await ok(
                    parse_playlist(co_await client.call({{"music.musicasset.PlaylistDetailRead", "GetUniformSongDetailInfo",
                                                          std::format(R"({{"uin":{},"dirid":{},"bPaged":true,"offset":{},"size":100}})", uin_json, directory, offset)}})));
                more = !page.tracks.empty() && page.more;
                offset += static_cast<int>(page.tracks.size());
                info.tracks.append_range(std::views::as_rvalue(page.tracks));
            }
            if (info.cover.empty()) {
                info.cover = std::string(first_track_cover(info.tracks));
            }
            info.count = std::max(info.count, static_cast<int>(info.tracks.size()));
            co_return info;
        }
        if (card.id.starts_with(top_prefix)) {
            co_return parse_data<QTopDetail>(
                co_await client.call({{"music.musicToplist.Toplist", "GetDetail", std::format(R"({{"topId":{},"num":300}})", card.id.substr(top_prefix.size()))}}))
                .transform([&](auto d) -> PlaylistInfo {
                    PlaylistInfo info{.collectable = false, .tracks = tracks_of(d.songInfoList)};
                    if (d.data) {
                        info.title = d.data->title.value_or("");
                        info.cover = first_nonempty({nonempty(d.data->frontPicUrl), nonempty(d.data->mbFrontLogoUrl)});
                        if (d.data->intro) {
                            info.about = strip_br(*d.data->intro);
                        }
                        if (d.data->listenNum) {
                            info.play_count = std::max<int64_t>(0, *d.data->listenNum);
                        }
                        info.count = std::max(d.data->totalNum, static_cast<int>(info.tracks.size()));
                    } else {
                        info.count = static_cast<int>(info.tracks.size());
                    }
                    if (info.cover.empty()) {
                        info.cover = std::string(first_track_cover(info.tracks));
                    }
                    return info;
                });
        }
        PlaylistInfo info;
        bool more = true, has_meta = false;
        for (int begin = 0; more;) {
            auto d =
                co_await ok(parse_data<QDiss>(co_await client.call({{"music.srfDissInfo.aiDissInfo", "uniform_get_Dissinfo",
                                                                     std::format(R"({{"disstid":{},"userinfo":1,"tag":1,"song_begin":{},"song_num":1000}})", card.id, begin)}})));
            if (!has_meta && d.dirinfo) {
                info = playlist_detail(*d.dirinfo, card.owned);
                has_meta = true;
            }
            auto part = tracks_of(d.songlist);
            begin += static_cast<int>(part.size());
            more = !part.empty() && begin < d.total_song_num;
            info.tracks.append_range(std::views::as_rvalue(part));
        }
        if (info.cover.empty()) {
            info.cover = std::string(first_track_cover(info.tracks));
        }
        info.count = std::max(info.count, static_cast<int>(info.tracks.size()));
        co_return info;
    }

    Task<Result<std::vector<Track>>> Qq::tracks(Card card) {
        if (card.kind == CardKind::album) {
            co_return (co_await album(card.id)).transform([&](auto a) -> std::vector<Track> {
                return std::move(a.tracks);
            });
        }
        if (card.kind == CardKind::artist) {
            co_return (co_await artist_songs(card.id, 0)).transform([&](auto b) -> std::vector<Track> {
                return std::move(b.tracks);
            });
        }
        co_return (co_await playlist(std::move(card))).transform([](PlaylistInfo r) {
            return std::move(r.tracks);
        });
    }

    Task<Result<std::vector<Card>>> Qq::recommended_playlists() {
        co_return parse_data<QRecommend>(co_await client.call({{"playlist.HotRecommendServer", "get_new_hot_recommend", R"({"cmd":0,"page":0,"daily_page":0,"size":30})"}}))
            .transform([&](auto d) -> std::vector<Card> {
                std::vector<Card> out;
                if (d.modules) {
                    for (const auto &m : *d.modules) {
                        if (m.grids) {
                            for (const auto &g : *m.grids) {
                                out.push_back({.kind = CardKind::playlist,
                                               .source = Source::qq,
                                               .id = std::to_string(g.id),
                                               .title = g.title.value_or(""),
                                               .subtitle = g.creator ? g.creator->nick.value_or("") : "",
                                               .cover = g.picurl.value_or(""),
                                               .collectable = true});
                            }
                        }
                    }
                }
                return out;
            });
    }

    Result<std::string> parse_daily_song_playlist(const Reply &reply) {
        return parse_data<QFeed>(reply).and_then([](const QFeed &d) -> Result<std::string> {
            std::string found;
            visit_feed_cards(d, [&](const QFeedCard &c) {
                if (c.type != 500 || c.jumptype != 10014 || !c.miscellany || nonempty(c.miscellany->dirid) != "202") {
                    return true;
                }
                if (const auto id = nonempty(c.id); !id.empty() && id != "0") {
                    found = std::string(id);
                }
                return false;
            });
            if (found.empty()) {
                return std::unexpected("Sign in to QQ Music and try again");
            }
            return found;
        });
    }

    Result<std::vector<Card>> parse_daily_playlists(const Reply &reply) {
        return parse_data<QFeed>(reply).transform([](auto d) -> std::vector<Card> {
            std::vector<Card> out;
            StringHashSet seen;
            visit_feed_cards(d, [&](const QFeedCard &c) {
                const auto id = nonempty(c.id);
                // type 500 with jumptype 10014 identifies playable public playlists (virtual collections use 3003; dirid 202 is daily songs).
                if (c.type == 500 && c.jumptype == 10014 && !id.empty() && id != "0" && !(c.miscellany && nonempty(c.miscellany->dirid) == "202") &&
                    seen.insert(std::string(id)).second) {
                    out.push_back({.kind = CardKind::playlist,
                                   .source = Source::qq,
                                   .id = std::string(id),
                                   .title = std::string(nonempty(c.title)),
                                   .subtitle = std::string(nonempty(c.sub_title)),
                                   .cover = std::string(nonempty(c.cover)),
                                   .collectable = true});
                }
                return true;
            });
            return out;
        });
    }

    Task<Result<std::vector<Track>>> Qq::daily_songs() {
        auto id = co_await ok(parse_daily_song_playlist(
            co_await client.call({{"music.recommend.RecommendFeed", "get_recommend_feed", R"({"direction":0,"page":1,"v_cache":[],"v_uniq":[],"s_num":0})"}})));
        co_return co_await tracks({.source = Source::qq, .id = std::move(id)});
    }

    Task<Result<std::vector<Card>>> Qq::daily_playlists() {
        co_return parse_daily_playlists(
            co_await client.call({{"music.recommend.RecommendFeed", "get_recommend_feed", R"({"direction":0,"page":1,"v_cache":[],"v_uniq":[],"s_num":0})"}}));
    }

    Task<Result<std::vector<Card>>> Qq::toplists() {
        co_return parse_data<QToplists>(co_await client.call({{"music.musicToplist.Toplist", "GetAll", "{}"}})).transform([&](auto d) -> std::vector<Card> {
            std::vector<Card> out;
            if (d.group) {
                for (const auto &g : *d.group) {
                    if (g.toplist) {
                        for (const auto &t : *g.toplist) {
                            out.push_back({.kind = CardKind::playlist,
                                           .source = Source::qq,
                                           .id = top_prefix + std::to_string(t.topId),
                                           .title = t.title.value_or(""),
                                           .subtitle = t.updateTips.value_or(""),
                                           .cover = t.frontPicUrl.value_or("")});
                        }
                    }
                }
            }
            return out;
        });
    }

    Task<Result<AlbumInfo>> Qq::album(std::string mid) {
        if (mid.empty()) {
            co_return std::unexpected("Invalid album ID");
        }
        const bool numeric = std::ranges::all_of(mid, [](unsigned char c) {
            return c >= '0' && c <= '9';
        });
        const std::string key_field = numeric ? std::format(R"("albumID":{})", mid) : std::format(R"("albumMid":{})", glz::write_json(mid).value());
        int total_songs = 0, fetched = 0;
        auto result = parse<Two<QAlbumDetail, QSongList>>(
                          co_await client.call({{"music.musichallAlbum.AlbumInfoServer", "GetAlbumDetail", std::format("{{{}}}", key_field)},
                                                {"music.musichallAlbum.AlbumSongList", "GetAlbumSongList", std::format(R"({{{},"begin":0,"num":500,"order":2}})", key_field)}}))
                          .and_then([&](Two<QAlbumDetail, QSongList> r) {
                              return take_data(r.req_0).and_then([&](const QAlbumDetail &a) {
                                  return take_data(r.req_1).transform([&](const QSongList &s) {
                                      total_songs = s.totalNum;
                                      fetched = s.songList ? static_cast<int>(s.songList->size()) : 0;
                                      AlbumInfo out{.tracks = tracks_of(s.songList)};
                                      if (a.singer && a.singer->singerList) {
                                          for (const auto &x : *a.singer->singerList) {
                                              out.artist += (out.artist.empty() ? "" : " / ") + x.name.value_or("");
                                          }
                                          if (!a.singer->singerList->empty()) {
                                              out.artist_id = a.singer->singerList->front().mid.value_or("");
                                          }
                                      }
                                      if (a.basicInfo) {
                                          out.id = a.basicInfo->albumMid.value_or("");
                                          out.title = a.basicInfo->albumName.value_or("");
                                          out.date = a.basicInfo->publishDate.value_or("");
                                          out.about = trimmed(a.basicInfo->desc);
                                          out.thread = std::to_string(a.basicInfo->albumID);
                                      }
                                      if (out.id.empty()) {
                                          out.id = !numeric ? mid : (!out.tracks.empty() && !out.tracks.front().album_id.empty() ? out.tracks.front().album_id : mid);
                                      }
                                      if (!out.id.empty() && !std::ranges::all_of(out.id, [](unsigned char c) {
                                              return c >= '0' && c <= '9';
                                          })) {
                                          out.cover = photo(2, out.id);
                                      } else if (!out.tracks.empty()) {
                                          out.cover = out.tracks.front().cover;
                                      }
                                      if (a.company) {
                                          out.company = a.company->name.value_or("");
                                      }
                                      return out;
                                  });
                              });
                          });
        for (int page_n = 0; result && fetched > 0 && fetched < total_songs && page_n < 100; ++page_n) {
            const std::string page_key = !result->id.empty() && !std::ranges::all_of(result->id,
                                                                                     [](unsigned char c) {
                                                                                         return c >= '0' && c <= '9';
                                                                                     })
                                             ? std::format(R"("albumMid":{})", glz::write_json(result->id).value())
                                             : key_field;
            auto page = co_await ok(parse_data<QSongList>(
                co_await client.call({{"music.musichallAlbum.AlbumSongList", "GetAlbumSongList", std::format(R"({{{},"begin":{},"num":500,"order":2}})", page_key, fetched)}})));
            if (!page.songList || page.songList->empty()) {
                break;
            }
            fetched += static_cast<int>(page.songList->size());
            total_songs = std::max(total_songs, page.totalNum);
            auto part = tracks_of(page.songList);
            result->tracks.insert(result->tracks.end(), std::make_move_iterator(part.begin()), std::make_move_iterator(part.end()));
        }
        co_return result;
    }

    Task<Result<ArtistInfo>> Qq::artist(std::string mid) {
        const std::string mid_json = glz::write_json(mid).value();
        // The details have no counts; the first entry of each list brings its total.
        co_return parse<Three<QSingerDetail, QSongList, QAlbumList>>(
            co_await client.call({{"music.musichallSinger.SingerInfoInter", "GetSingerDetail",
                                   std::format(R"({{"singer_mids":[{}],"pic":1,"group_singer":0,"wiki_singer":0,"ex_singer":1}})", mid_json)},
                                  {"music.musichallSong.SongListInter", "GetSingerSongList", std::format(R"({{"singerMid":{},"begin":0,"num":1,"order":1}})", mid_json)},
                                  {"music.musichallAlbum.AlbumListServer", "GetAlbumList", std::format(R"({{"singerMid":{},"order":0,"begin":0,"num":1}})", mid_json)}}))
            .and_then([&](Three<QSingerDetail, QSongList, QAlbumList> r) {
                return take_data(r.req_0).and_then([&](const QSingerDetail &d) -> Result<ArtistInfo> {
                    if (!d.singer_list || d.singer_list->empty()) {
                        return std::unexpected("Artist not found");
                    }
                    const QSingerEntry &e = d.singer_list->front();
                    ArtistInfo out{.name = e.basic_info ? e.basic_info->name.value_or("") : ""};
                    if (e.ex_info) {
                        out.alias = e.ex_info->foreign_name.value_or("");
                    }
                    out.avatar = e.pic ? nonempty_or(e.pic->pic,
                                                     [&] {
                                                         return photo(1, mid);
                                                     })
                                       : photo(1, mid);
                    if (auto s = take_data(r.req_1)) {
                        out.songs = s->totalNum;
                    }
                    if (auto a = take_data(r.req_2)) {
                        out.albums = a->total;
                    }
                    return out;
                });
            });
    }

    Task<Result<Batch>> Qq::artist_songs(std::string mid, int offset, bool newest) {
        co_return parse_data<QSongList>(
            co_await client.call({{"music.musichallSong.SongListInter", "GetSingerSongList",
                                   std::format(R"({{"singerMid":{},"begin":{},"num":100,"order":{}}})", glz::write_json(mid).value(), offset, newest ? 0 : 1)}}))
            .transform([&](auto d) -> Batch {
                return Batch{.tracks = tracks_of(d.songList), .total = d.totalNum, .next_offset = offset + 100 < d.totalNum ? offset + 100 : -1};
            });
    }

    Task<Result<Batch>> Qq::artist_albums(std::string mid, int offset) {
        co_return parse_data<QAlbumList>(co_await client.call({{"music.musichallAlbum.AlbumListServer", "GetAlbumList",
                                                                std::format(R"({{"singerMid":{},"order":0,"begin":{},"num":30}})", glz::write_json(mid).value(), offset)}}))
            .transform([&](auto d) -> Batch {
                Batch out{.total = d.total};
                out.next_offset = offset + 30 < d.total ? offset + 30 : -1;
                if (d.albumList) {
                    for (const auto &a : *d.albumList) {
                        out.cards.push_back(album_card(a.albumMid.value_or(""), a.albumName.value_or(""), a.publishDate.value_or(""), a.totalNum));
                    }
                }
                return out;
            });
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Qq::artist_intro(std::string mid) {
        co_return parse_data<QSingerDetail>(
            co_await client.call({{"music.musichallSinger.SingerInfoInter", "GetSingerDetail",
                                   std::format(R"({{"singer_mids":[{}],"pic":0,"group_singer":0,"wiki_singer":1,"ex_singer":1}})", glz::write_json(mid).value())}}))
            .transform([&](auto d) -> std::vector<std::pair<std::string, std::string>> {
                std::vector<std::pair<std::string, std::string>> out;
                if (!d.singer_list || d.singer_list->empty()) {
                    return out;
                }
                const QSingerEntry &e = d.singer_list->front();
                // The wiki: <desc> is the summary, <basic> short facts, <other> headed sections; all in CDATA.
                std::string wiki = e.wiki.value_or("");
                size_t at = 0;
                std::string summary = cdata(wiki, "desc", at);
                if (summary.empty() && e.ex_info) {
                    summary = e.ex_info->desc.value_or("");
                }
                if (!trimmed(summary).empty()) {
                    out.emplace_back("", trimmed(summary));
                }
                for (std::string_view block : {"basic", "other"}) {
                    size_t b = wiki.find('<' + std::string(block) + '>'), end = wiki.find("</" + std::string(block) + '>');
                    if (b == wiki.npos || end == wiki.npos) {
                        continue;
                    }
                    std::string_view items = std::string_view(wiki).substr(b, end - b);
                    std::string facts;
                    for (size_t i = 0; i != items.npos;) {
                        std::string key = cdata(items, "key", i);
                        if (i == items.npos) {
                            break;
                        }
                        std::string value = trimmed(cdata(items, "value", i));
                        if (block == "basic") {
                            std::format_to(std::back_inserter(facts), "{}{}: {}", facts.empty() ? "" : "\n", key, value);
                        } else if (!value.empty()) {
                            out.emplace_back(std::move(key), std::move(value));
                        }
                    }
                    if (!facts.empty()) {
                        out.emplace_back(lyren::tr("Basic information"), std::move(facts));
                    }
                }
                return out;
            });
    }

    Task<Result<CommentPage>> Qq::comments(Subject subject, std::string id, bool hot, int page, std::string cursor) {
        auto [biz, biz_id] = comment_target(subject, std::move(id));
        std::string common = std::format(R"("BizType":{},"BizId":{},"LastCommentSeqNo":{},"PageSize":20,"PageNum":{})", biz, glz::write_json(biz_id).value(),
                                         glz::write_json(glz::escape_bytes_t{cursor}).value(), page - 1);
        Rpc rpc{"music.globalComment.CommentReadServer", hot ? "GetHotCommentList" : "GetNewCommentList",
                hot ? std::format(R"({{{},"HotType":1,"WithAirborne":0}})", common) : std::format(R"({{{},"FromCommentId":"","WithHot":0}})", common)};
        co_return parse_comments(co_await client.call({rpc}));
    }

    Result<CommentPage> parse_comments(const Reply &reply, bool replies) {
        return parse_data<QComments>(reply).and_then([&](auto d) -> Result<CommentPage> {
            if (d.SubCode != 0) {
                return std::unexpected(lyren::trf("QQ Music comments failed ({})", d.SubCode));
            }
            CommentPage out;
            if (!d.CommentList) {
                return std::unexpected("QQ Music returned no comment list");
            }
            const QCommentList &l = *d.CommentList;
            out.total = l.Total;
            out.more = l.HasMore != 0;
            if (l.Comments) {
                const auto today = local_calendar().date;
                for (const auto &c : *l.Comments) {
                    if (!c.CmId || c.CmId->empty()) {
                        return std::unexpected("QQ Music returned a comment without an ID");
                    }
                    Comment &m = out.comments.emplace_back();
                    m.user = c.Nick.value_or("");
                    m.avatar = c.Avatar.value_or("");
                    m.user_id = c.EncryptUin.value_or("");
                    m.text = trimmed(c.Content);
                    // The text holds a marker where the sticker or picture goes; the picture is drawn instead.
                    for (auto [url, marker] : {std::pair{&c.EmoPic, std::string_view("[表情]")}, std::pair{&c.Pic, std::string_view("[图片]")}}) {
                        if (url->value_or("").empty()) {
                            continue;
                        }
                        m.image = **url;
                        m.sticker = url == &c.EmoPic;
                        if (size_t at = m.text.rfind(marker); at != std::string::npos) {
                            m.text = trimmed(m.text.erase(at, marker.size()));
                        }
                    }
                    if (std::string size = c.PicSize.value_or(""); !m.sticker && size.contains('x')) {
                        std::from_chars(size.data(), size.data() + size.find('x'), m.image_w);
                        std::from_chars(size.data() + size.find('x') + 1, size.data() + size.size(), m.image_h);
                    }
                    m.time = when(c.PubTime, today);
                    m.likes = c.PraiseNum;
                    m.id = *c.CmId;
                    m.replies = c.ReplyCnt;
                    m.liked = c.IsPraised != 0;
                    m.owned = c.IsSelf != 0;
                    if (c.RepliedComments && !c.RepliedComments->empty()) {
                        m.reply_user = c.RepliedComments->front().Nick.value_or("");
                        m.reply = trimmed(c.RepliedComments->front().Content);
                    }
                }
                if (!l.Comments->empty()) {
                    const auto &last = l.Comments->back();
                    if (out.more && (!last.SeqNo || last.SeqNo->empty() || (replies && !last.RankScore))) {
                        return std::unexpected("QQ Music returned no comment pagination cursor");
                    }
                    out.cursor = replies ? glz::write_json(std::array{last.SeqNo.value_or(""), last.RankScore.value_or("")}).value() : last.SeqNo.value_or("");
                }
            }
            return out;
        });
    }

    Task<Result<CommentPage>> Qq::comment_replies(Subject, std::string, std::string root, int page, std::string cursor) {
        std::array<std::string, 2> continuation;
        if (!cursor.empty()) {
            static_cast<void>(glz::read_json(continuation, cursor));
        }
        std::string param =
            std::format(R"({{"RootCmId":{},"LastCommentSeqNo":{},"LastRankScore":{},"PageSize":10,"RankType":0,"PageNum":{}}})", glz::write_json(glz::escape_bytes_t{root}).value(),
                        glz::write_json(glz::escape_bytes_t{continuation[0]}).value(), glz::write_json(glz::escape_bytes_t{continuation[1]}).value(), page - 1);
        co_return parse_comments(co_await client.call({{"music.globalComment.CommentReadServer", "GetReplyCommentList", std::move(param)}}), true);
    }

    Result<void> parse_comment_like(const Reply &reply) {
        return parse<One<glz::raw_json>>(reply).and_then([&](auto r) -> Result<void> {
            if (!r.req_0) {
                return std::unexpected("QQ Music returned no comment operation result");
            }
            if (r.req_0->code == 2001) {
                return std::unexpected("Sign in to QQ Music and try again");
            }
            if (r.req_0->code != 0) {
                return std::unexpected(lyren::trf("QQ Music comment operation failed ({})", r.req_0->code));
            }
            return {};
        });
    }

    Task<Result<void>> Qq::like_comment(Subject, std::string, std::string id, bool on) {
        std::string param =
            std::format(R"({{"comment_id":{},"type":{},"uin":{}}})", glz::write_json(glz::escape_bytes_t{id}).value(), on ? 3 : 4, glz::write_json(client.get("musicid")).value());
        co_return parse_comment_like(co_await client.call({{"GlobalComment.GlobalCommentWriteServer", "UpdateHotComment", std::move(param)}}, Comm::app, net::Retry::never));
    }

    static Result<QCommentPost> comment_written(const Reply &reply) {
        return parse_data<QCommentPost>(reply).and_then([&](auto d) -> Result<QCommentPost> {
            if (d.VerifyUrl && !d.VerifyUrl->empty()) {
                return std::unexpected("Complete verification in QQ Music before commenting");
            }
            if (d.SubCode != 0) {
                return std::unexpected(d.Msg && !d.Msg->empty() ? *d.Msg : lyren::trf("QQ Music comment operation failed ({})", d.SubCode));
            }
            return d;
        });
    }

    Result<std::string> parse_comment_post(const Reply &reply) {
        return comment_written(reply).and_then([&](auto d) -> Result<std::string> {
            if (!d.AddedCmId || d.AddedCmId->empty()) {
                return std::unexpected("QQ Music returned no posted comment ID");
            }
            return *d.AddedCmId;
        });
    }

    Task<Result<std::string>> Qq::post_comment(Subject subject, std::string id, std::string content, std::string reply, std::string) {
        auto [biz, biz_id] = comment_target(subject, std::move(id));
        std::string param = std::format(R"({{"BizType":{},"BizId":{},"Content":{})", biz, glz::write_json(biz_id).value(), glz::write_json(glz::escape_bytes_t{content}).value());
        if (!reply.empty()) {
            param += std::format(R"(,"RepliedCmId":{})", glz::write_json(glz::escape_bytes_t{reply}).value());
        }
        param += '}';
        co_return parse_comment_post(co_await client.call({{"music.globalComment.CommentWriteServer", "AddComment", std::move(param)}}, Comm::app, net::Retry::never));
    }

    Result<void> parse_comment_delete(const Reply &reply) {
        return comment_written(reply).transform([](const auto &) {});
    }

    Task<Result<void>> Qq::delete_comment(Subject, std::string, std::string id) {
        auto param = std::format(R"({{"CommentId":{}}})", glz::write_json(glz::escape_bytes_t{id}).value());
        co_return parse_comment_delete(co_await client.call({{"music.globalComment.CommentWriteServer", "DelComment", std::move(param)}}, Comm::app, net::Retry::never));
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

    namespace {
        bool is_own_uid(const Client &client, std::string_view uid) {
            const auto &own_id = client.get("musicid"), &own_enc = client.get("encrypt_uin");
            return uid.empty() || uid == own_id || (!own_enc.empty() && uid == own_enc);
        }
    } // namespace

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
