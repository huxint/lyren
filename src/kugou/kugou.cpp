#include "kugou/kugou.hpp"

#include <algorithm>
#include <array>
#include <cctype>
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
#include "kugou/json.hpp"

namespace lyren::kugou {

    namespace {
        using json::array;
        using json::count;
        using json::field;
        using json::first;
        using json::text;
        using json::Value;

        constexpr std::string_view square_url = "http://www2.kugou.kugou.com/yueku/v9/special/getSpecial";
        constexpr std::string_view song_comment_code = "fc4be23b4e972707f36b8a828a93ba8a";
        constexpr std::string_view album_comment_code = "94f1792ced1df89aa68a7939eaf2efca";
        constexpr std::string_view playlist_comment_code = "ca53b96fe5a1d9c22d71c8f522ef7c4f";

        std::string hash_id(std::string value) {
            if (value.size() != 32 || !std::ranges::all_of(value, [](unsigned char c) {
                    return std::isxdigit(c);
                })) {
                return {};
            }
            std::ranges::transform(value, value.begin(), [](unsigned char c) {
                return static_cast<char>(std::toupper(c));
            });
            return value;
        }

        std::string lower_hash(std::string value) {
            std::ranges::transform(value, value.begin(), ascii_fold);
            return value;
        }

        bool numeric_id(std::string_view value) {
            return !value.empty() && std::ranges::all_of(value, [](char c) {
                return c >= '0' && c <= '9';
            });
        }

