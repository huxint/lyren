#include "kugou/kugou_internal.hpp"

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

namespace lyren::kugou {

    namespace detail {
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

        void put_bounded(StringHashMap<std::string> &map, std::string_view key, std::string value, size_t limit) {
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
    } // namespace detail

    using namespace detail;

    namespace {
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

    namespace detail {
        Task<Result<Value>> playlist_page(Client &client, int page, int page_size) {
            auto query = client.common();
            query.insert({{"plat", "1"}, {"userid", client.get("userid")}, {"token", client.get("token")}});
            Value body{{"userid", client.get("userid")}, {"token", client.get("token")}, {"total_ver", 979}, {"type", 2}, {"page", page}, {"pagesize", page_size}};
            co_return parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v7/get_all_list", query, json::write(body), client.sign_salt(),
                                                                              client.headers(query, "cloudlist.service.kugou.com")))),
                                     true);
        }

        Task<std::optional<bool>> concept_vip(Client &client) {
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
    } // namespace detail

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

} // namespace lyren::kugou
