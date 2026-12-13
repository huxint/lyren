#include "kugou/kugou.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <format>
#include <ranges>
#include <unordered_set>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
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
        constexpr std::string_view comment_code = "fc4be23b4e972707f36b8a828a93ba8a";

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
            track.paid = count(field(row, "PayType")) != 0;
            return track;
        }

        Track metadata_track(const Value &row) {
            const auto &audio = field(row, "audio_info");
            const auto &album = field(row, "album_info");
            Track track;
            track.source = Source::kugou;
            track.id = hash_id(text(audio, "hash"));
            track.mid = text(audio, "audio_id");
            track.title = text(row, "songname");
            track.artist = text(row, "author_name");
            track.album_id = text(album, "album_id");
            track.album = text(album, "album_name");
            track.cover = text(album, "sizable_cover");
            track.duration = static_cast<uint32_t>(count(field(audio, "timelength")) / 1000);
            track.paid = count(field(audio, "pay_type")) != 0;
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
                    .commentable = false};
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
                    .commentable = false};
        }

        Result<void> continue_page(Batch &batch, int offset, int limit, size_t raw_rows) {
            if (raw_rows == 0 && offset < batch.total) {
                return std::unexpected("KuGou Music returned an incomplete page");
            }
            // Page indices advance by the requested size, even when copyright filtering shortens a page.
            batch.next_offset = raw_rows && offset + limit < batch.total ? offset + limit : -1;
            return {};
        }

        Result<std::vector<std::string>> hashes_in(const Value &rows) {
            if (!rows.is_array()) {
                return std::unexpected("KuGou Music returned an incomplete song list");
            }
            std::vector<std::string> hashes;
            hashes.reserve(rows.size());
            for (const auto &row : array(rows)) {
                auto hash = hash_id(text(first(row, {"hash", "filehash", "file_hash", "hash_128"})));
                if (hash.empty()) {
                    return std::unexpected("KuGou Music returned an unavailable song in this list");
                }
                hashes.push_back(std::move(hash));
            }
            return hashes;
        }

        Result<CommentPage> parse_comments(std::string_view body, int page, int page_size, bool replies) {
            auto parsed = parse_response(body);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            const auto &rows = field(*parsed, "list");
            if (!rows.is_array()) {
                return std::unexpected("KuGou Music returned an incomplete comment list");
            }
            CommentPage result;
            result.comments.reserve(rows.size());
            for (const auto &row : array(rows)) {
                Comment comment;
                comment.id = text(row, "id");
                comment.user = text(row, "user_name");
                comment.avatar = text(row, "user_pic");
                comment.text = text(row, "content");
                comment.time = text(row, "addtime");
                comment.reply = text(row, "pcontent");
                comment.reply_user = text(row, "puser");
                comment.likes = count(field(field(row, "like"), "likenum"));
                comment.replies = count(field(row, "reply_num"));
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
                if (comment.id.empty()) {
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
            result.level = quality == "high" ? "hires" : quality == "flac" ? "lossless" : quality == "320" ? "exhigh" : "standard";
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
        capabilities.artist_intro = true;
        capabilities.library = true;
        capabilities.likes = true;
        capabilities.playlist_edit = true;
        capabilities.private_playlists = true;
        capabilities.comments = {true, false, false};
        capabilities.comment_sort = true;
        capabilities.comment_replies = true;
        capabilities.qr_login = true;
        reload_after_edit = true;
        release_categories[0] = {{"1", "Chinese"}, {"2", "Western"}, {"4", "Korea"}, {"5", "Japan"}};
        release_categories[1] = {{"1", "Chinese"}, {"2", "Western"}, {"4", "Korea"}, {"5", "Japan"}};
        features.daily.songs = [this] {
            return daily_songs();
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
        co_return parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v7/get_all_list", query, json::write(body), android_salt,
                                                                          client.headers(query, "cloudlist.service.kugou.com")))),
                                 true);
    }

    Task<Result<Account>> Kugou::account() {
        co_await ok(co_await client.ensure_account());
        (void)co_await ok(co_await playlist_page(client, 1, 1));
        co_return Account{client.get("userid"), client.get("nickname"), client.get("avatar")};
    }

    Task<void> Kugou::logout() {
        cancel_login();
        ++client.session_gen;
        liked_list_id_.clear();
        liked_session_gen_ = 0;
        for (auto name : {"userid", "token", "nickname", "avatar"}) {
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
        cancel_login();
        const auto generation = qr_gen_;
        co_await ok(co_await client.ensure_device());
        auto query = client.common();
        query.insert({{"type", "1"}, {"plat", "4"}, {"srcappid", "2919"}, {"qrcode_txt", "https://h5.kugou.com/apps/loginQRCode/html/index.html?appid=1005&"}});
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
        auto query = client.common();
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
                client.session["userid"] = std::move(uid);
                client.session["token"] = std::move(token);
                client.session["nickname"] = status.nickname;
                client.session["avatar"] = status.avatar;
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
                co_await ok(co_await client.send(request(std::move(url), signed_params, {}, android_salt, client.headers(signed_params, "complexsearch.kugou.com")))), kind, offset,
                limit);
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

    Task<Result<std::vector<Track>>> Kugou::metadata(std::span<const std::string> hashes, uint64_t album_id) {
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
            Value body{{"data", std::move(resources)},
                       {"area_code", "1"},
                       {"show_privilege", 1},
                       {"show_album_info", "1"},
                       {"is_publish", ""},
                       {"appid", 1005},
                       {"clientver", 11451},
                       {"mid", client.get("mid")},
                       {"dfid", client.get("dfid").empty() ? "-" : client.get("dfid")},
                       {"clienttime", unix_timestamp<std::chrono::milliseconds>()},
                       {"key", std::string(android_salt)},
                       {"fields", "album_info,author_name,audio_info,ori_audio_name,base,songname,classification"}};
            auto reply = co_await ok(co_await client.send(request("https://gateway.kugou.com/v3/album_audio/audio", {}, json::write(body), {},
                                                                  {"x-router: kmr.service.kugou.com", "KG-THash: 13a3164", "KG-RC: 1", "KG-Fake: 0", "KG-RF: 00869891",
                                                                   "User-Agent: Android712-AndroidPhone-11451-376-0-FeeCacheUpdate-wifi"})));
            auto songs = co_await ok(parse_metadata(reply, batch, batch.size() > 1));
            for (auto [i, song] : std::views::enumerate(songs)) {
                if (song.id.empty()) {
                    song = co_await ok(co_await song_detail(batch[i], album_id));
                }
                if (album_id > 0 && song.album_id.empty()) {
                    song.album_id = std::to_string(album_id);
                }
                result.push_back(std::move(song));
            }
        }
        co_return result;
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

    Task<Result<Stream>> Kugou::stream(Track track, Quality quality) {
        if (logged_in()) {
            co_await ok(co_await client.ensure_device());
        } else {
            client.ensure_mid();
            (void)co_await client.ensure_device();
        }
        auto query = client.common();
        if (logged_in()) {
            query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        }
        uint64_t album_id = 0;
        std::from_chars(track.album_id.data(), track.album_id.data() + track.album_id.size(), album_id);
        Value body{{"appid", 1005},
                   {"area_code", "1"},
                   {"behavior", "play"},
                   {"clientver", 20489},
                   {"need_hash_offset", 1},
                   {"relate", 1},
                   {"support_verify", 1},
                   {"resource", Value::array_t{Value{{"type", "audio"}, {"page_id", 0}, {"hash", lower_hash(track.id)}, {"album_id", album_id}}}},
                   {"qualities", Value::array_t{"128", "320", "flac", "high"}}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(
            request("https://gateway.kugou.com/v2/get_res_privilege/lite", query, json::write(body), android_salt, client.headers(query, "media.store.kugou.com"))))));
        const auto rows = array(field(parsed, "data"));
        if (rows.empty()) {
            co_return std::unexpected("This song is unavailable from KuGou Music");
        }
        const auto &resource = rows.front();
        constexpr std::array<std::string_view, 4> qualities{"128", "320", "flac", "high"};
        const size_t target = quality == Quality::hires ? 3 : quality == Quality::lossless ? 2 : quality >= Quality::higher ? 1 : 0;
        std::string hash = lower_hash(track.id);
        size_t selected = 0;
        for (const auto &file : array(field(resource, "relate_goods"))) {
            const auto name = text(file, "quality");
            const auto found = std::ranges::find(qualities, name);
            const auto rank = static_cast<size_t>(found - qualities.begin());
            if (rank <= target && rank >= selected && !hash_id(text(file, "hash")).empty()) {
                hash = lower_hash(text(file, "hash"));
                selected = rank;
            }
        }
        const auto granted = qualities[selected];
        query["clientver"] = "11430";
        query.insert({{"hash", hash},
                      {"album_id", text(resource, "album_id")},
                      {"album_audio_id", text(resource, "album_audio_id")},
                      {"quality", std::string(granted)},
                      {"area_code", "1"},
                      {"ssa_flag", "is_fromtrack"},
                      {"version", "11430"},
                      {"page_id", "151369488"},
                      {"behavior", "play"},
                      {"pid", "2"},
                      {"cmd", "26"},
                      {"pidversion", "3001"},
                      {"IsFreePart", "0"},
                      {"cdnBackup", "1"},
                      {"module", ""}});
        query["key"] = crypto::md5_hex(hash + "57ae12eb6890223e355ccfcb74edf70d" + query.at("appid") + query.at("mid") + (logged_in() ? client.get("userid") : "0"));
        std::string url = "https://gateway.kugou.com/v5/url";
        std::string_view router = "trackercdn.kugou.com";
        if (logged_in()) {
            auto auth_query = client.common();
            auth_query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}, {"module_id", "51"}});
            auto user_auth = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v1/user_verify", auth_query, {}, android_salt,
                                                                                                 client.headers(auth_query, "trackercdngz.kugou.com")))),
                                                        true));
            auto authorization = text(field(user_auth, "data"), "auth");
            if (authorization.empty()) {
                co_return std::unexpected("KuGou Music returned no streaming authorization");
            }
            auth_query.insert({{"authorization", std::move(authorization)}, {"hash", hash}, {"album_audio_id", query.at("album_audio_id")}});
            auth_query["clientver"] = "11561";
            auto track_auth = co_await ok(parse_response(co_await ok(
                co_await client.send(request("https://gateway.kugou.com/v1/authorization", auth_query, {}, android_salt, client.headers(auth_query, "trackercdngz.kugou.com"))))));
            const auto &data = field(track_auth, "data");
            const auto auth = text(data, "auth"), open_time = text(data, "open_time");
            if (auth.empty() || open_time.empty()) {
                co_return std::unexpected("KuGou Music returned incomplete song authorization");
            }
            query.erase("IsFreePart");
            query["clientver"] = "11561";
            query.insert({{"auth", auth}, {"open_time", open_time}, {"need_m", "0"}, {"ptype", "0"}, {"need_ogg", "1"}, {"mtype", "0"}, {"module_id", "51"}});
            url = "https://gateway.kugou.com/tracker/v5/url";
            router = {};
        }
        auto reply = co_await ok(co_await client.send(request(std::move(url), query, {}, android_salt, client.headers(query, router))));
        auto full = co_await ok(parse_json(reply));
        if (json::number(field(full, "status")) != 2) {
            co_return parse_stream_value(std::move(full), false, granted);
        }
        // The service uses status=2 for a denied full track. Only request a preview
        // when the service actually supplies its playable interval; this does not grant full playback.
        const auto &offset = field(full, "hash_offset").is_null() ? field(field(resource, "trans_param"), "hash_offset") : field(full, "hash_offset");
        if (json::number(field(offset, "end_ms")) <= json::number(field(offset, "start_ms"))) {
            co_return std::unexpected("This song is unavailable from KuGou Music");
        }
        for (auto name : {"auth", "open_time", "need_m", "ptype", "need_ogg", "mtype", "module_id"}) {
            query.erase(name);
        }
        query["clientver"] = "11430";
        query["hash"] = lower_hash(track.id);
        query["quality"] = "128";
        query["IsFreePart"] = "1";
        query["key"] = crypto::md5_hex(query.at("hash") + "57ae12eb6890223e355ccfcb74edf70d" + query.at("appid") + query.at("mid") + (logged_in() ? client.get("userid") : "0"));
        auto preview = co_await ok(co_await client.send(request("https://gateway.kugou.com/v5/url", query, {}, android_salt, client.headers(query, "trackercdn.kugou.com"))));
        co_return parse_stream(preview, true, "128");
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
        auto hashes = co_await ok(hashes_in(rows));
        Batch batch;
        batch.total = count(field(data, "total"));
        co_await ok(continue_page(batch, offset, limit, rows.size()));
        batch.tracks = co_await ok(co_await metadata(hashes));
        for (size_t i = 0; i < batch.tracks.size(); ++i) {
            const auto &row = array(rows)[i];
            auto &track = batch.tracks[i];
            track.media = text(row, "album_audio_id");
            if (!album_id.empty()) {
                track.album_id = album_id;
            }
            apply_artists(track, field(row, "authors"), "author_id", "author_name");
        }
        co_return batch;
    }

    Task<Result<std::vector<Kugou::PlaylistEntry>>> Kugou::account_playlist_entries(std::string_view listid) {
        co_await ok(co_await client.ensure_account());
        std::vector<PlaylistEntry> entries;
        std::unordered_set<std::string> seen_pages;
        int received = 0, total = -1;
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
                                                                                              android_salt, client.headers(query, "cloudlist.service.kugou.com")))),
                                                     true));
            const auto &data = field(parsed, "data");
            const auto &rows = first(data, {"info", "list"});
            const int current_total = count(first(data, {"count", "total"}), -1);
            if (page == 1) {
                total = current_total;
            }
            if (total != current_total) {
                co_return std::unexpected("KuGou Music playlist changed while loading; refresh it");
            }
            if (total == 0 && rows.is_null()) {
                break;
            }
            auto batch = co_await ok(hashes_in(rows));
            if (!batch.empty() && !seen_pages.insert(page_key(batch)).second) {
                co_return std::unexpected("KuGou Music playlist changed while loading; refresh it");
            }
            received += static_cast<int>(rows.size());
            if (total >= 0 && (received > total || (rows.empty() && received < total))) {
                co_return std::unexpected("KuGou Music returned an incomplete playlist");
            }
            const auto row_list = array(rows);
            for (size_t i = 0; i < batch.size(); ++i) {
                entries.push_back({std::move(batch[i]), parse_uint64(text(first(row_list[i], {"fileid", "file_id"})))});
            }
            if ((total >= 0 && received == total) || (total < 0 && rows.size() < 300)) {
                break;
            }
        }
        co_return entries;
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
            auto entries = co_await ok(co_await account_playlist_entries(listid));
            std::vector<std::string> hashes;
            hashes.reserve(entries.size());
            for (auto &entry : entries) {
                hashes.push_back(std::move(entry.hash));
            }
            co_return co_await metadata(hashes);
        }
        if (!numeric_id(card.id)) {
            co_return std::unexpected("Invalid KuGou Music playlist ID");
        }
        struct PublicRow {
            std::string media, artist, artist_id;
            std::vector<ArtistRef> artists;
        };
        std::vector<std::string> hashes;
        std::vector<PublicRow> extras;
        std::unordered_set<std::string> seen_pages;
        int total = -1;
        for (int page = 1; page <= 100; ++page) {
            Params query{{"srcappid", "2919"},   {"clientver", "20000"},         {"appid", "1058"},   {"type", "0"},
                         {"module", "playlist"}, {"page", std::to_string(page)}, {"pagesize", "100"}, {"specialid", card.id}};
            auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(
                "https://pubsongscdn.kugou.com/v2/get_other_list_file", std::move(query), {}, login_salt,
                {"Referer: https://m3ws.kugou.com/share/index.php", "dfid: -",
                 "User-Agent: Mozilla/5.0 (iPhone; CPU iPhone OS 11_0 like Mac OS X) AppleWebKit/604.1.38 (KHTML, like Gecko) Version/11.0 Mobile/15A372 Safari/604.1"})))));
            const auto &data = response_data(parsed), &rows = field(data, "info");
            auto batch = co_await ok(hashes_in(rows));
            const int current_total = count(field(data, "count"), -1);
            if (page == 1) {
                total = current_total;
            }
            if (total < 0 || total != current_total || (!batch.empty() && !seen_pages.insert(page_key(batch)).second)) {
                co_return std::unexpected("KuGou Music returned inconsistent playlist pagination");
            }
            hashes.insert(hashes.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
            extras.reserve(hashes.size());
            for (const auto &row : array(rows)) {
                Track artists;
                apply_artists(artists, field(row, "singerinfo"), "id", "name");
                extras.push_back({text(row, "mixsongid"), std::move(artists.artist), std::move(artists.artist_id), std::move(artists.artists)});
            }
            if (hashes.size() > static_cast<size_t>(total) || (rows.empty() && hashes.size() < static_cast<size_t>(total))) {
                co_return std::unexpected("KuGou Music returned an incomplete public playlist");
            }
            if (hashes.size() == static_cast<size_t>(total)) {
                break;
            }
        }
        auto songs = co_await ok(co_await metadata(hashes));
        for (size_t i = 0; i < songs.size(); ++i) {
            if (!extras[i].media.empty()) {
                songs[i].media = std::move(extras[i].media);
            }
            if (!extras[i].artist.empty()) {
                songs[i].artist = std::move(extras[i].artist);
            }
            if (!extras[i].artist_id.empty()) {
                songs[i].artist_id = std::move(extras[i].artist_id);
            }
            if (!extras[i].artists.empty()) {
                songs[i].artists = std::move(extras[i].artists);
            }
        }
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

    Task<Result<Batch>> Kugou::square(std::string category, int offset) {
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
        if (auto reply = co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/album/info", {{"albumid", album_id}}))) {
            if (auto parsed = parse_response(*reply)) {
                const auto &data = response_data(*parsed);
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
        if (result.artist.empty() && !songs.empty()) {
            result.artist = songs.front().artist;
            result.artist_id = songs.front().artist_id;
        }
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

    Task<Result<Batch>> Kugou::artist_songs(std::string id, int offset) {
        auto page = co_await ok(co_await song_page("http://mobiles.kugou.com/api/v5/singer/song", {{"singerid", id}}, offset, 100));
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
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobiles.kugou.com/api/v5/singer/info", {{"singerid", std::move(id)}})))));
        const auto raw = text(first(response_data(parsed), {"profile", "intro"}));
        co_return std::vector<std::pair<std::string, std::string>>{{"", std::string(trim(raw))}};
    }

    Task<Result<CommentPage>> Kugou::comments(Subject subject, std::string id, bool hot, int page, std::string) {
        if (subject != Subject::song) {
            co_return std::unexpected("KuGou Music comments are available for songs only");
        }
        Params query{{"dfid", "0"},
                     {"mid", client.get("mid")},
                     {"clienttime", std::to_string(unix_timestamp<std::chrono::milliseconds>())},
                     {"uuid", "0"},
                     {"extdata", id},
                     {"appid", "1005"},
                     {"code", std::string(comment_code)},
                     {"schash", id},
                     {"clientver", "11409"},
                     {"p", std::to_string(page)},
                     {"clienttoken", ""},
                     {"pagesize", "20"},
                     {"ver", "10"},
                     {"kugouid", "0"}};
        auto reply = co_await ok(
            co_await client.send(request(std::string("http://m.comment.service.kugou.com/r/v1/rank/") + (hot ? "topliked" : "newest"), std::move(query), {}, android_salt)));
        co_return parse_comments(reply, page, 20, false);
    }

    Task<Result<CommentPage>> Kugou::comment_replies(Subject subject, std::string id, std::string root, int page, std::string) {
        if (subject != Subject::song) {
            co_return std::unexpected("KuGou Music comments are available for songs only");
        }
        auto track = co_await ok(co_await song_detail(std::move(id)));
        if (track.mid.empty()) {
            co_return std::unexpected("KuGou Music returned no audio ID for this comment thread");
        }
        Params query{{"r", "commentsv2/getReplyWithLike"},
                     {"code", std::string(comment_code)},
                     {"p", std::to_string(page)},
                     {"pagesize", "100"},
                     {"ver", "1.01"},
                     {"clientver", "8373"},
                     {"kugouid", "0"},
                     {"need_show_image", "1"},
                     {"appid", "1001"},
                     {"childrenid", track.mid},
                     {"tid", std::move(root)}};
        auto reply = co_await ok(
            co_await client.send(request("http://comment.service.kugou.com/index.php", std::move(query), {}, {}, {"User-Agent: Android712-AndroidPhone-8983-18-0-COMMENT-wifi"})));
        co_return parse_comments(reply, page, 100, true);
    }

    // Returning true from visit stops after the requested row. Both reads use the same pagination checks.
    static Task<Result<bool>> visit_playlists(Client &client, auto visit) {
        co_await ok(co_await client.ensure_account());
        StringHashSet ids;
        int total = -1, version = 0;
        for (int page = 1; page <= 100; ++page) {
            auto parsed = co_await ok(co_await playlist_page(client, page, 100));
            const auto &data = field(parsed, "data"), &rows = first(data, {"info", "list"});
            const int current_total = count(first(data, {"total", "count"}), -1);
            if (page == 1) {
                total = current_total;
                version = count(field(data, "total_ver"));
            }
            if (total != current_total) {
                co_return std::unexpected("KuGou Music library changed while loading; refresh it");
            }
            const size_t received = ids.size() + rows.size();
            if (!rows.is_array() || (total >= 0 && (received > static_cast<size_t>(total) || (rows.empty() && received < static_cast<size_t>(total))))) {
                co_return std::unexpected("KuGou Music returned an incomplete account library");
            }
            for (const auto &row : array(rows)) {
                auto id = text(first(row, {"listid", "list_id"}));
                if (id.empty() || !ids.insert(id).second) {
                    co_return std::unexpected("KuGou Music returned an incomplete account library");
                }
                if (visit(row, id, version)) {
                    co_return true;
                }
            }
            if (total >= 0 ? received == static_cast<size_t>(total) : rows.size() < 100) {
                co_return false;
            }
        }
        co_return false;
    }

    Task<Result<std::pair<Card, std::vector<Card>>>> Kugou::user_playlists(std::string) {
        Card liked{.source = Source::kugou, .commentable = false};
        std::vector<Card> playlists;
        co_await ok(co_await visit_playlists(client, [&](const Value &row, const std::string &id, int) {
            const auto owner = text(row, "list_create_userid");
            Card card{.source = Source::kugou,
                      .id = "account:" + id,
                      .title = text(first(row, {"name", "listname"})),
                      .cover = text(first(row, {"pic", "img", "picurl"})),
                      .count = count(first(row, {"count", "songcount", "filecount"})),
                      .count_kind = Card::Count::songs,
                      .owned = count(field(row, "is_collect")) != 1 && (owner.empty() || owner == client.get("userid")),
                      .commentable = false};
            if (card.owned && count(field(row, "is_def")) == 2 && liked.id.empty()) {
                liked = std::move(card);
            } else {
                playlists.push_back(std::move(card));
            }
            return false;
        }));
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
            auto songs = co_await ok(co_await tracks(card));
            if (auto found = co_await visit_playlists(client,
                                                      [&](const Value &row, std::string_view row_id, int) {
                                                          if (row_id != listid) {
                                                              return false;
                                                          }
                                                          info.title = text(first(row, {"name", "listname"}));
                                                          info.cover = text(first(row, {"pic", "img", "picurl"}));
                                                          info.creator = text(first(row, {"list_create_username", "nickname"}));
                                                          info.creator_id = text(row, "list_create_userid");
                                                          info.about = std::string(trim(text(row, "intro")));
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
            info.commentable = false;
            info.collectable = false;
            info.tracks = std::move(songs);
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
                info.count = count(field(data, "songcount"), -1);
            }
        }
        info.commentable = false;
        info.collectable = false;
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

    Task<Result<Card>> Kugou::create_playlist(std::string name, bool hidden) {
        co_await ok(co_await client.ensure_account());
        auto query = client.common();
        query.insert({{"last_time", query.at("clienttime")}, {"last_area", "gztx"}, {"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"userid", client.get("userid")}, {"token", client.get("token")}, {"total_ver", 0},    {"name", name}, {"type", 0}, {"source", 1},
                   {"is_pri", hidden ? 1 : 0},       {"list_create_gid", ""},        {"from_shupinmv", 0}};
        auto parsed = co_await ok(parse_response(
            co_await ok(co_await client.send(request("https://gateway.kugou.com/cloudlist.service/v5/add_list", query, json::write(body), android_salt, client.headers(query)),
                                             net::Retry::never)),
            true));
        const auto &data = field(parsed, "data");
        auto listid = text(first(field(data, "info"), {"listid", "list_id"}));
        if (listid.empty()) {
            listid = text(first(data, {"listid", "list_id"}));
        }
        if (!parse_uint64(listid)) {
            co_return std::unexpected("KuGou Music returned no playlist ID for the new playlist");
        }
        co_return Card{.source = Source::kugou, .id = "account:" + listid, .title = std::move(name), .count_kind = Card::Count::songs, .owned = true, .commentable = false};
    }

    Task<Result<void>> Kugou::rename_playlist(std::string id, std::string name) {
        const auto listid = co_await ok(account_list_id(id));
        Value body;
        const bool found = co_await ok(co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int version) {
            if (row_id != listid) {
                return false;
            }
            body = Value{
                {"total_ver", version}, {"listid", parse_uint64(listid)}, {"type", count(field(row, "type"))}, {"sort", count(field(row, "sort"))}, {"name", std::move(name)}};
            for (auto key : {"tags", "intro"}) {
                if (const auto &v = field(row, key); !v.is_null()) {
                    body[key] = text(v);
                }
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
        co_return co_await client.write_cloud("https://gateway.kugou.com/v2/delete_list", json::write(body), true);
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
                request("https://gateway.kugou.com/cloudlist.service/v6/add_song", query, json::write(body), android_salt, client.headers(query)), net::Retry::never));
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
            auto resolved = co_await ok(co_await metadata(hashes));
            for (size_t i = 0; i < resolved.size(); ++i) {
                if (targets.contains(resolved[i].id)) {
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
            request("https://gateway.kugou.com/v4/delete_songs", query, json::write(body), android_salt, client.headers(query, "cloudlist.service.kugou.com")), net::Retry::never));
        (void)co_await ok(parse_response(reply, true));
        co_return Result<void>{};
    }

    Task<Result<std::vector<Track>>> Kugou::daily_songs() {
        if (!logged_in()) {
            co_return std::unexpected("Sign in to KuGou Music and try again");
        }
        auto query = client.common();
        query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
        Value body{{"platform", "android"}, {"userid", client.get("userid")}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/everyday_song_recommend", query, json::write(body),
                                                                                          android_salt, client.headers(query, "everydayrec.service.kugou.com")))),
                                                 true));
        auto hashes = co_await ok(hashes_in(field(field(parsed, "data"), "song_list")));
        co_return co_await metadata(hashes);
    }

} // namespace lyren::kugou