        uint64_t parse_uint64(std::string_view value) {
            uint64_t out = 0;
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), out);
            return ec == std::errc{} && end == value.data() + value.size() ? out : 0;
        }

        double ms_number(const Value &v) {
            if (auto p = v.get_if<double>()) {
                return *p;
            }
            if (auto p = v.get_if<int64_t>()) {
                return static_cast<double>(*p);
            }
            if (auto s = v.get_if<std::string>()) {
                return static_cast<double>(parse_uint64(*s));
            }
            return 0.0;
        }

        void apply_climax(Stream &stream, std::string_view reply) {
            auto parsed = parse_json(reply);
            if (!parsed) {
                return;
            }
            const auto rows = array(field(*parsed, "data"));
            if (rows.empty()) {
                return;
            }
            const double from = ms_number(field(rows.front(), "start_time")) / 1000.0;
            const double to = ms_number(field(rows.front(), "end_time")) / 1000.0;
            if (from >= 0 && to > from) {
                stream.highlight_from = from;
                stream.highlight_to = to;
            }
        }

        Result<std::string_view> account_list_id(std::string_view id) {
            if (id.starts_with("account:")) {
                id.remove_prefix(8);
                if (parse_uint64(id)) {
                    return id;
                }
            }
            return std::unexpected("Invalid KuGou Music playlist ID");
        }

        void apply_artists(Track &track, const Value &people, std::string_view id_field, std::string_view name_field) {
            const auto items = array(people);
            if (items.empty()) {
                return;
            }
            std::string prev = std::move(track.artist);
            track.artist.clear();
            track.artists.clear();
            set_track_artists(
                track, items,
                [id_field](const Value &person) {
                    auto id = text(person, id_field);
                    return id == "0" ? std::string{} : id;
                },
                [name_field](const Value &person) {
                    return json::text_view(field(person, name_field));
                });
            if (track.artist.empty()) {
                track.artist = std::move(prev);
            }
        }

        Entitlement kugou_entitlement(int pay_type, int privilege) {
            if (privilege == 5) {
                return Entitlement::unplayable;
            }
            if (pay_type == 2) {
                return Entitlement::paid_album;
            }
            return pay_type != 0 ? Entitlement::vip : Entitlement::free;
        }

        Track search_track(const Value &row) {
            Track track;
            track.source = Source::kugou;
            track.id = hash_id(text(row, "FileHash"));
            track.mid = text(row, "Audioid");
            track.media = text(row, "MixSongID");
            track.title = text(row, "SongName");
            track.alias = text(row, "OtherName");
            apply_artists(track, field(row, "Singers"), "id", "name");
            if (track.artist.empty()) {
                track.artist = text(row, "SingerName");
            }
            track.album = text(row, "AlbumName");
            track.album_id = text(row, "AlbumID");
            track.duration = static_cast<uint32_t>(count(field(row, "Duration")));
            track.cover = text(row, "Image");
            track.entitlement = kugou_entitlement(count(field(row, "PayType")), count(field(row, "Privilege")));
            return track;
        }

        Track metadata_track(const Value &row) {
            const auto &audio = field(row, "audio_info");
            const auto &album = field(row, "album_info");
            Track track;
            track.source = Source::kugou;
            track.id = hash_id(text(audio, "hash"));
            track.mid = text(audio, "audio_id");
            track.media = text(field(row, "base"), "album_audio_id");
            track.title = text(row, "songname");
            track.artist = text(row, "author_name");
            track.album_id = text(album, "album_id");
            track.album = text(album, "album_name");
            track.cover = text(album, "sizable_cover");
            track.duration = static_cast<uint32_t>(count(field(audio, "timelength")) / 1000);
            track.entitlement = kugou_entitlement(count(field(audio, "pay_type")), count(field(audio, "privilege")));
            return track;
        }

        // Index JSON rows, not copies of Track and all of its owned strings for every quality hash.
        using MetadataIndex = StringHashMap<const Value *>;

        Result<MetadataIndex> index_metadata(const Value &rows) {
            if (!rows.is_array()) {
                return std::unexpected("KuGou Music returned incomplete song details");
            }
            MetadataIndex index;
            index.reserve(rows.size() * 4);
            for (const auto &group : array(rows)) {
                const Value *row = &group;
                if (group.is_array()) {
                    if (group.empty()) {
                        continue;
                    }
                    row = &array(group).front();
                }
                const auto &audio = field(*row, "audio_info");
                const auto *title = field(*row, "songname").get_if<std::string>();
                if (!title || title->empty() || hash_id(text(audio, "hash")).empty()) {
                    continue;
                }
                for (auto key : {"hash", "hash_128", "hash_320", "hash_flac", "hash_high"}) {
                    auto hash = hash_id(text(audio, key));
                    if (!hash.empty()) {
                        index.emplace(std::move(hash), row);
                    }
                }
            }
            return index;
        }

        const Value *metadata_row(const MetadataIndex &index, const std::string &hash, bool single) {
            if (auto found = index.find(hash_id(hash)); found != index.end()) {
                return found->second;
            }
            // A retired hash can resolve to a new canonical hash. Only a single-song request can
            // establish that mapping; batch response position cannot identify the requested song.
            if (single && !index.empty()) {
                const auto *row = index.begin()->second;
                if (!text(field(*row, "audio_info"), "audio_id").empty() && std::ranges::all_of(index, [row](const auto &entry) {
                        return entry.second == row;
                    })) {
                    return row;
                }
            }
            return nullptr;
        }

        std::string page_key(std::span<const std::string> hashes) {
            std::string joined;
            joined.reserve(hashes.size() * 32);
            for (const auto &hash : hashes) {
                joined += hash;
            }
            return crypto::md5_hex(joined);
        }

        Card album_card(const Value &row) {
            return {.kind = CardKind::album,
                    .source = Source::kugou,
                    .id = text(row, "albumid"),
                    .title = text(row, "albumname"),
                    .subtitle = text(row, "singername"),
                    .cover = text(row, "imgurl"),
                    .count = count(field(row, "songcount")),
                    .count_kind = Card::Count::songs,
                    .commentable = true};
        }

        Card artist_card(const Value &row) {
            const int songs = count(field(row, "AudioCount"));
            return {.kind = CardKind::artist,
                    .source = Source::kugou,
                    .id = text(row, "AuthorId"),
                    .title = text(row, "AuthorName"),
                    .cover = text(first(row, {"Avatar", "FirstFrameImage"})),
                    .count = songs,
                    .count_kind = songs ? Card::Count::songs : Card::Count::none,
                    .commentable = false};
        }

        Card playlist_card(const Value &row) {
            return {.kind = CardKind::playlist,
                    .source = Source::kugou,
                    .id = text(row, "specialid"),
                    .title = text(row, "specialname"),
                    .subtitle = text(row, "nickname"),
                    .cover = text(first(row, {"img", "imgurl"})),
                    .count = count(field(row, "songcount")),
                    .count_kind = field(row, "songcount").is_null() ? Card::Count::none : Card::Count::songs,
                    .commentable = true};
        }

        Result<void> continue_page(Batch &batch, int offset, int limit, size_t raw_rows) {
            if (raw_rows == 0 && offset < batch.total) {
                return std::unexpected("KuGou Music returned an incomplete page");
            }
            // Page indices advance by the requested size, even when copyright filtering shortens a page.
            batch.next_offset = raw_rows && offset + limit < batch.total ? offset + limit : -1;
            return {};
        }

        std::string row_hash(const Value &row) {
            return hash_id(text(first(row, {"hash", "filehash", "file_hash", "hash_128"})));
        }

        Result<std::vector<std::string>> hashes_in(const Value &rows) {
            if (!rows.is_array()) {
                return std::unexpected("KuGou Music returned an incomplete song list");
            }
            std::vector<std::string> hashes;
            hashes.reserve(rows.size());
            for (const auto &row : array(rows)) {
                if (auto hash = row_hash(row); !hash.empty()) {
                    hashes.push_back(std::move(hash));
                }
            }
            return hashes;
        }

        std::string playlist_row_gid(const Value &row) {
            auto gid = text(row, "list_create_gid");
            if (gid.empty()) {
                const auto suid = text(row, "list_create_userid"), slid = text(row, "list_create_listid");
                if (parse_uint64(suid) && parse_uint64(slid)) {
                    gid = std::format("collection_3_{}_{}_0", suid, slid);
                }
            }
            return gid;
        }

        bool playlist_row_owned(const Value &row, std::string_view self_uid) {
            if (count(field(row, "is_def")) > 0) {
                return true;
            }
            const auto owner = text(row, "list_create_userid");
            return count(field(row, "type")) != 1 && count(field(row, "is_collect")) != 1 && (owner.empty() || owner == "0" || owner == self_uid);
        }

        void put_bounded(StringHashMap<std::string> &map, std::string_view key, std::string value, size_t limit = 256) {
            if (map.size() >= limit) {
                map.clear();
            }
            map[std::string(key)] = std::move(value);
        }

        std::optional<int64_t> row_sort(const Value &row) {
            const auto &v = field(row, "sort");
            if (const auto *n = v.get_if<int64_t>()) {
                return *n;
            }
            if (const auto *n = v.get_if<uint64_t>()) {
                return *n <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ? std::optional<int64_t>(static_cast<int64_t>(*n)) : std::nullopt;
            }
            if (const auto *s = v.get_if<std::string>()) {
                int64_t out = 0;
                const auto [end, ec] = std::from_chars(s->data(), s->data() + s->size(), out);
                if (ec == std::errc{} && end == s->data() + s->size()) {
                    return out;
                }
            }
            return std::nullopt;
        }

        template <class Overlay>
        Overlay row_overlay(const Value &row) {
            auto media = text(row, "mixsongid");
            if (media == "0") {
                media.clear();
            }
            Track artists;
            apply_artists(artists, field(row, "singerinfo"), "id", "name");
            return {std::move(media), std::move(artists.artist), std::move(artists.artist_id), std::move(artists.artists)};
        }

        template <class Overlay>
        void apply_overlays(std::vector<Track> &songs, std::vector<Overlay> &overlays) {
            for (size_t i = 0; i < songs.size(); ++i) {
                if (songs[i].id.empty()) {
                    continue;
                }
                if (!overlays[i].media.empty()) {
                    songs[i].media = std::move(overlays[i].media);
                }
                if (!overlays[i].artist.empty()) {
                    songs[i].artist = std::move(overlays[i].artist);
                }
                if (!overlays[i].artist_id.empty()) {
                    songs[i].artist_id = std::move(overlays[i].artist_id);
                }
                if (!overlays[i].artists.empty()) {
                    songs[i].artists = std::move(overlays[i].artists);
                }
            }
            std::erase_if(songs, [](const Track &t) {
                return t.id.empty();
            });
        }

        Result<CommentPage> parse_comments(std::string_view body, int page, int page_size, bool replies, std::string_view self_uid = {}) {
            auto parsed = parse_response(body);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            const auto &rows = field(*parsed, "list");
            const int total_count = count(field(*parsed, "count"), -1);
            if (rows.is_null() && (replies || total_count == 0)) {
                return CommentPage{.total = 0, .more = false};
            }
            if (!rows.is_array()) {
                return std::unexpected("KuGou Music returned an incomplete comment list");
            }
            CommentPage result;
            result.comments.reserve(rows.size());
            for (const auto &row : array(rows)) {
                Comment comment;
                const auto raw_id = text(row, "id");
                const auto tid = text(row, "tid");
                comment.id = replies && !tid.empty() && tid != raw_id ? tid + ':' + raw_id : raw_id;
                comment.user_id = text(row, "user_id");
                if (comment.user_id == "0") {
                    comment.user_id.clear();
                }
                comment.user = text(row, "user_name");
                comment.avatar = text(row, "user_pic");
                comment.text = text(row, "content");
                comment.time = text(row, "addtime");
                comment.reply = text(row, "pcontent");
                comment.reply_user = text(row, "puser");
                const auto &like_obj = field(row, "like");
                comment.likes = count(field(like_obj, "likenum"));
                comment.liked = count(field(like_obj, "islike")) != 0;
                comment.replies = count(field(row, "reply_num"));
                comment.owned = !self_uid.empty() && comment.user_id == self_uid;
                if (auto images = array(field(row, "images")); !images.empty()) {
                    comment.image = text(images.front(), "url");
                }
                for (const auto &mention : array(field(row, "atlist"))) {
                    const auto tag = "[at=" + text(mention, "id") + ']';
                    const auto name = '@' + text(mention, "name");
                    for (size_t at = 0; (at = comment.text.find(tag, at)) != std::string::npos; at += name.size()) {
                        comment.text.replace(at, tag.size(), name);
                    }
                }
                if (raw_id.empty()) {
                    return std::unexpected("KuGou Music returned an incomplete comment");
                }
                result.comments.push_back(std::move(comment));
            }
            result.total = replies ? (page - 1) * page_size + static_cast<int>(result.comments.size()) : count(field(*parsed, "count"));
            result.more = replies ? result.comments.size() == static_cast<size_t>(page_size) : page * page_size < result.total;
            return result;
        }

        std::vector<std::string> lyric_headers() {
            return {"KG-RC: 1", "KG-THash: expand_search_manager.cpp:852736169:451", "User-Agent: KuGou2012-9020-ExpandSearchManager"};
        }
    } // namespace

    Result<Batch> parse_search(std::string_view body, SearchKind kind, int offset, int limit) {
        if (kind == SearchKind::users) {
            return std::unexpected("Unsupported search category");
        }
        auto parsed = parse_response(body);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        const auto &data = response_data(*parsed);
        const auto &rows = field(data, kind == SearchKind::tracks || kind == SearchKind::artists ? "lists" : "info");
        if (!rows.is_array()) {
            return std::unexpected("KuGou Music returned incomplete search results");
        }
        Batch result;
        result.total = count(field(data, "total"));
        if (kind == SearchKind::tracks) {
            result.tracks.reserve(rows.size());
        } else {
            result.cards.reserve(rows.size());
        }
        for (const auto &row : array(rows)) {
            if (kind == SearchKind::tracks) {
                auto track = search_track(row);
                if (track.id.empty() || track.title.empty()) {
                    return std::unexpected("KuGou Music returned incomplete song details");
                }
                result.tracks.push_back(std::move(track));
            } else {
                auto card = kind == SearchKind::albums ? album_card(row) : kind == SearchKind::artists ? artist_card(row) : playlist_card(row);
                if (card.id.empty() || card.title.empty()) {
                    return std::unexpected("KuGou Music returned incomplete search results");
                }
                result.cards.push_back(std::move(card));
            }
        }
        if (auto next = continue_page(result, offset, limit, rows.size()); !next) {
            return std::unexpected(next.error());
        }
        return result;
    }

    Result<std::vector<Track>> parse_metadata(std::string_view body, std::span<const std::string> hashes, bool allow_missing) {
        auto parsed = parse_response(body);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        auto index = index_metadata(response_data(*parsed));
        if (!index) {
            return std::unexpected(index.error());
        }
        std::vector<Track> result;
        result.reserve(hashes.size());
        for (const auto &hash : hashes) {
            const auto *row = metadata_row(*index, hash, hashes.size() == 1);
            if (!row) {
                if (allow_missing) {
                    result.emplace_back();
                    continue;
                }
                return std::unexpected("KuGou Music could not match the requested song details");
            }
            result.push_back(metadata_track(*row));
        }
        return result;
    }

    namespace {
        Result<Stream> parse_stream_value(json::Value parsed, bool preview, std::string_view quality) {
            auto checked = check_response(std::move(parsed), true);
            if (!checked) {
                return std::unexpected(checked.error());
            }
            const auto urls = array(field(*checked, "url"));
            if (urls.empty()) {
                return std::unexpected("This song is unavailable from KuGou Music");
            }
            const auto url = text(urls.front());
            if (!url.starts_with("http://") && !url.starts_with("https://")) {
                return std::unexpected("KuGou Music returned an invalid audio URL");
            }
            const auto extension = text(*checked, "extName");
            if (extension != "mp3" && extension != "flac" && extension != "ogg" && extension != "m4a") {
                return std::unexpected("KuGou Music returned an unsupported audio format");
            }
            Stream result;
            result.url = url;
            result.level = (quality == "viper_clear" || quality == "viper_tape") ? "master"
                           : quality == "high"                                   ? "hires"
                           : quality == "flac"                                   ? "lossless"
                           : quality == "320"                                    ? "exhigh"
                                                                                 : "standard";
            result.format = extension == "m4a" ? "aac" : extension;
            if (const int br = count(first(*checked, {"bitRate", "bitrate"})); br > 0) {
                result.bitrate = br > 10000 ? br / 1000 : br;
            }
            result.trial = preview;
            if (preview) {
                result.trial_start = std::max(0.0, json::number(field(field(*checked, "hash_offset"), "start_ms"))) / 1000.0;
            }
            result.gain = static_cast<float>(json::number(field(*checked, "volume_gain")));
            result.peak = static_cast<float>(std::max(0.0, json::number(field(*checked, "volume_peak"))));
            return result;
        }
    } // namespace

    Result<Stream> parse_stream(std::string_view body, bool preview, std::string_view quality) {
        auto parsed = parse_json(body);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        return parse_stream_value(std::move(*parsed), preview, quality);
    }

    Kugou::Kugou(Loop &loop, net::Http &http, std::string base_url)
    : client(loop, http, std::move(base_url)) {
        capabilities.search = {true, true, true, true};
        capabilities.toplists = true;
        capabilities.square = true;
        capabilities.radio = true;
        capabilities.radio_dislike = true;
        capabilities.similar = true;
        capabilities.artist_intro = true;
        capabilities.artist_song_sort = true;
        capabilities.song_credits = true;
        capabilities.library = true;
        capabilities.likes = true;
        capabilities.playlist_edit = true;
        capabilities.playlist_order = true;
        capabilities.private_playlists = true;
        capabilities.playlist_about = true;
        capabilities.collect_playlists = true;
        capabilities.collect_albums = true;
        capabilities.follow_artists = true;
        capabilities.ranking = true;
        capabilities.comments = {true, true, true};
        capabilities.comment_sort = true;
        capabilities.comment_replies = true;
        capabilities.comment_likes = true;
        capabilities.comment_post = true;
        capabilities.comment_delete = true;
        capabilities.qr_login = true;
        qr_methods = {{"standard", "Standard", "Scan with the Kugou Music app"}, {"lite", "Concept", "Scan with the Kugou Concept app"}};
        reload_after_edit = true;
        release_categories[0] = {{"1", "Chinese"}, {"2", "Western"}, {"4", "Korea"}, {"5", "Japan"}};
        release_categories[1] = {{"1", "Chinese"}, {"2", "Western"}, {"4", "Korea"}, {"5", "Japan"}};
        features.daily.songs = [this] {
            return daily_songs();
        };
        features.daily.dislike = [this](std::string id) -> Task<Result<std::optional<Track>>> {
            co_return (co_await set_dislike({.id = std::move(id), .source = Source::kugou, .kind = DislikeKind::song}, true)).transform([] {
                return std::optional<Track>{};
            });
        };
        features.radar = [this] {
            return radar();
        };
        features.heartbeat = [this](std::string id, std::string pid) {
            return heartbeat(std::move(id), std::move(pid));
        };
        features.recent_plays = [this] {
            return recent_plays();
        };
        features.reporting.play = [this](std::string id, std::string source, int seconds) {
            return report_play(std::move(id), std::move(source), seconds);
        };
        features.cloud.list = [this] {
            return cloud();
        };
        features.cloud.remove = [this](std::span<const Track> tracks) {
            return remove_cloud(tracks);
        };
        features.exclusions.list = [this](DislikeKind kind) {
            return dislikes(kind);
        };
        features.exclusions.set = [this](Dislike item, bool on) {
            return set_dislike(std::move(item), on);
        };
    }

    Task<Result<void>> Kugou::initialize() {
        client.ensure_mid();
        if (auto ready = co_await client.ensure_device(); !ready) {
            log::debug("kugou device registration skipped: {}", ready.error());
        }
        co_return Result<void>{};
    }

    static Task<Result<Value>> playlist_page(Client &client, int page, int page_size) {
        auto query = client.common();
        query.insert({{"plat", "1"}, {"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"userid", client.get("userid")}, {"token", client.get("token")}, {"total_ver", 979}, {"type", 2}, {"page", page}, {"pagesize", page_size}};
        co_return parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v7/get_all_list", query, json::write(body), client.sign_salt(),
                                                                          client.headers(query, "cloudlist.service.kugou.com")))),
                                 true);
    }

    static Task<std::optional<bool>> concept_vip(Client &client) {
        if (client.edition() != Edition::lite || !client.logged_in()) {
            co_return std::nullopt;
        }
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}, {"busi_type", "concept"}});
        auto reply = co_await client.send(request("https://kugouvip.kugou.com/v1/get_union_vip", query, {}, client.sign_salt(), client.headers(query)));
        if (!reply) {
            co_return std::nullopt;
        }
        auto parsed = parse_response(*reply, true);
        if (!parsed) {
            co_return std::nullopt;
        }
        const auto &data = response_data(*parsed);
        if (count(first(data, {"is_vip", "vip_type"})) > 0) {
            co_return true;
        }
        for (const auto &entry : array(field(data, "busi_vip"))) {
            if (count(first(entry, {"is_vip", "is_paid_vip"})) > 0) {
                co_return true;
            }
        }
        co_return false;
    }

    // Returning true from visit stops after the requested row. Both reads use the same pagination checks.
    static Task<Result<bool>> visit_playlists(Client &client, auto visit) {
        co_await ok(co_await client.ensure_account());
        StringHashSet seen;
        size_t received = 0;
        int total = -1, version = 0;
        for (int page = 1; page <= 100; ++page) {
            auto parsed = co_await ok(co_await playlist_page(client, page, 100));
            const auto &data = field(parsed, "data"), &rows = first(data, {"info", "list"});
            const int current_total = count(first(data, {"total", "count"}), -1);
            if (page == 1) {
                total = current_total;
                version = count(field(data, "total_ver"));
            }
            if (total >= 0 && current_total >= 0 && total != current_total) {
                co_return std::unexpected("KuGou Music library changed while loading; refresh it");
            }
            if (rows.is_null() && (total <= 0 || page > 1)) {
                co_return false;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete account library");
            }
            if (rows.empty()) {
                co_return false;
            }
            for (const auto &row : array(rows)) {
                auto id = text(first(row, {"listid", "list_id"}));
                if (id.empty()) {
                    continue;
                }
                if (!seen.insert(std::format("{}:{}:{}", count(field(row, "type")), count(field(row, "source")), id)).second) {
                    co_return std::unexpected("KuGou Music returned an incomplete account library");
                }
                if (visit(row, id, version)) {
                    co_return true;
                }
            }
            received += rows.size();
            if (total >= 0 ? received >= static_cast<size_t>(total) : rows.size() < 100) {
                co_return false;
            }
        }
        co_return false;
    }

    Task<Result<Account>> Kugou::account() {
        co_await ok(co_await client.ensure_account());
        const auto old_name = client.get("nickname"), old_avatar = client.get("avatar"), old_vip = client.get("vip");
        bool vip = old_vip == "1";
        if (auto prof = co_await profile(client.get("userid"))) {
            if (!prof->name.empty()) {
                client.session["nickname"] = prof->name;
            }
            if (!prof->avatar.empty()) {
                client.session["avatar"] = prof->avatar;
            }
            vip = prof->vip;
            client.session["vip"] = vip ? "1" : "0";
        } else {
            (void)co_await ok(co_await playlist_page(client, 1, 1));
            if (auto cvip = co_await concept_vip(client)) {
                vip = *cvip;
                client.session["vip"] = vip ? "1" : "0";
            }
        }
        if (client.on_session && (client.get("nickname") != old_name || client.get("avatar") != old_avatar || client.get("vip") != old_vip)) {
            client.on_session();
        }
        co_return Account{client.get("userid"), client.get("nickname"), client.get("avatar"), vip};
    }

    Task<void> Kugou::logout() {
        cancel_login();
        ++client.session_gen;
        liked_list_id_.clear();
        liked_session_gen_ = 0;
        playlist_gids_.clear();
        collected_gids_.clear();
        mixsong_ids_.clear();
        for (auto name : {"userid", "token", "nickname", "avatar", "vip", "edition", "dfid"}) {
            client.session.erase(name);
        }
        if (client.on_session) {
            client.on_session();
        }
        co_return;
    }

    void Kugou::cancel_login() {
        ++qr_gen_;
        qr_key_.clear();
    }

    Task<Result<QrCode>> Kugou::qr_start() {
        co_return co_await qr_start("standard");
    }

    Task<Result<QrCode>> Kugou::qr_start(std::string_view method) {
        cancel_login();
        const auto generation = qr_gen_;
        qr_edition_ = method == "lite" ? Edition::lite : Edition::standard;
        const auto &prof = edition_profile(qr_edition_);
        client.ensure_mid();
        auto query = client.common(qr_edition_);
        query.insert(
            {{"type", "1"}, {"plat", "4"}, {"srcappid", "2919"}, {"qrcode_txt", std::format("https://h5.kugou.com/apps/loginQRCode/html/index.html?appid={}&", prof.appid)}});
        auto reply = co_await client.send(request("https://login-user.kugou.com/v2/qrcode", query, {}, login_salt, client.headers(query)), net::Retry::never);
        if (generation != qr_gen_) {
            co_return std::unexpected("Sign-in cancelled");
        }
        auto parsed = co_await ok(parse_response(co_await ok(std::move(reply)), true));
        const auto &data = field(parsed, "data");
        qr_key_ = text(data, "qrcode");
        const auto image = text(data, "qrcode_img");
        constexpr std::string_view prefix = "data:image/png;base64,";
        if (qr_key_.empty() || !image.starts_with(prefix)) {
            co_return std::unexpected("KuGou Music returned an invalid sign-in code");
        }
        auto bytes = encoding::unbase64(std::string_view(image).substr(prefix.size()));
        if (bytes.empty()) {
            co_return std::unexpected("KuGou Music returned an invalid sign-in code");
        }
        qr_expires_ = Clock::now() + 120s;
        co_return QrCode{.image = std::move(bytes)};
    }

    Task<Result<QrStatus>> Kugou::qr_poll() {
        if (qr_key_.empty() || Clock::now() >= qr_expires_) {
            co_return QrStatus{.state = QrState::expired};
        }
        const auto generation = qr_gen_;
        const Edition target_edition = qr_edition_;
        auto query = client.common(target_edition);
        query.insert({{"plat", "4"}, {"srcappid", "2919"}, {"qrcode", qr_key_}});
        auto reply = co_await client.send(request("https://login-user.kugou.com/v2/get_userinfo_qrcode", query, {}, login_salt, client.headers(query)));
        if (generation != qr_gen_) {
            co_return std::unexpected("Sign-in cancelled");
        }
        auto parsed = co_await ok(parse_response(co_await ok(std::move(reply)), true));
        const auto &data = field(parsed, "data");
        QrStatus status;
        status.nickname = text(data, "nickname");
        status.avatar = text(first(data, {"pic", "picurl"}));
        switch (count(field(data, "status"), -1)) {
            case 0:
                status.state = QrState::expired;
                break;
            case 1:
                status.state = QrState::waiting;
                break;
            case 2:
                status.state = QrState::scanned;
                break;
            case 4: {
                auto uid = text(data, "userid"), token = text(data, "token");
                if (!numeric_id(uid) || token.empty()) {
                    co_return std::unexpected("KuGou Music returned an incomplete account session");
                }
                if (client.edition() != target_edition) {
                    client.session.erase("dfid");
                }
                client.session["edition"] = std::string(edition_profile(target_edition).id);
                client.session["userid"] = std::move(uid);
                client.session["token"] = std::move(token);
                client.session["nickname"] = status.nickname;
                client.session["avatar"] = status.avatar;
                client.session.erase("vip");
                liked_list_id_.clear();
                liked_session_gen_ = 0;
                playlist_gids_.clear();
                collected_gids_.clear();
                mixsong_ids_.clear();
                ++client.session_gen;
                status.state = QrState::confirmed;
                if (client.on_session) {
                    client.on_session();
                }
                cancel_login();
                break;
            }
            default:
                co_return std::unexpected("KuGou Music returned an unknown sign-in state");
        }
        co_return status;
    }

    Task<Result<std::vector<std::string>>> Kugou::search_suggest(std::string query) {
        auto body = co_await ok(co_await client.send(
            request("https://searchtip.kugou.com/getSearchTip", {{"MusicTipCount", "8"}, {"MVTipCount", "0"}, {"albumcount", "0"}, {"keyword", std::move(query)}})));
        auto root = parse_json(body);
        if (!root) {
            co_return std::vector<std::string>{};
        }
        std::vector<std::string> out;
        for (const auto &group : json::array(json::field(*root, "data"))) {
            for (const auto &rec : json::array(json::field(group, "RecordDatas"))) {
                if (auto hint = json::text(json::field(rec, "HintInfo")); !hint.empty()) {
                    out.push_back(std::move(hint));
                }
            }
        }
        co_return out;
    }

    Task<Result<Batch>> Kugou::search(std::string query, SearchKind kind, int offset, int limit) {
        if (!capabilities.supports_search(kind)) {
            co_return std::unexpected("Unsupported search category");
        }
        Params params{{"keyword", std::move(query)}, {"page", std::to_string(offset / limit + 1)}, {"pagesize", std::to_string(limit)}};
        if (kind == SearchKind::tracks || kind == SearchKind::artists) {
            client.ensure_mid();
            auto signed_params = client.common();
            signed_params.insert(params.begin(), params.end());
            std::string url = kind == SearchKind::tracks ? "https://gateway.kugou.com/v2/search/song" : "https://gateway.kugou.com/v1/search/author";
            if (kind == SearchKind::tracks) {
                signed_params.insert({{"platform", "AndroidFilter"}, {"iscorrection", "1"}, {"privilegefilter", "0"}, {"area_code", "1"}});
            }
            co_return parse_search(
                co_await ok(co_await client.send(request(std::move(url), signed_params, {}, client.sign_salt(), client.headers(signed_params, "complexsearch.kugou.com")))), kind,
                offset, limit);
        }
        std::string url;
        if (kind == SearchKind::albums) {
            url = "http://mobilecdn.kugou.com/api/v3/search/album";
        } else {
            url = "http://msearchretry.kugou.com/api/v3/search/special";
            params.insert({{"showtype", "10"}, {"filter", "0"}, {"version", "7910"}, {"sver", "2"}});
        }
        co_return parse_search(co_await ok(co_await client.send(request(std::move(url), std::move(params)))), kind, offset, limit);
    }

    Task<Result<std::vector<Track>>> Kugou::metadata(std::span<const std::string> hashes, uint64_t album_id, bool allow_missing) {
        std::vector<Track> result;
        result.reserve(hashes.size());
        for (auto chunk : hashes | std::views::chunk(100)) {
            const std::span batch(chunk);
            Value::array_t resources;
            resources.reserve(batch.size());
            for (const auto &hash : batch) {
                Value entry{{"hash", hash}};
                if (album_id > 0) {
                    entry["album_id"] = album_id;
                }
                resources.emplace_back(std::move(entry));
            }
            const auto &prof = client.profile();
            Value body{{"data", std::move(resources)},
                       {"area_code", "1"},
                       {"show_privilege", 1},
                       {"show_album_info", "1"},
                       {"is_publish", ""},
                       {"appid", prof.appid_num},
                       {"clientver", prof.clientver_num},
                       {"mid", client.get("mid")},
                       {"dfid", client.get("dfid").empty() ? "-" : client.get("dfid")},
                       {"clienttime", unix_timestamp<std::chrono::milliseconds>()},
                       {"key", std::string(prof.android_salt)},
                       {"fields", "album_info,author_name,audio_info,ori_audio_name,base,songname,classification"}};
            auto reply = co_await ok(co_await client.send(request("https://gateway.kugou.com/v3/album_audio/audio", {}, json::write(body), {},
                                                                  {"x-router: kmr.service.kugou.com", "KG-THash: 13a3164", "KG-RC: 1", "KG-Fake: 0", "KG-RF: 00869891",
                                                                   "User-Agent: Android712-AndroidPhone-11451-376-0-FeeCacheUpdate-wifi"})));
            auto songs = co_await ok(parse_metadata(reply, batch, allow_missing || batch.size() > 1));
            for (auto [i, song] : std::views::enumerate(songs)) {
                if (song.id.empty() && batch.size() > 1) {
                    if (auto resolved = co_await song_detail(batch[i], album_id)) {
                        song = std::move(*resolved);
                    } else if (!allow_missing) {
                        co_return std::unexpected(resolved.error());
                    }
                }
                if (!song.id.empty() && album_id > 0 && song.album_id.empty()) {
                    song.album_id = std::to_string(album_id);
                }
                result.push_back(std::move(song));
            }
        }
        co_return result;
    }

    Task<Result<std::vector<Track>>> Kugou::resolve_tracks(std::span<const std::string> hashes) {
        auto tracks = co_await ok(co_await metadata(hashes, 0, true));
        std::erase_if(tracks, [](const Track &t) {
            return t.id.empty();
        });
        co_return tracks;
    }

    Task<Result<Track>> Kugou::track_detail(std::string id) {
        if (id.starts_with("mixsong:")) {
            const std::string_view token = std::string_view(id).substr(8);
            if (token.empty() || !std::ranges::all_of(token, [](unsigned char c) {
                    return std::isalnum(c) || c == '_' || c == '-';
                })) {
                co_return std::unexpected("Invalid KuGou Music song link");
            }
            auto html = co_await ok(co_await client.send(request(std::format("https://www.kugou.com/mixsong/{}.html", token), {}, {}, {}, {"User-Agent: Mozilla/5.0"})));
            constexpr std::string_view marker = "dataFromSmarty";
            const size_t at = html.find(marker);
            const size_t open = at == html.npos ? html.npos : html.find('[', at + marker.size());
            Value::array_t rows;
            if (open == html.npos || glz::read_json(rows, std::string_view(html).substr(open)) || rows.empty()) {
                co_return std::unexpected("KuGou Music returned no song details for this link");
            }
            const auto &row = rows.front();
            co_return co_await song_detail(text(row, "hash"), parse_uint64(text(row, "album_id")));
        }
        if (const size_t colon = id.find(':'); colon != id.npos) {
            const uint64_t album_id = parse_uint64(std::string_view(id).substr(colon + 1));
            co_return co_await song_detail(id.substr(0, colon), album_id);
        }
        co_return co_await song_detail(std::move(id));
    }

    Task<Result<Track>> Kugou::song_detail(std::string hash, uint64_t album_id) {
        hash = hash_id(std::move(hash));
        if (hash.empty()) {
            co_return std::unexpected("Invalid KuGou Music song hash");
        }
        auto result = co_await ok(co_await metadata(std::span(&hash, 1), album_id));
        co_return std::move(result.front());
    }

    Task<Result<SongCredits>> Kugou::song_credits(Track track) {
        const std::string hash = hash_id(std::move(track.id));
        if (hash.empty()) {
            co_return std::unexpected("Invalid KuGou Music song hash");
        }
        Value entry{{"hash", hash}};
        if (const uint64_t aid = parse_uint64(track.album_id); aid > 0) {
            entry["album_id"] = aid;
        }
        const auto &prof = client.profile();
        Value body{{"data", Value::array_t{std::move(entry)}},
                   {"area_code", "1"},
                   {"show_privilege", 1},
                   {"show_album_info", "1"},
                   {"is_publish", ""},
                   {"appid", prof.appid_num},
                   {"clientver", prof.clientver_num},
                   {"mid", client.get("mid")},
                   {"dfid", client.get("dfid").empty() ? "-" : client.get("dfid")},
                   {"clienttime", unix_timestamp<std::chrono::milliseconds>()},
                   {"key", std::string(prof.android_salt)},
                   {"fields", "album_info,author_name,audio_info,ori_audio_name,base,songname,classification,extra"}};
        auto reply = co_await ok(co_await client.send(request("https://gateway.kugou.com/v3/album_audio/audio", {}, json::write(body), {},
                                                              {"x-router: kmr.service.kugou.com", "KG-THash: 13a3164", "KG-RC: 1", "KG-Fake: 0", "KG-RF: 00869891",
                                                               "User-Agent: Android712-AndroidPhone-11451-376-0-FeeCacheUpdate-wifi"})));
        auto parsed = co_await ok(parse_response(reply));
        auto index = co_await ok(index_metadata(response_data(parsed)));
        const auto *row = metadata_row(index, hash, true);
        if (!row) {
            co_return std::unexpected("KuGou Music returned no details for this song");
        }
        SongCredits out;
        auto push = [&](std::string_view label, std::string value) {
            value = trimmed(std::move(value));
            if (!value.empty()) {
                out.entries.emplace_back(std::string(label), std::move(value));
            }
        };
        const auto &album = field(*row, "album_info");
        const auto &base = field(*row, "base");
        const auto &extra = field(*row, "extra");
        if (const auto ori = trimmed(text(*row, "ori_audio_name")); !ori.empty() && ori != trimmed(text(*row, "songname"))) {
            push("Original title", ori);
        }
        push("Album", text(album, "album_name"));
        push("Lyricist", text(first(extra, {"lyricist", "words"})));
        push("Composer", text(first(extra, {"composer", "music"})));
        push("Arranger", text(first(extra, {"arrangement", "arranger"})));
        push("Language", text(first(base, {"language", "lang"})));
        std::string pub = text(first(album, {"publish_date", "publishtime"}));
        if (pub.empty()) {
            pub = text(base, "publish_date");
        }
        if (pub.size() >= 10) {
            pub.resize(10);
        }
        push("Release date", std::move(pub));
        std::string genres;
        for (const auto &tag : array(field(*row, "classification"))) {
            if (const auto name = trimmed(text(first(tag, {"tag_name", "name"}))); !name.empty()) {
                if (!genres.empty()) {
                    genres += " / ";
                }
                genres += name;
            }
        }
        push("Genre", std::move(genres));
        co_return out;
    }

    Task<Result<Stream>> Kugou::stream(Track track, Quality quality) {
        if (logged_in()) {
            co_await ok(co_await client.ensure_device());
        } else {
            client.ensure_mid();
            (void)co_await client.ensure_device();
        }
        const auto &prof = client.profile();
        if (track.cloud && logged_in()) {
            const auto h = lower_hash(hash_id(track.id));
            if (!h.empty()) {
                auto cquery = client.common();
                constexpr std::string_view pid = "20026";
                constexpr std::string_view cloud_salt = "ebd1ac3134c880bda6a2194537843caa0162e2e7";
                cquery.insert({{"userid", client.get("userid")},
                               {"token", client.get("token")},
                               {"hash", h},
                               {"ssa_flag", "is_fromtrack"},
                               {"version", "20102"},
                               {"ssl", "0"},
                               {"album_audio_id", track.media.empty() ? "0" : track.media},
                               {"pid", std::string(pid)},
                               {"audio_id", track.mid.empty() ? "0" : track.mid},
                               {"kv_id", "2"},
                               {"key", crypto::md5_hex(std::format("musicclound{}{}{}", h, pid, cloud_salt))},
                               {"bucket", "musicclound"},
                               {"name", track.title},
                               {"with_res_tag", "0"}});
                if (auto reply = co_await client.send(
                        request("https://gateway.kugou.com/bsstrackercdngz/v2/query_musicclound_url", cquery, {}, prof.android_salt, client.headers(cquery)))) {
                    if (auto parsed = parse_response(*reply)) {
                        const auto &data = response_data(*parsed);
                        std::string url = text(first(data, {"url", "play_url"}));
                        if (url.empty()) {
                            if (const auto urls = array(field(data, "url")); !urls.empty()) {
                                url = text(urls.front());
                            }
                        }
                        if (url.starts_with("http://") || url.starts_with("https://")) {
                            co_return Stream{.url = std::move(url), .level = "lossless"};
                        }
                    }
                }
            }
        }
        auto priv_query = client.common();
        if (logged_in()) {
            priv_query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        }
        uint64_t album_id = 0;
        std::from_chars(track.album_id.data(), track.album_id.data() + track.album_id.size(), album_id);
        Value body{{"appid", prof.appid_num},
                   {"area_code", "1"},
                   {"behavior", "play"},
                   {"clientver", prof.clientver_num},
                   {"need_hash_offset", 1},
                   {"relate", 1},
                   {"support_verify", 1},
                   {"resource", Value::array_t{Value{{"type", "audio"}, {"page_id", 0}, {"hash", lower_hash(track.id)}, {"album_id", album_id}}}},
                   {"qualities", Value::array_t{"128", "320", "flac", "high", "viper_clear", "viper_tape"}}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v2/get_res_privilege/lite", priv_query, json::write(body),
                                                                                          prof.android_salt, client.headers(priv_query, "media.store.kugou.com"))))));
        const auto rows = array(field(parsed, "data"));
        if (rows.empty()) {
            co_return std::unexpected("This song is unavailable from KuGou Music");
        }
        const auto &resource = rows.front();
        struct Candidate {
            std::string_view quality;
            std::string hash;
            size_t rank = 0;
            bool playable = false;
            int level = 0;
        };
        constexpr std::array<std::string_view, 6> qualities{"128", "320", "flac", "high", "viper_tape", "viper_clear"};
        auto rank_quality = [](size_t rank) {
            return rank >= 4 ? Quality::master : rank == 3 ? Quality::hires : rank == 2 ? Quality::lossless : rank == 1 ? Quality::exhigh : Quality::standard;
        };
        const size_t target = quality == Quality::master ? 5 : quality == Quality::hires ? 3 : quality == Quality::lossless ? 2 : quality == Quality::exhigh ? 1 : 0;
        const bool is_lite = client.edition() == Edition::lite;
        uint8_t song_avail = 0;
        std::string hash_320, hash_viper;
        std::vector<Candidate> candidates;
        candidates.reserve(qualities.size() + 1);
        for (const auto &file : array(field(resource, "relate_goods"))) {
            const auto found = std::ranges::find(qualities, text(file, "quality"));
            auto h = found != qualities.end() ? lower_hash(hash_id(text(file, "hash"))) : std::string{};
            const int priv = count(field(file, "privilege"));
            if (h.empty() || priv == 5) {
                continue;
            }
            const auto rank = static_cast<size_t>(found - qualities.begin());
            const bool playable = field(file, "status").is_null() ? (priv == 0) : (count(field(file, "status")) != 0);
            if (logged_in() || playable) {
                if (rank != 4) {
                    song_avail |= quality_bit(rank_quality(rank));
                } else if (hash_viper.empty()) {
                    hash_viper = h;
                }
                if (rank == 1 && hash_320.empty()) {
                    hash_320 = h;
                }
            }
            if (rank > target) {
                continue;
            }
            const int lvl = count(field(file, "level"));
            auto existing = std::ranges::find(candidates, qualities[rank], &Candidate::quality);
            if (existing == candidates.end()) {
                candidates.push_back({qualities[rank], std::move(h), rank, playable, lvl});
            } else if ((playable && !existing->playable) ||
                       (playable == existing->playable && (is_lite ? (lvl == 1 && existing->level != 1) : (lvl == 2 && existing->level != 2)))) {
                *existing = {qualities[rank], std::move(h), rank, playable, lvl};
            }
        }
        if (!hash_viper.empty() && hash_viper != hash_320) {
            song_avail |= quality_bit(Quality::master);
        }
        // Some tracks alias viper_tape to the 320 kbps MP3 file; drop that duplicate so lossless/Hi-Res is tried first.
        if (auto mp3_320 = std::ranges::find(candidates, std::string_view("320"), &Candidate::quality); mp3_320 != candidates.end()) {
            std::erase_if(candidates, [&](const Candidate &c) {
                return c.quality == "viper_tape" && c.hash == mp3_320->hash;
            });
        }
        if (!std::ranges::contains(candidates, std::string_view("128"), &Candidate::quality)) {
            candidates.push_back({"128", lower_hash(track.id), 0, false, 0});
        }
        if (logged_in()) {
            std::ranges::sort(candidates, [](const Candidate &a, const Candidate &b) {
                return a.rank > b.rank;
            });
            if (is_lite) {
                if (auto ogg_128 = lower_hash(hash_id(text(field(resource, "trans_param"), "ogg_128_hash"))); !ogg_128.empty()) {
                    if (!std::ranges::contains(candidates, ogg_128, &Candidate::hash)) {
                        candidates.push_back(Candidate{"128", std::move(ogg_128), 0, false, 1});
                    }
                }
            }
        } else {
            std::ranges::sort(candidates, [](const Candidate &a, const Candidate &b) {
                return a.playable != b.playable ? a.playable > b.playable : a.rank > b.rank;
            });
            if (candidates.front().playable) {
                std::erase_if(candidates, [](const Candidate &c) {
                    return !c.playable;
                });
            } else {
                // No anonymous full tier is playable; send one 128 request to confirm or collect hash_offset for preview.
                auto standard = std::ranges::find(candidates, std::string_view("128"), &Candidate::quality);
                Candidate only = standard != candidates.end() ? std::move(*standard) : std::move(candidates.front());
                candidates.clear();
                candidates.push_back(std::move(only));
            }
        }

        const auto res_album_id = text(resource, "album_id");
        const auto mixsong = text(resource, "album_audio_id");
        if (const auto canonical = hash_id(track.id); !canonical.empty() && !mixsong.empty()) {
            put_bounded(mixsong_ids_, canonical, mixsong, 512);
        }

        std::string user_authorization;
        if (logged_in()) {
            auto auth_query = client.common();
            auth_query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}, {"module_id", "51"}});
            auto user_auth = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v1/user_verify", auth_query, {}, prof.android_salt,
                                                                                                 client.headers(auth_query, "trackercdngz.kugou.com")))),
                                                        true));
            user_authorization = text(field(user_auth, "data"), "auth");
            if (user_authorization.empty()) {
                co_return std::unexpected("KuGou Music returned no streaming authorization");
            }
        }

        auto make_url_query = [&](std::string_view req_hash, std::string_view req_quality) {
            auto q = client.common();
            if (logged_in()) {
                q.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
            }
            q["clientver"] = "11430";
            q.insert({{"hash", std::string(req_hash)},
                      {"album_id", res_album_id},
                      {"album_audio_id", mixsong},
                      {"quality", std::string(req_quality)},
                      {"area_code", "1"},
                      {"ssa_flag", "is_fromtrack"},
                      {"version", "11430"},
                      {"page_id", std::string(prof.page_id)},
                      {"ppage_id", std::string(prof.ppage_id)},
                      {"behavior", "play"},
                      {"pid", std::string(prof.pid)},
                      {"cmd", "26"},
                      {"pidversion", "3001"},
                      {"cdnBackup", "1"},
                      {"module", ""}});
            q["key"] = crypto::md5_hex(std::string(req_hash) + std::string(prof.url_key_salt) + q.at("appid") + q.at("mid") + (logged_in() ? client.get("userid") : "0"));
            return q;
        };

        const std::string canonical_hash = hash_id(track.id);
        const std::string climax_url = std::format("https://expendablekmrcdn.kugou.com/v1/audio_climax/audio?data={}",
                                                   encoding::url_encode(json::write(Value::array_t{Value{{"hash", canonical_hash.empty() ? track.id : canonical_hash}}})));
        bool fetched_climax = false;
        std::string climax_reply;
        Value denied_offset;
        std::string last_error;

        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto &cand = candidates[i];
            auto query = make_url_query(cand.hash, cand.quality);
            std::string url = "https://gateway.kugou.com/v5/url";
            std::string_view router = "trackercdn.kugou.com";
            if (logged_in()) {
                auto auth_query = client.common();
                auth_query["clientver"] = "11561";
                auth_query.insert({{"userid", client.get("userid")},
                                   {"token", client.get("token")},
                                   {"module_id", "51"},
                                   {"authorization", user_authorization},
                                   {"hash", cand.hash},
                                   {"album_audio_id", mixsong}});
                auto auth_reply = co_await client.send(
                    request("https://gateway.kugou.com/v1/authorization", auth_query, {}, prof.android_salt, client.headers(auth_query, "trackercdngz.kugou.com")));
                if (!auth_reply) {
                    co_return std::unexpected(std::move(auth_reply).error());
                }
                auto track_auth = parse_response(*auth_reply);
                if (!track_auth) {
                    if (auto parsed_err = parse_json(*auth_reply); parsed_err && count(first(*parsed_err, {"error_code", "errcode", "err_code"})) == 20028) {
                        co_return std::unexpected(std::move(track_auth).error());
                    }
                    last_error = std::move(track_auth).error();
                    continue;
                }
                const auto &data = field(*track_auth, "data");
                const auto auth = text(data, "auth"), open_time = text(data, "open_time");
                if (auth.empty() || open_time.empty()) {
                    last_error = "KuGou Music returned incomplete song authorization";
                    continue;
                }
                query["clientver"] = "11561";
                query.insert({{"auth", auth}, {"open_time", open_time}, {"need_m", "0"}, {"ptype", "0"}, {"need_ogg", "1"}, {"mtype", "0"}, {"module_id", "51"}});
                url = "https://gateway.kugou.com/tracker/v5/url";
                router = {};
            } else {
                query["IsFreePart"] = "0";
            }

            std::string reply;
            if (!fetched_climax) {
                fetched_climax = true;
                std::vector<Task<Result<std::string>>> stream_tasks;
                stream_tasks.reserve(2);
                stream_tasks.push_back(client.send(request(std::move(url), query, {}, prof.android_salt, client.headers(query, router))));
                stream_tasks.push_back(client.send(request(climax_url), net::Retry::never));
                auto stream_replies = co_await when_all(std::move(stream_tasks));
                if (stream_replies[1]) {
                    climax_reply = std::move(*stream_replies[1]);
                }
                reply = co_await ok(std::move(stream_replies[0]));
            } else {
                reply = co_await ok(co_await client.send(request(std::move(url), query, {}, prof.android_salt, client.headers(query, router))));
            }

            auto full = co_await ok(parse_json(reply));
            if (json::number(field(full, "status")) == 2) {
                if (denied_offset.is_null() && !field(full, "hash_offset").is_null()) {
                    denied_offset = field(full, "hash_offset");
                }
                continue;
            }
            const bool security_challenge = count(first(full, {"error_code", "errcode", "err_code"})) == 20028;
            auto stream = parse_stream_value(std::move(full), false, cand.quality);
            if (stream) {
                if (!climax_reply.empty()) {
                    apply_climax(*stream, climax_reply);
                }
                const auto g = parse_quality_level(stream->level);
                stream->available_qualities = song_avail | (g ? quality_bit(*g) : 0);
                co_return std::move(*stream);
            }
            if (security_challenge) {
                co_return std::unexpected(std::move(stream).error());
            }
            last_error = std::move(stream).error();
        }

        // The service uses status=2 for a denied full track. Only request a preview
        // when the service actually supplies its playable interval; this does not grant full playback.
        const auto &offset = denied_offset.is_null() ? field(field(resource, "trans_param"), "hash_offset") : denied_offset;
        if (json::number(field(offset, "end_ms")) <= json::number(field(offset, "start_ms"))) {
            co_return std::unexpected(last_error.empty() ? "This song is unavailable from KuGou Music" : std::move(last_error));
        }
        const auto standard_cand = std::ranges::find(candidates, std::string_view("128"), &Candidate::quality);
        const std::string fallback_hash = standard_cand != candidates.end() ? standard_cand->hash : lower_hash(track.id);
        auto preview_query = make_url_query(fallback_hash, "128");
        preview_query["IsFreePart"] = "1";
        auto preview = co_await ok(
            co_await client.send(request("https://gateway.kugou.com/v5/url", preview_query, {}, prof.android_salt, client.headers(preview_query, "trackercdn.kugou.com"))));
        auto stream = co_await ok(parse_stream(preview, true, "128"));
        stream.available_qualities = quality_bit(Quality::standard);
        if (!climax_reply.empty()) {
            apply_climax(stream, climax_reply);
        }
        co_return stream;
    }

    Task<Result<std::vector<LyricLine>>> Kugou::lyrics(Track track) {
        Params query{{"ver", "1"},       {"man", "yes"},
                     {"client", "pc"},   {"keyword", track.title},
                     {"hash", track.id}, {"timelength", std::to_string(static_cast<int64_t>(track.duration) * 1000)},
                     {"lrctxt", "1"}};
        auto parsed = co_await ok(parse_json(co_await ok(co_await client.send(request("http://lyrics.kugou.com/search", std::move(query), {}, {}, lyric_headers())))));
        const auto candidates = array(field(parsed, "candidates"));
        if (candidates.empty()) {
            co_return std::vector<LyricLine>{};
        }
        auto available = candidates | std::views::filter([](const Value &candidate) {
                             return !text(candidate, "id").empty() && !text(candidate, "accesskey").empty();
                         });
        // For the same song and singer, prefer the recording closest in length. Keep service order when metadata cannot distinguish them.
        auto rank = [&](const Value &candidate) {
            const bool same_song = !track.title.empty() && !track.artist.empty() && json::text_view(field(candidate, "song")) == track.title &&
                                   json::text_view(field(candidate, "singer")) == track.artist;
            const int ms = count(field(candidate, "duration"));
            const int64_t distance = same_song && ms && track.duration ? std::abs(static_cast<int64_t>(ms / 1000) - track.duration) : INT64_MAX;
            return std::pair{!same_song, distance};
        };
        const auto candidate = std::ranges::min_element(available, {}, rank);
        if (candidate == available.end()) {
            co_return std::unexpected("KuGou Music returned an invalid lyric candidate");
        }
        const auto format = count(field(*candidate, "krctype")) == 1 && count(field(*candidate, "contenttype")) != 1 ? "krc" : "lrc";
        Params download{{"ver", "1"}, {"client", "pc"}, {"id", text(*candidate, "id")}, {"accesskey", text(*candidate, "accesskey")}, {"fmt", format}, {"charset", "utf8"}};
        co_return parse_lyric_download(co_await ok(co_await client.send(request("http://lyrics.kugou.com/download", std::move(download), {}, {}, lyric_headers()))));
    }

    Task<Result<Batch>> Kugou::song_page(std::string url, Params query, int offset, int limit, std::string album_id) {
        query["page"] = std::to_string(offset / limit + 1);
        query["pagesize"] = std::to_string(limit);
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(std::move(url), std::move(query))))));
        const auto &data = response_data(parsed);
        const auto &rows = field(data, "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete song list");
        }
        std::vector<std::string> hashes;
        std::vector<const Value *> kept_rows;
        hashes.reserve(rows.size());
        kept_rows.reserve(rows.size());
        for (const auto &row : array(rows)) {
            if (auto h = row_hash(row); !h.empty()) {
                hashes.push_back(std::move(h));
                kept_rows.push_back(&row);
            }
        }
        Batch batch;
        batch.total = count(field(data, "total"));
        co_await ok(continue_page(batch, offset, limit, rows.size()));
        batch.tracks = co_await ok(co_await metadata(hashes, 0, true));
        for (size_t i = 0; i < batch.tracks.size(); ++i) {
            auto &track = batch.tracks[i];
            if (track.id.empty()) {
                continue;
            }
            const auto &row = *kept_rows[i];
            track.media = text(row, "album_audio_id");
            if (!album_id.empty()) {
                track.album_id = album_id;
            }
            apply_artists(track, field(row, "authors"), "author_id", "author_name");
        }
        std::erase_if(batch.tracks, [](const Track &t) {
            return t.id.empty();
        });
        co_return batch;
    }

    Task<Result<Kugou::PlaylistSnapshot>> Kugou::account_playlist_snapshot(std::string_view listid, bool with_overlays) {
        co_await ok(co_await client.ensure_account());
        PlaylistSnapshot snapshot;
        std::unordered_set<std::string> seen_pages;
        int received = 0, total = -1;
        size_t next_index = 0;
        for (int page = 1; page <= 100; ++page) {
            auto query = client.common();
            query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
            Value body{{"listid", std::string(listid)},
                       {"userid", client.get("userid")},
                       {"token", client.get("token")},
                       {"type", 0},
                       {"page", page},
                       {"pagesize", 300},
                       {"area_code", 1},
                       {"allplatform", 1},
                       {"show_cover", 1}};
            auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v4/get_list_all_file_v3", query, json::write(body),
                                                                                              client.sign_salt(), client.headers(query, "cloudlist.service.kugou.com")))),
                                                     true));
            const auto &data = field(parsed, "data");
            const auto &rows = first(data, {"info", "list"});
            const int current_total = count(first(data, {"count", "total"}), -1);
            if (page == 1) {
                total = current_total;
                snapshot.list_ver = count(first(data, {"list_ver", "ver"}));
            }
            if (total >= 0 && current_total >= 0 && total != current_total) {
                co_return std::unexpected("KuGou Music playlist changed while loading; refresh it");
            }
            if (rows.is_null() && (total <= 0 || page > 1)) {
                break;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete playlist");
            }
            if (rows.empty()) {
                break;
            }
            std::vector<std::string> page_hashes;
            std::vector<PlaylistEntry> page_entries;
            page_hashes.reserve(rows.size());
            page_entries.reserve(rows.size());
            for (const auto &row : array(rows)) {
                auto h = row_hash(row);
                if (h.empty()) {
                    continue;
                }
                page_hashes.push_back(h);
                page_entries.push_back({.hash = std::move(h),
                                        .fileid = parse_uint64(text(first(row, {"fileid", "file_id"}))),
                                        .sort = row_sort(row),
                                        .index = next_index++,
                                        .overlay = with_overlays ? row_overlay<TrackOverlay>(row) : TrackOverlay{}});
            }
            if (!page_hashes.empty() && !seen_pages.insert(page_key(page_hashes)).second) {
                co_return std::unexpected("KuGou Music playlist changed while loading; refresh it");
            }
            snapshot.entries.insert(snapshot.entries.end(), std::make_move_iterator(page_entries.begin()), std::make_move_iterator(page_entries.end()));
            received += static_cast<int>(rows.size());
            if ((total >= 0 && received >= total) || rows.size() < 300) {
                break;
            }
        }
        // /v4/get_list_all_file_v3 returns pages in oldest-added (fileid) order while `sort` holds
        // each row's 0-based global display position (0 = top). Sort globally across pages; rows
        // missing `sort` sink after positioned rows, and ties break newest-first.
        std::ranges::sort(snapshot.entries, [](const PlaylistEntry &a, const PlaylistEntry &b) {
            if (a.sort.has_value() != b.sort.has_value()) {
                return a.sort.has_value();
            }
            if (a.sort && *a.sort != *b.sort) {
                return *a.sort < *b.sort;
            }
            if (a.fileid != b.fileid) {
                return a.fileid > b.fileid;
            }
            return a.index > b.index;
        });
        co_return snapshot;
    }

    Task<Result<std::vector<Kugou::PlaylistEntry>>> Kugou::account_playlist_entries(std::string_view listid) {
        co_return (co_await account_playlist_snapshot(listid)).transform([](PlaylistSnapshot snapshot) {
            return std::move(snapshot.entries);
        });
    }

    Task<Result<std::vector<Track>>> Kugou::collection_tracks(std::string_view gid) {
        if (logged_in()) {
            co_await ok(co_await client.ensure_device());
        } else {
            client.ensure_mid();
        }
        std::vector<std::string> hashes;
        std::vector<TrackOverlay> overlays;
        std::unordered_set<std::string> seen_pages;
        int received = 0, total = -1;
        for (int page = 0; page < 100; ++page) {
            auto query = client.common();
            if (logged_in()) {
                query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
            }
            query.insert({{"area_code", "1"},
                          {"begin_idx", std::to_string(page * 100)},
                          {"plat", "1"},
                          {"type", "1"},
                          {"mode", "1"},
                          {"personal_switch", "1"},
                          {"pagesize", "100"},
                          {"global_collection_id", std::string(gid)}});
            auto parsed = co_await ok(parse_response(co_await ok(
                co_await client.send(request("https://gateway.kugou.com/pubsongs/v2/get_other_list_file_nofilt", query, {}, client.sign_salt(), client.headers(query))))));
            const auto &data = response_data(parsed);
            const auto &rows = first(data, {"songs", "info"});
            int current_total = count(first(data, {"count", "total"}), -1);
            if (current_total < 0) {
                current_total = count(field(field(data, "list_info"), "count"), -1);
            }
            if (page == 0) {
                total = current_total;
            }
            if (rows.is_null() && (total <= 0 || page > 0)) {
                break;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete playlist");
            }
            if (rows.empty()) {
                break;
            }
            std::vector<std::string> page_hashes;
            page_hashes.reserve(rows.size());
            overlays.reserve(hashes.size() + rows.size());
            for (const auto &row : array(rows)) {
                auto h = row_hash(row);
                if (h.empty()) {
                    continue;
                }
                page_hashes.push_back(h);
                hashes.push_back(std::move(h));
                overlays.push_back(row_overlay<TrackOverlay>(row));
            }
            if (!page_hashes.empty() && !seen_pages.insert(page_key(page_hashes)).second) {
                break;
            }
            received += static_cast<int>(rows.size());
            if ((total >= 0 && received >= total) || rows.size() < 100) {
                break;
            }
        }
        auto songs = co_await ok(co_await metadata(hashes, 0, true));
        apply_overlays(songs, overlays);
        co_return songs;
    }

    Task<Result<std::string>> Kugou::resolve_album_id(std::string_view id) {
        if (id.starts_with("info:")) {
            const std::string_view slug = id.substr(5);
            if (slug.empty() || !std::ranges::all_of(slug, [](unsigned char c) {
                    return std::isalnum(c) || c == '_' || c == '-';
                })) {
                co_return std::unexpected("Invalid KuGou Music album link");
            }
            auto html = co_await ok(co_await client.send(
                request(std::format("https://m.kugou.com/album/info/{}/", slug), {}, {}, {}, {"User-Agent: Mozilla/5.0 (iPhone; CPU iPhone OS 15_0 like Mac OS X)"})));
            constexpr std::string_view marker = "list_id";
            for (size_t pos = html.find(marker); pos != html.npos; pos = html.find(marker, pos + marker.size())) {
                auto value = trim(std::string_view(html).substr(pos + marker.size()));
                if (!value.starts_with('=')) {
                    continue;
                }
                value = trim(value.substr(1));
                if (value.starts_with('"') || value.starts_with('\'')) {
                    value.remove_prefix(1);
                }
                const auto digits = value.substr(0, value.find_first_not_of("0123456789"));
                if (!digits.empty()) {
                    co_return std::string(digits);
                }
            }
            co_return std::unexpected("KuGou Music returned no album ID for this link");
        }
        if (!numeric_id(id)) {
            co_return std::unexpected("Invalid KuGou Music album ID");
        }
        co_return std::string(id);
    }

    Task<Result<std::vector<Track>>> Kugou::tracks(Card card) {
        if (card.kind == CardKind::artist) {
            auto songs = co_await ok(co_await artist_songs(card.id, 0));
            co_return std::move(songs.tracks);
        }
        if (card.kind == CardKind::album || card.id.starts_with("top:")) {
            const bool is_album = card.kind == CardKind::album;
            std::string album_id;
            std::string url = is_album ? "http://mobiles.kugou.com/api/v3/album/song" : "http://mobilecdnbj.kugou.com/api/v3/rank/song";
            Params query{{"version", "9108"}, {"plat", "0"}, {"area_code", is_album ? "0" : "1"}, {"with_res_tag", "0"}};
            if (is_album) {
                album_id = co_await ok(co_await resolve_album_id(card.id));
                query["albumid"] = album_id;
            } else {
                query.insert({{"rankid", card.id.substr(4)}, {"ranktype", "1"}, {"show_portrait_mv", "1"}});
            }
            std::vector<Track> result;
            int offset = 0, page_n = 0;
            do {
                auto page = co_await ok(co_await song_page(url, query, offset, 100, album_id));
                result.insert(result.end(), std::make_move_iterator(page.tracks.begin()), std::make_move_iterator(page.tracks.end()));
                offset = page.next_offset;
            } while (offset >= 0 && ++page_n < 100);
            co_return result;
        }
        if (card.id.starts_with("account:")) {
            const auto listid = co_await ok(account_list_id(card.id));
            if (!card.owned && card.id != liked_list_id_) {
                if (auto it = collected_gids_.find(card.id); it != collected_gids_.end()) {
                    co_return co_await collection_tracks(it->second);
                }
            }
            auto snapshot = co_await account_playlist_snapshot(listid, true);
            if ((!snapshot || snapshot->entries.empty()) && !card.owned && card.id != liked_list_id_) {
                std::string collected_gid;
                (void)co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int) {
                    if (count(field(row, "source")) == 2 || row_id != listid) {
                        return false;
                    }
                    if (!playlist_row_owned(row, client.get("userid"))) {
                        collected_gid = playlist_row_gid(row);
                    }
                    return true;
                });
                if (!collected_gid.empty()) {
                    put_bounded(collected_gids_, card.id, collected_gid);
                    co_return co_await collection_tracks(collected_gid);
                }
            }
            auto resolved = co_await ok(std::move(snapshot));
            std::vector<std::string> hashes;
            std::vector<TrackOverlay> overlays;
            hashes.reserve(resolved.entries.size());
            overlays.reserve(resolved.entries.size());
            for (auto &entry : resolved.entries) {
                hashes.push_back(std::move(entry.hash));
                overlays.push_back(std::move(entry.overlay));
            }
            auto songs = co_await ok(co_await metadata(hashes, 0, true));
            apply_overlays(songs, overlays);
            co_return songs;
        }
        if (!numeric_id(card.id)) {
            co_return std::unexpected("Invalid KuGou Music playlist ID");
        }
        std::vector<std::string> hashes;
        std::vector<TrackOverlay> overlays;
        std::unordered_set<std::string> seen_pages;
        int received = 0, total = -1;
        for (int page = 1; page <= 100; ++page) {
            Params query{{"srcappid", "2919"},   {"clientver", "20000"},         {"appid", "1058"},   {"type", "0"},
                         {"module", "playlist"}, {"page", std::to_string(page)}, {"pagesize", "100"}, {"specialid", card.id}};
            auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(
                "https://pubsongscdn.kugou.com/v2/get_other_list_file", std::move(query), {}, login_salt,
                {"Referer: https://m3ws.kugou.com/share/index.php", "dfid: -",
                 "User-Agent: Mozilla/5.0 (iPhone; CPU iPhone OS 11_0 like Mac OS X) AppleWebKit/604.1.38 (KHTML, like Gecko) Version/11.0 Mobile/15A372 Safari/604.1"})))));
            const auto &data = response_data(parsed), &rows = field(data, "info");
            const int current_total = count(field(data, "count"), -1);
            if (page == 1) {
                total = current_total;
            }
            if (total >= 0 && current_total >= 0 && total != current_total) {
                co_return std::unexpected("KuGou Music returned inconsistent playlist pagination");
            }
            if (rows.is_null() && (total <= 0 || page > 1)) {
                break;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete public playlist");
            }
            if (rows.empty()) {
                break;
            }
            std::vector<std::string> batch;
            batch.reserve(rows.size());
            overlays.reserve(hashes.size() + rows.size());
            for (const auto &row : array(rows)) {
                auto h = row_hash(row);
                if (h.empty()) {
                    continue;
                }
                batch.push_back(h);
                hashes.push_back(std::move(h));
                overlays.push_back(row_overlay<TrackOverlay>(row));
            }
            if (!batch.empty() && !seen_pages.insert(page_key(batch)).second) {
                co_return std::unexpected("KuGou Music returned inconsistent playlist pagination");
            }
            received += static_cast<int>(rows.size());
            if ((total >= 0 && received >= total) || rows.size() < 100) {
                break;
            }
        }
        auto songs = co_await ok(co_await metadata(hashes, 0, true));
        apply_overlays(songs, overlays);
        co_return songs;
    }

    Task<Result<std::vector<Card>>> Kugou::recommended_playlists() {
        auto page = co_await ok(co_await square({}, 0));
        co_return std::move(page.cards);
    }

    Task<Result<std::vector<Card>>> Kugou::toplists() {
        Params query{{"version", "9108"}, {"plat", "0"}, {"showtype", "2"}, {"parentid", "0"}, {"apiver", "6"}, {"area_code", "1"}, {"withsong", "1"}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v5/rank/list", std::move(query))))));
        const auto &rows = field(response_data(parsed), "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete chart list");
        }
        std::vector<Card> cards;
        for (const auto &row : array(rows)) {
            if (count(field(row, "isvol")) != 1) {
                continue;
            }
            auto id = text(row, "rankid");
            if (id.empty()) {
                co_return std::unexpected("KuGou Music returned an incomplete chart list");
            }
            cards.push_back({.source = Source::kugou,
                             .id = "top:" + id,
                             .title = text(row, "rankname"),
                             .subtitle = text(row, "update_frequency"),
                             .cover = text(first(row, {"imgurl", "img_cover"})),
                             .commentable = false});
        }
        co_return cards;
    }

    Task<Result<Categories>> Kugou::categories() {
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(std::string(square_url), {{"is_smarty", "1"}})))));
        const auto &data = field(parsed, "data");
        Categories result;
        const auto &hot = field(data, "hotTag");
        if (count(field(hot, "status")) == 1) {
            if (const auto *tags = field(hot, "data").get_if<Value::object_t>()) {
                for (const auto &[key, tag] : *tags) {
                    result.hot.push_back({text(tag, "special_id"), text(tag, "special_name")});
                }
            }
        }
        const auto *groups = field(data, "tagids").get_if<Value::object_t>();
        if (!groups) {
            co_return std::unexpected("KuGou Music returned incomplete playlist categories");
        }
        for (const auto &[name, group] : *groups) {
            std::vector<Category> tags;
            for (const auto &tag : array(field(group, "data"))) {
                tags.push_back({text(tag, "id"), text(tag, "name")});
            }
            result.groups.emplace_back(name, std::move(tags));
        }
        co_return result;
    }

    Task<Result<Batch>> Kugou::square(std::string category, int offset, bool) {
        if (offset == 0 || square_page_size_ <= 0 || square_category_ != category) {
            Params query{{"is_smarty", "1"}};
            if (!category.empty()) {
                query.insert({{"cdn", "cdn"}, {"t", "5"}, {"c", category}});
            }
            auto parsed_info = co_await ok(parse_response(co_await ok(co_await client.send(request(std::string(square_url), std::move(query))))));
            const auto &params = field(field(parsed_info, "data"), "params");
            const auto page_size = count(field(params, "pagesize"));
            if (!page_size) {
                co_return std::unexpected("KuGou Music returned invalid playlist pagination");
            }
            square_category_ = category;
            square_page_size_ = page_size;
            square_total_ = count(field(params, "total"));
        }
        const int page_size = square_page_size_;
        const int total = square_total_;
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(
            request(std::string(square_url), {{"is_ajax", "1"}, {"cdn", "cdn"}, {"t", "5"}, {"c", category}, {"p", std::to_string(offset / page_size + 1)}})))));
        const auto &rows = field(parsed, "special_db");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete playlist page");
        }
        Batch result;
        result.total = total;
        for (const auto &row : array(rows)) {
            auto card = playlist_card(row);
            if (card.id.empty() || card.title.empty()) {
                co_return std::unexpected("KuGou Music returned incomplete playlist details");
            }
            result.cards.push_back(std::move(card));
        }
        co_await ok(continue_page(result, offset, page_size, rows.size()));
        co_return result;
    }

    Task<Result<std::vector<Track>>> Kugou::new_songs(std::string area) {
        auto page =
            co_await ok(co_await song_page("http://mobilecdnbj.kugou.com/api/v3/rank/newsong",
                                           {{"version", "9108"}, {"plat", "0"}, {"with_cover", "1"}, {"type", area.empty() ? "1" : std::move(area)}, {"area_code", "1"}}, 0, 30));
        co_return std::move(page.tracks);
    }

    Task<Result<Batch>> Kugou::new_albums(std::string area, int offset) {
        constexpr int limit = 20;
        auto parsed =
            co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/album/list", {{"version", "9108"},
                                                                                                                                   {"plat", "0"},
                                                                                                                                   {"type", area.empty() ? "1" : std::move(area)},
                                                                                                                                   {"page", std::to_string(offset / limit + 1)},
                                                                                                                                   {"pagesize", std::to_string(limit)}})))));
        const auto &data = response_data(parsed), &rows = field(data, "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete album list");
        }
        Batch result;
        result.total = count(field(data, "total"));
        result.cards.reserve(rows.size());
        for (const auto &row : array(rows)) {
            result.cards.push_back(album_card(row));
        }
        co_await ok(continue_page(result, offset, limit, rows.size()));
        co_return result;
    }

    Task<Result<AlbumInfo>> Kugou::album(std::string id) {
        const std::string album_id = co_await ok(co_await resolve_album_id(id));
        auto songs = co_await ok(co_await tracks({.kind = CardKind::album, .source = Source::kugou, .id = album_id}));
        AlbumInfo result;
        result.id = album_id;
        if (auto reply = co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/album/info", {{"albumid", album_id}}))) {
            if (auto parsed = parse_response(*reply)) {
                const auto &data = response_data(*parsed);
                result.title = text(data, "albumname");
                result.cover = text(first(data, {"imgurl", "sizable_cover"}));
                result.artist = text(data, "singername");
                result.artist_id = text(data, "singerid");
                auto published = text(data, "publishtime");
                if (published.size() >= 10) {
                    published.resize(10);
                }
                result.date = std::move(published);
                result.company = text(first(data, {"publishcompany", "company"}));
                result.about = std::string(trim(text(data, "intro")));
            }
        }
        if (result.title.empty() && !songs.empty()) {
            result.title = songs.front().album;
        }
        if (result.cover.empty() && !songs.empty()) {
            result.cover = songs.front().cover;
        }
        if (result.artist.empty() && !songs.empty()) {
            result.artist = songs.front().artist;
            result.artist_id = songs.front().artist_id;
        }
        result.thread = album_id;
        result.tracks = std::move(songs);
        co_return result;
    }

    Task<Result<ArtistInfo>> Kugou::artist(std::string id) {
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobiles.kugou.com/api/v5/singer/info", {{"singerid", std::move(id)}})))));
        const auto &data = response_data(parsed);
        auto name = text(data, "singername");
        if (name.empty()) {
            co_return std::unexpected("KuGou Music returned incomplete artist details");
        }
        const auto alias = text(data, "alias");
        co_return ArtistInfo{.name = std::move(name),
                             .alias = std::string(trim(alias)),
                             .avatar = text(data, "imgurl"),
                             .songs = count(field(data, "songcount")),
                             .albums = count(field(data, "albumcount"))};
    }

    Task<Result<Batch>> Kugou::artist_songs(std::string id, int offset, bool newest) {
        auto page = co_await ok(co_await song_page("http://mobiles.kugou.com/api/v5/singer/song", {{"singerid", id}, {"sorttype", newest ? "1" : "2"}}, offset, 100));
        for (auto &track : page.tracks) {
            track.artist_id = id;
        }
        co_return page;
    }

    Task<Result<Batch>> Kugou::artist_albums(std::string id, int offset) {
        constexpr int limit = 30;
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(
            "http://mobiles.kugou.com/api/v5/singer/album", {{"singerid", std::move(id)}, {"page", std::to_string(offset / limit + 1)}, {"pagesize", std::to_string(limit)}})))));
        const auto &data = response_data(parsed), &rows = field(data, "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete album list");
        }
        Batch result;
        result.total = count(field(data, "total"));
        for (const auto &row : array(rows)) {
            result.cards.push_back(album_card(row));
        }
        co_await ok(continue_page(result, offset, limit, rows.size()));
        co_return result;
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Kugou::artist_intro(std::string id) {
        if (!numeric_id(id)) {
            co_return std::unexpected("Invalid KuGou Music artist ID");
        }
        client.ensure_mid();
        auto query = client.common();
        auto hdrs = client.headers(query, "openapi.kugou.com");
        hdrs.emplace_back("kg-tid: 36");
        if (auto reply =
                co_await client.send(request("https://gateway.kugou.com/kmr/v3/author", query, json::write(Value{{"author_id", id}}), client.sign_salt(), std::move(hdrs)))) {
            if (auto parsed = parse_response(*reply)) {
                const auto &data = response_data(*parsed);
                std::vector<std::pair<std::string, std::string>> out;
                for (const auto &sec : array(field(data, "long_intro"))) {
                    if (auto content = trimmed(text(sec, "content")); !content.empty()) {
                        out.emplace_back(trimmed(text(sec, "title")), std::move(content));
                    }
                }
                if (!out.empty()) {
                    co_return out;
                }
                if (auto raw = trimmed(text(data, "intro")); !raw.empty()) {
                    co_return std::vector<std::pair<std::string, std::string>>{{"", std::move(raw)}};
                }
            }
        }
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobiles.kugou.com/api/v5/singer/info", {{"singerid", std::move(id)}})))));
        co_return std::vector<std::pair<std::string, std::string>>{{"", trimmed(text(first(response_data(parsed), {"profile", "intro"})))}};
    }

    Task<Result<std::string>> Kugou::resolve_song_mixsongid(std::string hash) {
        hash = hash_id(std::move(hash));
        if (hash.empty()) {
            co_return std::unexpected("Invalid KuGou Music song hash");
        }
        auto track = co_await ok(co_await song_detail(hash));
        if (parse_uint64(track.media)) {
            co_return std::move(track.media);
        }
        client.ensure_mid();
        const auto &prof = client.profile();
        auto query = client.common();
        Value body{{"appid", prof.appid_num},
                   {"area_code", "1"},
                   {"behavior", "play"},
                   {"clientver", prof.clientver_num},
                   {"need_hash_offset", 1},
                   {"relate", 1},
                   {"support_verify", 1},
                   {"resource", Value::array_t{Value{{"type", "audio"}, {"page_id", 0}, {"hash", lower_hash(hash)}, {"album_id", parse_uint64(track.album_id)}}}},
                   {"qualities", Value::array_t{"128", "320", "flac", "high"}}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(
            request("https://gateway.kugou.com/v2/get_res_privilege/lite", query, json::write(body), prof.android_salt, client.headers(query, "media.store.kugou.com"))))));
        const auto rows = array(field(parsed, "data"));
        auto mixsongid = rows.empty() ? std::string{} : text(rows.front(), "album_audio_id");
        if (!parse_uint64(mixsongid)) {
            co_return std::unexpected("KuGou Music returned no audio ID for this song");
        }
        co_return mixsongid;
    }

    Task<Result<std::string>> Kugou::resolve_playlist_gid(std::string_view id) {
        if (id.starts_with("top:")) {
            co_return std::unexpected("KuGou Music comments are not available for charts");
        }
        if (id.starts_with("collection_")) {
            co_return std::string(id);
        }
        if (auto it = playlist_gids_.find(id); it != playlist_gids_.end()) {
            co_return it->second;
        }
        std::string gid;
        if (id.starts_with("account:")) {
            const auto listid = co_await ok(account_list_id(id));
            const bool found = co_await ok(co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int) {
                if (count(field(row, "source")) == 2 || row_id != listid) {
                    return false;
                }
                if (count(field(row, "is_pri")) != 0 || count(field(row, "is_def")) == 2) {
                    return true;
                }
                gid = playlist_row_gid(row);
                return true;
            }));
            if (!found || gid.empty()) {
                co_return std::unexpected("KuGou Music comments are unavailable for this playlist");
            }
        } else {
            if (!numeric_id(id)) {
                co_return std::unexpected("Invalid KuGou Music playlist ID");
            }
            auto parsed =
                co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/special/info", {{"specialid", std::string(id)}})))));
            const auto &data = response_data(parsed);
            gid = text(data, "global_collection_id");
            if (gid.empty()) {
                const auto suid = text(data, "suid"), slid = text(data, "slid");
                if (parse_uint64(suid) && parse_uint64(slid)) {
                    gid = std::format("collection_3_{}_{}_0", suid, slid);
                }
            }
            if (gid.empty()) {
                co_return std::unexpected("KuGou Music comments are unavailable for this playlist");
            }
        }
        put_bounded(playlist_gids_, id, gid);
        co_return gid;
    }

    Task<Result<Kugou::CommentTarget>> Kugou::resolve_comment_target(Subject subject, std::string_view id, bool for_write) {
        if (subject == Subject::album) {
            auto album_id = co_await ok(co_await resolve_album_id(id));
            co_return CommentTarget{std::string(album_comment_code), album_id, {}, {}};
        }
        if (subject == Subject::playlist) {
            auto gid = co_await ok(co_await resolve_playlist_gid(id));
            co_return CommentTarget{std::string(playlist_comment_code), gid, {}, {}};
        }
        if (subject != Subject::song) {
            co_return std::unexpected("KuGou Music comments are not supported here");
        }
        std::string hash = hash_id(std::string(id));
        if (hash.empty()) {
            co_return std::unexpected("Invalid KuGou Music song hash");
        }
        if (!for_write) {
            co_return CommentTarget{std::string(song_comment_code), {}, {}, hash};
        }
        auto mixsongid = co_await ok(co_await resolve_song_mixsongid(hash));
        const auto &prof = client.profile();
        Params query{{"dfid", client.get("dfid").empty() ? "0" : client.get("dfid")},
                     {"mid", client.get("mid")},
                     {"clienttime", std::to_string(unix_timestamp())},
                     {"uuid", "-"},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mixsongid", mixsongid},
                     {"need_show_image", "1"},
                     {"p", "1"},
                     {"pagesize", "1"},
                     {"show_classify", "0"},
                     {"show_hotword_list", "0"},
                     {"extdata", "0"},
                     {"code", std::string(song_comment_code)}};
        auto parsed =
            co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/mcomment/v1/cmtlist", query, std::string{}, prof.android_salt)))));
        std::string special_id;
        if (const auto rows = array(field(parsed, "list")); !rows.empty()) {
            special_id = text(rows.front(), "special_child_id");
        }
        if (special_id.empty()) {
            special_id = text(parsed, "childrenid");
        }
        if (special_id.empty()) {
            co_return std::unexpected("KuGou Music returned no comment thread ID for this song");
        }
        co_return CommentTarget{std::string(song_comment_code), std::move(special_id), std::move(mixsongid), std::move(hash)};
    }

    Task<Result<CommentPage>> Kugou::comments(Subject subject, std::string id, bool hot, int page, std::string) {
        auto target = co_await ok(co_await resolve_comment_target(subject, id, false));
        const auto &prof = client.profile();
        Params query{{"dfid", "0"},
                     {"mid", client.get("mid")},
                     {"clienttime", std::to_string(unix_timestamp<std::chrono::milliseconds>())},
                     {"uuid", "0"},
                     {"extdata", target.childrenid.empty() ? target.schash : target.childrenid},
                     {"appid", std::string(prof.appid)},
                     {"code", target.code},
                     {"clientver", client.edition() == Edition::lite ? std::string(prof.clientver) : std::string("11409")},
                     {"p", std::to_string(page)},
                     {"clienttoken", client.logged_in() ? client.get("token") : ""},
                     {"pagesize", "20"},
                     {"ver", "10"},
                     {"kugouid", client.logged_in() ? client.get("userid") : "0"}};
        if (!target.childrenid.empty()) {
            query["childrenid"] = target.childrenid;
        }
        if (!target.schash.empty()) {
            query["schash"] = target.schash;
        }
        auto reply = co_await ok(
            co_await client.send(request(std::string("http://m.comment.service.kugou.com/r/v1/rank/") + (hot ? "topliked" : "newest"), std::move(query), {}, prof.android_salt)));
        co_return parse_comments(reply, page, 20, false, client.get("userid"));
    }

    Task<Result<CommentPage>> Kugou::comment_replies(Subject subject, std::string id, std::string root, int page, std::string) {
        CommentTarget target;
        if (subject == Subject::song) {
            auto track = co_await ok(co_await song_detail(std::move(id)));
            if (track.mid.empty()) {
                co_return std::unexpected("KuGou Music returned no audio ID for this comment thread");
            }
            target = {std::string(song_comment_code), std::move(track.mid), {}, {}};
        } else {
            target = co_await ok(co_await resolve_comment_target(subject, id, false));
        }
        Params query{{"r", "commentsv2/getReplyWithLike"},
                     {"code", std::move(target.code)},
                     {"p", std::to_string(page)},
                     {"pagesize", "100"},
                     {"ver", "1.01"},
                     {"clientver", "8373"},
                     {"kugouid", client.logged_in() ? client.get("userid") : "0"},
                     {"need_show_image", "1"},
                     {"appid", "1001"},
                     {"childrenid", std::move(target.childrenid)},
                     {"tid", std::move(root)}};
        auto reply = co_await ok(
            co_await client.send(request("http://comment.service.kugou.com/index.php", std::move(query), {}, {}, {"User-Agent: Android712-AndroidPhone-8983-18-0-COMMENT-wifi"})));
        co_return parse_comments(reply, page, 100, true, client.get("userid"));
    }

    Task<Result<std::string>> Kugou::post_comment(Subject subject, std::string id, std::string content, std::string reply, std::string root) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto target = co_await ok(co_await resolve_comment_target(subject, id, true));
        const std::string now = std::to_string(unix_timestamp());
        const auto &mid = client.get("mid");
        const auto &prof = client.profile();
        Params query{{"code", std::move(target.code)},
                     {"childrenid", std::move(target.childrenid)},
                     {"kugouid", client.get("userid")},
                     {"ver", "6"},
                     {"clienttoken", client.get("token")},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mid", mid},
                     {"clienttime", now},
                     {"uuid", "-"},
                     {"dfid", client.get("dfid")}};
        std::vector<std::string> hdrs{"x-router: m.comment.service.kugou.com"};
        std::string body_str;
        if (reply.empty() && root.empty()) {
            Value content_data{{"content", std::move(content)}, {"images", Value::array_t{}}};
            if (!target.mixsongid.empty()) {
                content_data["album_audio_id"] = target.mixsongid;
            }
            body_str = json::write(Value{{"data", std::move(content_data)}});
            query["r"] = "commentsv3/add";
            query["key"] = client.params_key(query, now + mid + body_str);
            hdrs.emplace_back("Content-Type: application/json; charset=UTF-8");
            auto resp = co_await ok(parse_response(
                co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", query, std::move(body_str), {}, std::move(hdrs)), net::Retry::never)), true));
            auto new_id = text(first(resp, {"id", "comment_id"}));
            if (new_id.empty()) {
                new_id = text(field(resp, "data"), "id");
            }
            co_return new_id;
        }
        const bool has_root = !root.empty();
        std::string tid = has_root ? std::move(root) : reply;
        if (const size_t colon = tid.find(':'); colon != tid.npos) {
            tid = tid.substr(0, colon);
        }
        std::string pid = "0";
        int is_t = 1;
        if (has_root && !reply.empty() && reply != tid) {
            if (const size_t colon = reply.find(':'); colon != reply.npos) {
                pid = reply.substr(colon + 1);
            } else {
                pid = std::move(reply);
            }
            is_t = 0;
        }
        query["r"] = "commentsv2/reply";
        query["key"] = client.params_key(query, now + mid);
        query["content"] = std::move(content);
        query["tid"] = std::move(tid);
        query["is_t"] = std::to_string(is_t);
        query["pid"] = std::move(pid);
        auto resp = co_await ok(
            parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", query, std::string{}, {}, std::move(hdrs)), net::Retry::never)), true));
        co_return text(first(resp, {"id", "comment_id"}));
    }

    Task<Result<void>> Kugou::like_comment(Subject subject, std::string id, std::string comment, bool on) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto target = co_await ok(co_await resolve_comment_target(subject, id, subject == Subject::song));
        std::string tid, cid = std::move(comment);
        bool is_reply = false;
        if (const size_t colon = cid.find(':'); colon != cid.npos) {
            tid = cid.substr(0, colon);
            cid = cid.substr(colon + 1);
            is_reply = true;
        } else {
            tid = cid;
        }
        const std::string now = std::to_string(unix_timestamp());
        const auto &mid = client.get("mid");
        const auto &prof = client.profile();
        Params query{{"r", is_reply ? (on ? "commentsv2/addreplylike" : "commentsv2/delreplylike") : (on ? "commentsv2/addlike" : "commentsv2/dellike")},
                     {"code", std::move(target.code)},
                     {"childrenid", std::move(target.childrenid)},
                     {"cid", std::move(cid)},
                     {"tid", std::move(tid)},
                     {"kugouid", client.get("userid")},
                     {"ver", "6"},
                     {"clienttoken", client.get("token")},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mid", mid},
                     {"clienttime", now},
                     {"uuid", "-"},
                     {"dfid", client.get("dfid")}};
        query["key"] = client.params_key(query, now + mid);
        (void)co_await ok(
            parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", std::move(query), {}, {}, {"x-router: m.comment.service.kugou.com"}),
                                                            net::Retry::never)),
                           true));
        co_return Result<void>{};
    }

    Task<Result<void>> Kugou::delete_comment(Subject subject, std::string id, std::string comment) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto target = co_await ok(co_await resolve_comment_target(subject, id, true));
        std::string tid, cid = std::move(comment);
        if (const size_t colon = cid.find(':'); colon != cid.npos) {
            tid = cid.substr(0, colon);
            cid = cid.substr(colon + 1);
        } else {
            tid = cid;
        }
        const std::string now = std::to_string(unix_timestamp());
        const auto &mid = client.get("mid");
        const auto &prof = client.profile();
        Params query{{"r", "commentsv2/delcomment"},
                     {"code", std::move(target.code)},
                     {"childrenid", std::move(target.childrenid)},
                     {"cid", std::move(cid)},
                     {"tid", std::move(tid)},
                     {"kugouid", client.get("userid")},
                     {"ver", "6"},
                     {"clienttoken", client.get("token")},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mid", mid},
                     {"clienttime", now},
                     {"uuid", "-"},
                     {"dfid", client.get("dfid")}};
        query["key"] = client.params_key(query, now + mid);
        (void)co_await ok(
            parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", std::move(query), {}, {}, {"x-router: m.comment.service.kugou.com"}),
                                                            net::Retry::never)),
                           true));
        co_return Result<void>{};
    }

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
