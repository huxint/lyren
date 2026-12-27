#include "subsonic/subsonic.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <ranges>
#include <unordered_set>

#include "core/crypto.hpp"
#include "core/encoding.hpp"
#include "core/i18n.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/time.hpp"

namespace lyren::subsonic {

    namespace {
        constexpr std::string_view api_version = "1.16.1";
        constexpr std::string_view client_name = "Lyren";
        constexpr std::string_view starred_id = "starred";

        std::string strip_html(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            bool in_tag = false;
            for (char c : text) {
                if (c == '<') {
                    in_tag = true;
                } else if (c == '>') {
                    in_tag = false;
                } else if (!in_tag) {
                    out.push_back(c);
                }
            }
            return std::string(trim(out));
        }

        std::string_view quality_from_song(const json::Value &song) {
            const std::string suffix = ascii_lower(json::text(song, "suffix"));
            const int bit_depth = json::count(json::field(song, "bitDepth"));
            const int sample_rate = json::count(json::field(song, "samplingRate"));
            const int bitrate = json::count(json::field(song, "bitRate"));
            if (bit_depth > 16 || sample_rate > 48000) {
                return "hires";
            }
            if (suffix == "flac" || suffix == "wav" || suffix == "alac" || suffix == "aiff" || suffix == "wv" || suffix == "ape") {
                return "lossless";
            }
            if (bitrate >= 256) {
                return "exhigh";
            }
            if (bitrate >= 160) {
                return "higher";
            }
            return "standard";
        }

        void apply_replay_gain(Stream &stream, const json::Value &song) {
            const auto &rg = json::field(song, "replayGain");
            if (!rg.is_object()) {
                return;
            }
            double gain = 0;
            bool has_gain = false;
            for (std::string_view key : {"trackGain", "albumGain", "fallbackGain"}) {
                if (rg.contains(key)) {
                    gain = json::number(json::field(rg, key), std::numeric_limits<double>::quiet_NaN());
                    if (std::isfinite(gain)) {
                        has_gain = true;
                        break;
                    }
                }
            }
            if (has_gain) {
                stream.gain = std::clamp(static_cast<float>(gain), -30.f, 30.f);
            }
            for (std::string_view key : {"trackPeak", "albumPeak"}) {
                if (rg.contains(key)) {
                    const double peak = json::number(json::field(rg, key), 0.0);
                    if (std::isfinite(peak) && peak > 0.0 && peak <= 10.0) {
                        stream.peak = static_cast<float>(peak);
                        break;
                    }
                }
            }
        }

        std::string host_label(std::string_view url) {
            const auto scheme = url.find("://");
            if (scheme == url.npos) {
                return std::string(url);
            }
            url.remove_prefix(scheme + 3);
            return std::string(url.substr(0, url.find('/')));
        }

        Result<json::Value> parse_envelope(std::string_view body) {
            json::Value root;
            if (!json::read_lax(root, body)) {
                return std::unexpected("Subsonic server returned invalid JSON");
            }
            const auto &resp = json::field(root, "subsonic-response");
            if (!resp.is_object()) {
                return std::unexpected("Unrecognized Subsonic response");
            }
            if (json::text_view(json::field(resp, "status")) != "ok") {
                const auto &err = json::field(resp, "error");
                const int code = json::count(json::field(err, "code"));
                const auto msg = json::text(err, "message");
                if (code == 40 || code == 41 || code == 44) {
                    return std::unexpected(msg.empty() ? "Invalid Subsonic username or password" : std::format("Subsonic: {}", msg));
                }
                return std::unexpected(msg.empty() ? std::format("Subsonic request failed ({})", code) : std::format("Subsonic: {}", msg));
            }
            return resp;
        }

        std::vector<LyricLine> parse_structured_lyrics(const json::Value &list) {
            const auto entries = json::array(json::field(list, "structuredLyrics"));
            if (entries.empty()) {
                return {};
            }
            auto extract = [](const json::Value &entry) -> std::vector<LyricLine> {
                const auto lines = json::array(json::field(entry, "line"));
                if (lines.empty()) {
                    return {};
                }
                const int offset_ms = static_cast<int>(json::number(json::field(entry, "offset")));
                std::vector<LyricLine> out;
                out.reserve(lines.size());
                for (const auto &row : lines) {
                    std::string text = json::text(row, "value");
                    const bool has_start = row.contains("start");
                    const double start_s = has_start ? std::max(0.0, (json::number(json::field(row, "start")) - offset_ms) / 1000.0) : 0.0;
                    out.push_back({.time = start_s, .text = std::move(text)});
                }
                return out;
            };
            const json::Value *chosen = nullptr;
            for (const auto &entry : entries) {
                if (json::boolean(json::field(entry, "synced"))) {
                    chosen = &entry;
                    break;
                }
            }
            if (!chosen) {
                chosen = &entries.front();
            }
            auto result = extract(*chosen);
            // If another synced entry exists in a different language, attach it as translation when timestamps align.
            if (entries.size() > 1 && json::boolean(json::field(*chosen, "synced"))) {
                const auto primary_lang = json::text(*chosen, "lang");
                for (const auto &entry : entries) {
                    if (&entry == chosen || !json::boolean(json::field(entry, "synced"))) {
                        continue;
                    }
                    if (!primary_lang.empty() && json::text(entry, "lang") == primary_lang) {
                        continue;
                    }
                    auto aux = extract(entry);
                    for (auto &line : aux) {
                        line.translation = std::move(line.text);
                    }
                    merge_lyric_aux(result, aux);
                    if (has_translation(result)) {
                        break;
                    }
                }
            }
            return result;
        }
    } // namespace

    std::string normalize_base_url(std::string_view raw) {
        raw = trim(raw);
        while (raw.ends_with('/')) {
            raw.remove_suffix(1);
        }
        if (raw.ends_with("/rest")) {
            raw.remove_suffix(5);
        }
        while (raw.ends_with('/')) {
            raw.remove_suffix(1);
        }
        if (!raw.starts_with("http://") && !raw.starts_with("https://")) {
            return {};
        }
        const auto host_start = raw.find("://") + 3;
        if (host_start >= raw.size() || raw[host_start] == '/') {
            return {};
        }
        return std::string(raw);
    }

    std::optional<std::pair<std::string_view, std::string_view>> parse_cover_uri(std::string_view uri) {
        constexpr std::string_view scheme = "subsonic://";
        if (!uri.starts_with(scheme)) {
            return std::nullopt;
        }
        uri.remove_prefix(scheme.size());
        const size_t slash = uri.find('/');
        if (slash == uri.npos || slash + 1 >= uri.size()) {
            return std::nullopt;
        }
        return std::pair{uri.substr(0, slash), uri.substr(slash + 1)};
    }

    Subsonic::Subsonic(Loop &loop, net::Http &http, std::string instance)
    : loop_(loop),
      http_(http),
      instance_(std::move(instance)) {
        capabilities.search = {true, true, true, false, false};
        capabilities.square = true;
        capabilities.radio = true;
        capabilities.similar = true;
        capabilities.artist_intro = true;
        capabilities.song_credits = true;
        capabilities.library = true;
        capabilities.likes = true;
        capabilities.playlist_edit = true;
        capabilities.playlist_order = true;
        capabilities.private_playlists = true;
        capabilities.playlist_about = true;
        capabilities.playlist_privacy_edit = true;
        capabilities.collect_albums = true;
        capabilities.follow_artists = true;
        capabilities.accounts = true;
        capabilities.session_import = true;
        radio_title = "Random mix";
        reload_after_edit = true;
        release_categories[1] = {{"newest", "Newest"},     {"recent", "Recently played"}, {"frequent", "Most played"},
                                 {"highest", "Top rated"}, {"random", "Random"},          {"alphabeticalByName", "A-Z"}};
        features.reporting.start = [this](std::string id, std::string) {
            return scrobble(std::move(id), false);
        };
        features.reporting.play = [this](std::string id, std::string, int) {
            return scrobble(std::move(id), true);
        };
    }

    Subsonic::Creds Subsonic::current_creds() const {
        return {.url = normalize_base_url(lyren::get(session_data, "url")),
                .username = lyren::get(session_data, "username"),
                .password = lyren::get(session_data, "password"),
                .api_key = lyren::get(session_data, "api_key"),
                .legacy_auth = lyren::get(session_data, "legacy_auth") == "1"};
    }

    bool Subsonic::logged_in() const {
        const auto c = current_creds();
        return !c.url.empty() && (!c.api_key.empty() || (!c.username.empty() && !c.password.empty()));
    }

    Result<Subsonic::Creds> Subsonic::parse_creds(std::string_view json_text) {
        StringMap<std::string> map;
        if (!json::read_lax(map, json_text)) {
            return std::unexpected("Invalid Subsonic connection settings JSON");
        }
        Creds c{.url = normalize_base_url(lyren::get(map, "url")),
                .username = std::string(trim(lyren::get(map, "username"))),
                .password = lyren::get(map, "password"),
                .api_key = std::string(trim(lyren::get(map, "api_key"))),
                .legacy_auth = lyren::get(map, "legacy_auth") == "1" || lyren::get(map, "legacy_auth") == "true"};
        if (c.url.empty()) {
            return std::unexpected("Enter a valid http:// or https:// server URL");
        }
        if (c.api_key.empty() && (c.username.empty() || c.password.empty())) {
            return std::unexpected("Enter a username and password, or an API key");
        }
        return c;
    }

    std::string Subsonic::build_query(const Creds &creds, const Query &extra, std::string_view fixed_salt) {
        std::vector<std::pair<std::string_view, std::string>> owned;
        owned.reserve(extra.size() + 6);
        for (const auto &[k, v] : extra) {
            owned.emplace_back(k, v);
        }
        owned.emplace_back("v", std::string(api_version));
        owned.emplace_back("c", std::string(client_name));
        owned.emplace_back("f", "json");
        if (!creds.api_key.empty()) {
            owned.emplace_back("apiKey", creds.api_key);
        } else if (creds.legacy_auth) {
            owned.emplace_back("u", creds.username);
            owned.emplace_back("p", "enc:" + encoding::hex(creds.password));
        } else {
            const std::string salt = fixed_salt.empty() ? crypto::random_string(12, "0123456789abcdefghijklmnopqrstuvwxyz") : std::string(fixed_salt);
            owned.emplace_back("u", creds.username);
            owned.emplace_back("t", crypto::md5_hex(creds.password + salt));
            owned.emplace_back("s", salt);
        }
        std::vector<std::pair<std::string_view, std::string_view>> pairs;
        pairs.reserve(owned.size());
        for (const auto &[k, v] : owned) {
            pairs.emplace_back(k, v);
        }
        return encoding::query_string(pairs);
    }

    std::string Subsonic::build_url(const Creds &creds, std::string_view endpoint, const Query &extra, std::string_view fixed_salt) {
        return std::format("{}/rest/{}.view?{}", creds.url, endpoint, build_query(creds, extra, fixed_salt));
    }

    std::string Subsonic::cover_url_for(std::string_view cover_id) const {
        if (cover_id.empty()) {
            return {};
        }
        return std::format("subsonic://{}/{}", instance_, cover_id);
    }

    std::string Subsonic::resolve_cover_url(std::string_view cover_id, int px) const {
        if (cover_id.empty()) {
            return {};
        }
        const auto c = current_creds();
        if (c.url.empty() || (c.api_key.empty() && (c.username.empty() || c.password.empty()))) {
            return {};
        }
        const std::string size = px <= 150 ? "150" : px <= 240 ? "240" : "480";
        return build_url(c, "getCoverArt", {{"id", std::string(cover_id)}, {"size", size}});
    }

    Task<Result<json::Value>> Subsonic::call_with(const Creds &creds, std::string_view endpoint, Query params, net::Retry retry) {
        if (creds.url.empty()) {
            co_return std::unexpected("Connect your Subsonic server first");
        }
        const uint64_t gen = session_gen_;
        std::string qs = build_query(creds, params);
        net::Request req;
        if (qs.size() > 1500) {
            req.url = std::format("{}/rest/{}.view", creds.url, endpoint);
            req.body = std::move(qs);
            req.headers = {"Content-Type: application/x-www-form-urlencoded"};
        } else {
            req.url = std::format("{}/rest/{}.view?{}", creds.url, endpoint, qs);
        }
        auto res = co_await net::fetch_retry(loop_, http_, std::move(req), retry);
        if (gen != session_gen_) {
            co_return std::unexpected("Subsonic session changed; retry the action");
        }
        if (!res.error.empty()) {
            co_return std::unexpected("Could not connect to the Subsonic server");
        }
        if (res.status < 200 || res.status >= 300) {
            co_return std::unexpected(std::format("Subsonic server returned HTTP {}", res.status));
        }
        co_return parse_envelope(res.body);
    }

    Task<Result<json::Value>> Subsonic::call(std::string_view endpoint, Query params, net::Retry retry) {
        const auto creds = current_creds();
        if (creds.url.empty() || (creds.api_key.empty() && (creds.username.empty() || creds.password.empty()))) {
            co_return std::unexpected("Connect your Subsonic server first");
        }
        co_return co_await call_with(creds, endpoint, std::move(params), retry);
    }

    Task<Result<void>> Subsonic::initialize() {
        if (!logged_in()) {
            co_return Result<void>{};
        }
        if (auto r = co_await call("ping"); r) {
            server_type_ = json::text(*r, "type");
        }
        co_return Result<void>{};
    }

    Task<SessionCheck> Subsonic::check_session(std::string json_text) {
        SessionCheck check;
        auto parsed = parse_creds(json_text);
        if (!parsed) {
            check.signer = {SessionCheck::State::failed, parsed.error()};
            check.identity = {SessionCheck::State::skipped, {}};
            check.account = {SessionCheck::State::skipped, {}};
            co_return check;
        }
        auto ping = co_await call_with(*parsed, "ping", {}, net::Retry::never);
        if (!ping) {
            const bool auth_err = ping.error().contains("username") || ping.error().contains("password") || ping.error().contains("Subsonic:");
            if (auth_err) {
                check.signer = {SessionCheck::State::ok, host_label(parsed->url)};
                check.identity = {SessionCheck::State::skipped, {}};
                check.account = {SessionCheck::State::failed, ping.error()};
            } else {
                check.signer = {SessionCheck::State::failed, ping.error()};
                check.identity = {SessionCheck::State::skipped, {}};
                check.account = {SessionCheck::State::skipped, {}};
            }
            co_return check;
        }
        const auto type = json::text(*ping, "type");
        const auto srv_ver = json::text(*ping, "serverVersion");
        const auto api_ver = json::text(*ping, "version");
        const bool is_open = json::boolean(json::field(*ping, "openSubsonic"));
        check.signer = {SessionCheck::State::ok, host_label(parsed->url)};
        if (!type.empty()) {
            check.identity = {SessionCheck::State::ok, srv_ver.empty() ? type : std::format("{} {}", type, srv_ver)};
        } else {
            check.identity = {SessionCheck::State::ok, is_open ? std::format("OpenSubsonic {}", api_ver) : std::format("Subsonic {}", api_ver)};
        }
        check.account = {SessionCheck::State::ok, parsed->username.empty() ? "API key" : parsed->username};
        co_return check;
    }

    Task<Result<void>> Subsonic::import_session(std::string json_text) {
        auto parsed = co_await ok(parse_creds(json_text));
        auto ping = co_await ok(co_await call_with(parsed, "ping", {}, net::Retry::never));
        ++session_gen_;
        artist_names_.clear();
        server_type_ = json::text(ping, "type");
        session_data.clear();
        session_data["url"] = parsed.url;
        if (!parsed.username.empty()) {
            session_data["username"] = parsed.username;
        }
        if (!parsed.password.empty()) {
            session_data["password"] = parsed.password;
        }
        if (!parsed.api_key.empty()) {
            session_data["api_key"] = parsed.api_key;
        }
        if (parsed.legacy_auth) {
            session_data["legacy_auth"] = "1";
        }
        if (on_session) {
            on_session();
        }
        co_return Result<void>{};
    }

    Task<Result<Account>> Subsonic::account() {
        const auto c = current_creds();
        if (c.url.empty()) {
            co_return std::unexpected("Connect your Subsonic server first");
        }
        auto ping = co_await ok(co_await call("ping"));
        server_type_ = json::text(ping, "type");
        const std::string host = host_label(c.url);
        const std::string id = c.username.empty() ? "api-key" : c.username;
        const std::string name = c.username.empty() ? host : std::format("{} @ {}", c.username, host);
        co_return Account{.id = id, .name = name};
    }

    Task<void> Subsonic::logout() {
        ++session_gen_;
        artist_names_.clear();
        server_type_.clear();
        // Keep the server URL and username so reconnecting only requires credentials, or clear all secrets.
        session_data.erase("password");
        session_data.erase("api_key");
        if (on_session) {
            on_session();
        }
        co_return;
    }

    Track Subsonic::parse_song(const json::Value &row) const {
        Track t{.id = json::text(row, "id"),
                .title = json::text(row, "title"),
                .album = json::text(row, "album"),
                .album_id = json::text(row, "albumId"),
                .cover = cover_url_for(json::text(row, "coverArt")),
                .duration = static_cast<uint32_t>(std::max(0, json::count(json::field(row, "duration")))),
                .source = Source::subsonic,
                .instance = instance_};
        const auto artists = json::array(json::field(row, "artists"));
        if (!artists.empty()) {
            set_track_artists(
                t, artists,
                [](const json::Value &a) {
                    return json::text(a, "id");
                },
                [](const json::Value &a) {
                    return json::text_view(json::field(a, "name"));
                });
        }
        if (t.artist.empty()) {
            t.artist = json::text(row, "artist");
            t.artist_id = json::text(row, "artistId");
        }
        return t;
    }

    Card Subsonic::parse_album_card(const json::Value &row) const {
        return {.kind = CardKind::album,
                .source = Source::subsonic,
                .instance = instance_,
                .id = json::text(row, "id"),
                .title = json::text(json::first(row, {"name", "title"})),
                .subtitle = json::text(row, "artist"),
                .cover = cover_url_for(json::text(row, "coverArt")),
                .count = json::count(json::field(row, "songCount")),
                .count_kind = Card::Count::songs,
                .commentable = false};
    }

    Card Subsonic::parse_artist_card(const json::Value &row) const {
        return {.kind = CardKind::artist,
                .source = Source::subsonic,
                .instance = instance_,
                .id = json::text(row, "id"),
                .title = json::text(row, "name"),
                .cover = cover_url_for(json::text(row, "coverArt")),
                .count = json::count(json::field(row, "albumCount")),
                .count_kind = Card::Count::albums,
                .commentable = false};
    }

    Card Subsonic::parse_playlist_card(const json::Value &row) const {
        const auto owner = json::text(row, "owner");
        const auto self_user = lyren::get(session_data, "username");
        const bool owned = owner.empty() || self_user.empty() || std::ranges::equal(owner, self_user, {}, ascii_fold, ascii_fold);
        std::optional<bool> hidden;
        if (row.contains("public")) {
            hidden = !json::boolean(json::field(row, "public"));
        }
        return {.kind = CardKind::playlist,
                .source = Source::subsonic,
                .instance = instance_,
                .id = json::text(row, "id"),
                .title = json::text(row, "name"),
                .subtitle = owner,
                .cover = cover_url_for(json::text(row, "coverArt")),
                .count = json::count(json::field(row, "songCount")),
                .count_kind = Card::Count::songs,
                .owned = owned,
                .commentable = false,
                .collectable = false,
                .hidden = hidden};
    }

    Card Subsonic::starred_card(int count, std::string cover) const {
        return {.kind = CardKind::playlist,
                .source = Source::subsonic,
                .instance = instance_,
                .id = std::string(starred_id),
                .title = std::string(lyren::tr("Liked songs")),
                .cover = std::move(cover),
                .count = count,
                .count_kind = count > 0 ? Card::Count::songs : Card::Count::none,
                .owned = false,
                .commentable = false,
                .collectable = false};
    }

    Task<Result<Batch>> Subsonic::search(std::string query, SearchKind kind, int offset, int limit) {
        if (kind != SearchKind::tracks && kind != SearchKind::albums && kind != SearchKind::artists) {
            co_return std::unexpected("Unsupported search category");
        }
        const int count = std::clamp(limit, 1, 100);
        Query q{{"query", std::move(query)},
                {"songCount", kind == SearchKind::tracks ? std::to_string(count) : "0"},
                {"songOffset", kind == SearchKind::tracks ? std::to_string(offset) : "0"},
                {"albumCount", kind == SearchKind::albums ? std::to_string(count) : "0"},
                {"albumOffset", kind == SearchKind::albums ? std::to_string(offset) : "0"},
                {"artistCount", kind == SearchKind::artists ? std::to_string(count) : "0"},
                {"artistOffset", kind == SearchKind::artists ? std::to_string(offset) : "0"}};
        auto resp = co_await ok(co_await call("search3", std::move(q)));
        const auto &sr = json::field(resp, "searchResult3");
        Batch batch;
        size_t got = 0;
        if (kind == SearchKind::tracks) {
            const auto rows = json::array(json::field(sr, "song"));
            batch.tracks.reserve(rows.size());
            for (const auto &row : rows) {
                auto t = parse_song(row);
                if (!t.id.empty()) {
                    batch.tracks.push_back(std::move(t));
                }
            }
            got = rows.size();
        } else if (kind == SearchKind::albums) {
            const auto rows = json::array(json::field(sr, "album"));
            batch.cards.reserve(rows.size());
            for (const auto &row : rows) {
                auto c = parse_album_card(row);
                if (!c.id.empty()) {
                    batch.cards.push_back(std::move(c));
                }
            }
            got = rows.size();
        } else {
            const auto rows = json::array(json::field(sr, "artist"));
            batch.cards.reserve(rows.size());
            for (const auto &row : rows) {
                auto c = parse_artist_card(row);
                if (!c.id.empty()) {
                    batch.cards.push_back(std::move(c));
                }
            }
            got = rows.size();
        }
        batch.next_offset = got == static_cast<size_t>(count) ? offset + count : -1;
        batch.total = offset + static_cast<int>(got) + (batch.next_offset >= 0 ? count : 0);
        co_return batch;
    }

    Task<Result<Track>> Subsonic::track_detail(std::string id) {
        auto resp = co_await ok(co_await call("getSong", {{"id", std::move(id)}}));
        auto t = parse_song(json::field(resp, "song"));
        if (t.id.empty()) {
            co_return std::unexpected("Subsonic server returned no song details");
        }
        co_return t;
    }

    Task<Result<SongCredits>> Subsonic::song_credits(Track track) {
        auto resp = co_await ok(co_await call("getSong", {{"id", std::move(track.id)}}));
        const auto &song = json::field(resp, "song");
        SongCredits out;
        auto push = [&](std::string_view role, std::string value) {
            if (!value.empty()) {
                out.entries.emplace_back(std::string(role), std::move(value));
            }
        };
        for (const auto &c : json::array(json::field(song, "contributors"))) {
            const auto raw_role = json::text(c, "role");
            const auto role = normalize_credit_role(raw_role);
            const auto name = json::text(json::field(c, "artist"), "name");
            if (!role.empty() && !name.empty()) {
                push(role, name);
            }
        }
        push("Genre", json::text(song, "genre"));
        if (const int y = json::count(json::field(song, "year")); y > 0) {
            push("Year", std::to_string(y));
        }
        std::string labels;
        const auto &raw_labels = json::field(song, "recordLabels");
        for (const auto &item : json::array(raw_labels)) {
            auto name = json::text(item, "name");
            if (name.empty()) {
                name = json::text(item);
            }
            if (!name.empty()) {
                if (!labels.empty()) {
                    labels += " / ";
                }
                labels += name;
            }
        }
        if (labels.empty()) {
            labels = json::text(raw_labels);
        }
        push("Label", std::move(labels));
        if (const int bpm = json::count(json::field(song, "bpm")); bpm > 0) {
            push("BPM", std::to_string(bpm));
        }
        co_return out;
    }

    Task<Result<Stream>> Subsonic::stream(Track track, Quality quality) {
        if (!logged_in()) {
            co_return std::unexpected("Connect your Subsonic server first");
        }
        const uint64_t gen = session_gen_;
        const auto creds = current_creds();
        Stream out;
        Query q{{"id", track.id}};
        int max_kbps = 0;
        if (quality == Quality::standard) {
            max_kbps = 128;
        } else if (quality == Quality::higher) {
            max_kbps = 192;
        } else if (quality == Quality::exhigh) {
            max_kbps = 320;
        }
        std::string granted_level = quality >= Quality::hires      ? "hires"
                                    : quality == Quality::lossless ? "lossless"
                                    : quality == Quality::exhigh   ? "exhigh"
                                    : quality == Quality::higher   ? "higher"
                                                                   : "standard";
        bool transcode = max_kbps > 0;
        if (auto info = co_await call("getSong", {{"id", track.id}})) {
            const auto &song = json::field(*info, "song");
            apply_replay_gain(out, song);
            const auto native = quality_from_song(song);
            const int src_br = json::count(json::field(song, "bitRate"));
            const auto native_q = parse_quality_level(native);
            out.available_qualities = quality_bit(Quality::standard) | (((native_q && *native_q >= Quality::higher) || src_br > 128) ? quality_bit(Quality::higher) : 0) |
                                      (((native_q && *native_q >= Quality::exhigh) || src_br > 192) ? quality_bit(Quality::exhigh) : 0) |
                                      (native_q == Quality::lossless ? quality_bit(Quality::lossless)
                                       : native_q == Quality::hires  ? quality_bit(Quality::hires)
                                                                     : 0);
            // Skip transcoding when requesting original quality or when the source file is already at/below the target bitrate.
            if (!transcode || (native != "lossless" && native != "hires" && src_br > 0 && src_br <= max_kbps)) {
                transcode = false;
                granted_level = std::string(native);
                out.format = ascii_lower(json::text(song, "suffix"));
                out.bitrate = src_br;
                out.sample_rate = json::count(json::field(song, "samplingRate"));
                out.bit_depth = json::count(json::field(song, "bitDepth"));
            }
        }
        if (gen != session_gen_) {
            co_return std::unexpected("Subsonic session changed; retry the action");
        }
        if (transcode) {
            q.emplace_back("maxBitRate", std::to_string(max_kbps));
            q.emplace_back("format", "mp3");
            out.format = "mp3";
            out.bitrate = max_kbps;
        }
        out.url = build_url(creds, "stream", q);
        out.level = std::move(granted_level);
        co_return out;
    }

    Task<Result<std::vector<LyricLine>>> Subsonic::lyrics(Track track) {
        if (auto resp = co_await call("getLyricsBySongId", {{"id", track.id}})) {
            auto lines = parse_structured_lyrics(json::field(*resp, "lyricsList"));
            if (!lines.empty()) {
                co_return lines;
            }
        }
        if (!track.title.empty()) {
            Query q{{"title", track.title}};
            if (!track.artist.empty()) {
                q.emplace_back("artist", track.artist);
            }
            if (auto resp = co_await call("getLyrics", std::move(q))) {
                const auto text = json::text(json::field(*resp, "lyrics"), "value");
                if (!text.empty()) {
                    auto parsed = lyren::parse_lyrics(text);
                    if (!parsed.empty()) {
                        co_return parsed;
                    }
                    // Plain unsynced lyrics fallback: split line by line at time 0.
                    std::vector<LyricLine> plain;
                    for (size_t pos = 0; pos < text.size();) {
                        const size_t nl = text.find('\n', pos);
                        std::string_view line = trim(text.substr(pos, nl == text.npos ? text.npos : nl - pos));
                        if (!line.empty()) {
                            plain.push_back({.time = 0.0, .text = std::string(line)});
                        }
                        if (nl == text.npos) {
                            break;
                        }
                        pos = nl + 1;
                    }
                    co_return plain;
                }
            }
        }
        co_return std::vector<LyricLine>{};
    }

    Task<Result<std::vector<Track>>> Subsonic::tracks(Card card) {
        if (card.kind == CardKind::album) {
            auto info = co_await ok(co_await album(std::move(card.id)));
            co_return std::move(info.tracks);
        }
        if (card.kind == CardKind::artist) {
            auto page = co_await ok(co_await artist_songs(std::move(card.id), 0));
            co_return std::move(page.tracks);
        }
        if (card.id == starred_id) {
            auto resp = co_await ok(co_await call("getStarred2"));
            const auto rows = json::array(json::field(json::field(resp, "starred2"), "song"));
            std::vector<Track> out;
            out.reserve(rows.size());
            for (const auto &row : rows) {
                auto t = parse_song(row);
                if (!t.id.empty()) {
                    out.push_back(std::move(t));
                }
            }
            co_return out;
        }
        auto info = co_await ok(co_await playlist(std::move(card)));
        co_return std::move(info.tracks);
    }

    Task<Result<PlaylistInfo>> Subsonic::playlist(Card card) {
        if (card.id == starred_id) {
            auto songs = co_await ok(co_await tracks(card));
            std::string cover(first_track_cover(songs));
            co_return PlaylistInfo{.title = std::string(lyren::tr("Liked songs")),
                                   .cover = std::move(cover),
                                   .count = static_cast<int>(songs.size()),
                                   .commentable = false,
                                   .collectable = false,
                                   .tracks = std::move(songs)};
        }
        auto resp = co_await ok(co_await call("getPlaylist", {{"id", card.id}}));
        const auto &pl = json::field(resp, "playlist");
        PlaylistInfo info{.title = json::text(pl, "name"),
                          .cover = cover_url_for(json::text(pl, "coverArt")),
                          .creator = json::text(pl, "owner"),
                          .about = json::text(pl, "comment"),
                          .count = json::count(json::field(pl, "songCount"), -1),
                          .commentable = false,
                          .collectable = false,
                          .hidden = pl.contains("public") ? std::optional<bool>(!json::boolean(json::field(pl, "public"))) : std::nullopt};
        const auto rows = json::array(json::field(pl, "entry"));
        info.tracks.reserve(rows.size());
        for (const auto &row : rows) {
            auto t = parse_song(row);
            if (!t.id.empty()) {
                info.tracks.push_back(std::move(t));
            }
        }
        if (info.cover.empty()) {
            info.cover = std::string(first_track_cover(info.tracks));
        }
        if (info.count < 0) {
            info.count = static_cast<int>(info.tracks.size());
        }
        co_return info;
    }

    Task<Result<std::vector<Card>>> Subsonic::recommended_playlists() {
        std::vector<Task<Result<json::Value>>> tasks;
        tasks.reserve(3);
        tasks.push_back(call("getAlbumList2", {{"type", "recent"}, {"size", "12"}}));
        tasks.push_back(call("getAlbumList2", {{"type", "frequent"}, {"size", "12"}}));
        tasks.push_back(call("getPlaylists"));
        auto replies = co_await when_all(std::move(tasks));
        std::vector<Card> out;
        StringHashSet seen;
        auto push_card = [&](Card c) {
            if (!c.id.empty() && seen.insert(key(c)).second) {
                out.push_back(std::move(c));
            }
        };
        if (replies[2]) {
            for (const auto &row : json::array(json::field(json::field(*replies[2], "playlists"), "playlist"))) {
                push_card(parse_playlist_card(row));
            }
        }
        for (size_t i : {0uz, 1uz}) {
            if (!replies[i]) {
                continue;
            }
            for (const auto &row : json::array(json::field(json::field(*replies[i], "albumList2"), "album"))) {
                push_card(parse_album_card(row));
            }
        }
        if (out.empty()) {
            if (auto newest = co_await call("getAlbumList2", {{"type", "newest"}, {"size", "24"}})) {
                for (const auto &row : json::array(json::field(json::field(*newest, "albumList2"), "album"))) {
                    push_card(parse_album_card(row));
                }
            } else if (!replies[0]) {
                co_return std::unexpected(replies[0].error());
            }
        }
        co_return out;
    }

    Task<Result<std::vector<Track>>> Subsonic::fm(std::string_view) {
        auto resp = co_await ok(co_await call("getRandomSongs", {{"size", "20"}}));
        const auto rows = json::array(json::field(json::field(resp, "randomSongs"), "song"));
        std::vector<Track> out;
        out.reserve(rows.size());
        for (const auto &row : rows) {
            auto t = parse_song(row);
            if (!t.id.empty()) {
                out.push_back(std::move(t));
            }
        }
        co_return out;
    }

    Task<Result<Batch>> Subsonic::new_albums(std::string area, int offset) {
        const std::string type = area.empty() ? "newest" : std::move(area);
        constexpr int size = 30;
        auto resp = co_await ok(co_await call("getAlbumList2", {{"type", type}, {"size", std::to_string(size)}, {"offset", std::to_string(offset)}}));
        const auto rows = json::array(json::field(json::field(resp, "albumList2"), "album"));
        Batch batch;
        batch.cards.reserve(rows.size());
        for (const auto &row : rows) {
            auto c = parse_album_card(row);
            if (!c.id.empty()) {
                batch.cards.push_back(std::move(c));
            }
        }
        batch.next_offset = rows.size() == size && type != "random" ? offset + size : -1;
        batch.total = offset + static_cast<int>(rows.size()) + (batch.next_offset >= 0 ? size : 0);
        co_return batch;
    }

    Task<Result<Categories>> Subsonic::categories() {
        auto resp = co_await ok(co_await call("getGenres"));
        struct Row {
            std::string name;
            int count = 0;
        };
        std::vector<Row> items;
        for (const auto &g : json::array(json::field(json::field(resp, "genres"), "genre"))) {
            auto name = json::text(g, "value");
            if (name.empty()) {
                continue;
            }
            items.push_back({std::move(name), json::count(json::field(g, "songCount")) + json::count(json::field(g, "albumCount"))});
        }
        std::ranges::sort(items, [](const Row &a, const Row &b) {
            return a.count > b.count;
        });
        Categories out;
        std::vector<Category> all;
        all.reserve(items.size());
        for (const auto &item : items) {
            Category c{.id = item.name, .name = item.name};
            if (out.hot.size() < 12) {
                out.hot.push_back(c);
            }
            all.push_back(std::move(c));
        }
        if (!all.empty()) {
            out.groups.emplace_back("Genres", std::move(all));
        }
        co_return out;
    }

    Task<Result<Batch>> Subsonic::square(std::string category, int offset, bool) {
        if (category.empty()) {
            co_return co_await new_albums("newest", offset);
        }
        constexpr int size = 30;
        auto resp =
            co_await ok(co_await call("getAlbumList2", {{"type", "byGenre"}, {"genre", std::move(category)}, {"size", std::to_string(size)}, {"offset", std::to_string(offset)}}));
        const auto rows = json::array(json::field(json::field(resp, "albumList2"), "album"));
        Batch batch;
        batch.cards.reserve(rows.size());
        for (const auto &row : rows) {
            auto c = parse_album_card(row);
            if (!c.id.empty()) {
                batch.cards.push_back(std::move(c));
            }
        }
        batch.next_offset = rows.size() == size ? offset + size : -1;
        batch.total = offset + static_cast<int>(rows.size()) + (batch.next_offset >= 0 ? size : 0);
        co_return batch;
    }

    Task<Result<std::vector<Track>>> Subsonic::similar(std::string id) {
        auto resp = co_await call("getSimilarSongs2", {{"id", id}, {"count", "30"}});
        if (!resp) {
            resp = co_await call("getSimilarSongs", {{"id", std::move(id)}, {"count", "30"}});
        }
        auto ok_resp = co_await ok(std::move(resp));
        const auto &box = json::first(ok_resp, {"similarSongs2", "similarSongs"});
        const auto rows = json::array(json::field(box, "song"));
        std::vector<Track> out;
        out.reserve(rows.size());
        for (const auto &row : rows) {
            auto t = parse_song(row);
            if (!t.id.empty()) {
                out.push_back(std::move(t));
            }
        }
        co_return out;
    }

    Task<Result<AlbumInfo>> Subsonic::album(std::string id) {
        std::vector<Task<Result<json::Value>>> tasks;
        tasks.reserve(2);
        tasks.push_back(call("getAlbum", {{"id", id}}));
        tasks.push_back(call("getAlbumInfo2", {{"id", id}}));
        auto replies = co_await when_all(std::move(tasks));
        auto resp = co_await ok(std::move(replies[0]));
        const auto &a = json::field(resp, "album");
        AlbumInfo info{.id = json::text(a, "id"),
                       .title = json::text(json::first(a, {"name", "title"})),
                       .cover = cover_url_for(json::text(a, "coverArt")),
                       .artist = json::text(a, "artist"),
                       .artist_id = json::text(a, "artistId"),
                       .date = json::text(a, "year"),
                       .collected = !json::text(a, "starred").empty()};
        if (replies[1]) {
            info.about = strip_html(json::text(json::field(*replies[1], "albumInfo"), "notes"));
        }
        const auto rows = json::array(json::field(a, "song"));
        info.tracks.reserve(rows.size());
        for (const auto &row : rows) {
            auto t = parse_song(row);
            if (!t.id.empty()) {
                info.tracks.push_back(std::move(t));
            }
        }
        co_return info;
    }

    Task<Result<ArtistInfo>> Subsonic::artist(std::string id) {
        auto resp = co_await ok(co_await call("getArtist", {{"id", id}}));
        const auto &a = json::field(resp, "artist");
        std::string name = json::text(a, "name");
        if (!name.empty()) {
            if (artist_names_.size() >= 256) {
                artist_names_.clear();
            }
            artist_names_[id] = name;
        }
        const auto albums = json::array(json::field(a, "album"));
        int total_songs = 0;
        for (const auto &alb : albums) {
            total_songs += json::count(json::field(alb, "songCount"));
        }
        co_return ArtistInfo{.name = std::move(name),
                             .avatar = cover_url_for(json::text(a, "coverArt")),
                             .songs = total_songs,
                             .albums = std::max(json::count(json::field(a, "albumCount")), static_cast<int>(albums.size())),
                             .followed = !json::text(a, "starred").empty()};
    }

    Task<Result<Batch>> Subsonic::artist_songs(std::string id, int offset, bool) {
        if (offset > 0) {
            co_return Batch{.next_offset = -1};
        }
        std::string name;
        if (auto it = artist_names_.find(id); it != artist_names_.end()) {
            name = it->second;
        }
        json::Value artist_resp;
        bool have_artist = false;
        if (name.empty()) {
            artist_resp = co_await ok(co_await call("getArtist", {{"id", id}}));
            have_artist = true;
            name = json::text(json::field(artist_resp, "artist"), "name");
            if (!name.empty()) {
                artist_names_[id] = name;
            }
        }
        Batch batch;
        if (!name.empty()) {
            if (auto top = co_await call("getTopSongs", {{"artist", name}, {"count", "50"}})) {
                for (const auto &row : json::array(json::field(json::field(*top, "topSongs"), "song"))) {
                    auto t = parse_song(row);
                    if (!t.id.empty()) {
                        batch.tracks.push_back(std::move(t));
                    }
                }
            }
        }
        // Servers without Last.fm integration often return empty getTopSongs; fall back to tracks from the artist's albums.
        if (batch.tracks.empty()) {
            if (!have_artist) {
                artist_resp = co_await ok(co_await call("getArtist", {{"id", id}}));
            }
            const auto albums = json::array(json::field(json::field(artist_resp, "artist"), "album"));
            const size_t take_n = std::min<size_t>(albums.size(), 8);
            std::vector<Task<Result<json::Value>>> album_tasks;
            album_tasks.reserve(take_n);
            for (size_t i = 0; i < take_n; ++i) {
                if (auto aid = json::text(albums[i], "id"); !aid.empty()) {
                    album_tasks.push_back(call("getAlbum", {{"id", std::move(aid)}}));
                }
            }
            auto replies = co_await when_all(std::move(album_tasks));
            for (auto &reply : replies) {
                if (!reply) {
                    continue;
                }
                for (const auto &row : json::array(json::field(json::field(*reply, "album"), "song"))) {
                    auto t = parse_song(row);
                    if (!t.id.empty()) {
                        batch.tracks.push_back(std::move(t));
                    }
                }
            }
        }
        batch.total = static_cast<int>(batch.tracks.size());
        batch.next_offset = -1;
        co_return batch;
    }

    Task<Result<Batch>> Subsonic::artist_albums(std::string id, int offset) {
        if (offset > 0) {
            co_return Batch{.next_offset = -1};
        }
        auto resp = co_await ok(co_await call("getArtist", {{"id", std::move(id)}}));
        const auto rows = json::array(json::field(json::field(resp, "artist"), "album"));
        Batch batch;
        batch.cards.reserve(rows.size());
        for (const auto &row : rows) {
            auto c = parse_album_card(row);
            if (!c.id.empty()) {
                batch.cards.push_back(std::move(c));
            }
        }
        batch.total = static_cast<int>(batch.cards.size());
        batch.next_offset = -1;
        co_return batch;
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Subsonic::artist_intro(std::string id) {
        auto resp = co_await ok(co_await call("getArtistInfo2", {{"id", std::move(id)}}));
        auto bio = strip_html(json::text(json::field(resp, "artistInfo2"), "biography"));
        if (bio.empty()) {
            co_return std::vector<std::pair<std::string, std::string>>{};
        }
        co_return std::vector<std::pair<std::string, std::string>>{{"", std::move(bio)}};
    }

    Task<Result<std::pair<Card, std::vector<Card>>>> Subsonic::user_playlists(std::string) {
        std::vector<Task<Result<json::Value>>> tasks;
        tasks.reserve(2);
        tasks.push_back(call("getPlaylists"));
        tasks.push_back(call("getStarred2"));
        auto replies = co_await when_all(std::move(tasks));
        auto pl_resp = co_await ok(std::move(replies[0]));
        int starred_count = 0;
        std::string starred_cover;
        if (replies[1]) {
            const auto songs = json::array(json::field(json::field(*replies[1], "starred2"), "song"));
            starred_count = static_cast<int>(songs.size());
            for (const auto &row : songs) {
                if (auto cover = cover_url_for(json::text(row, "coverArt")); !cover.empty()) {
                    starred_cover = std::move(cover);
                    break;
                }
            }
        }
        std::vector<Card> lists;
        for (const auto &row : json::array(json::field(json::field(pl_resp, "playlists"), "playlist"))) {
            auto c = parse_playlist_card(row);
            if (!c.id.empty()) {
                lists.push_back(std::move(c));
            }
        }
        co_return std::pair{starred_card(starred_count, std::move(starred_cover)), std::move(lists)};
    }

    Task<Result<std::vector<std::string>>> Subsonic::liked_ids(std::string) {
        auto resp = co_await ok(co_await call("getStarred2"));
        const auto rows = json::array(json::field(json::field(resp, "starred2"), "song"));
        std::vector<std::string> ids;
        ids.reserve(rows.size());
        for (const auto &row : rows) {
            if (auto id = json::text(row, "id"); !id.empty()) {
                ids.push_back(std::move(id));
            }
        }
        co_return ids;
    }

    Task<Result<void>> Subsonic::like(Track track, bool on) {
        co_return (co_await call(on ? "star" : "unstar", {{"id", std::move(track.id)}}, net::Retry::never)).transform([](const auto &) {});
    }

    Task<Result<void>> Subsonic::follow(std::string artist, bool on) {
        co_return (co_await call(on ? "star" : "unstar", {{"artistId", std::move(artist)}}, net::Retry::never)).transform([](const auto &) {});
    }

    Task<Result<void>> Subsonic::collect(std::string album, bool on) {
        co_return (co_await call(on ? "star" : "unstar", {{"albumId", std::move(album)}}, net::Retry::never)).transform([](const auto &) {});
    }

    Task<Result<std::vector<Card>>> Subsonic::collected_albums() {
        auto resp = co_await ok(co_await call("getStarred2"));
        const auto rows = json::array(json::field(json::field(resp, "starred2"), "album"));
        std::vector<Card> out;
        out.reserve(rows.size());
        for (const auto &row : rows) {
            auto c = parse_album_card(row);
            if (!c.id.empty()) {
                out.push_back(std::move(c));
            }
        }
        co_return out;
    }

    Task<Result<std::vector<Card>>> Subsonic::followed_artists() {
        auto resp = co_await ok(co_await call("getStarred2"));
        const auto rows = json::array(json::field(json::field(resp, "starred2"), "artist"));
        std::vector<Card> out;
        out.reserve(rows.size());
        for (const auto &row : rows) {
            auto c = parse_artist_card(row);
            if (!c.id.empty()) {
                out.push_back(std::move(c));
            }
        }
        co_return out;
    }

    Task<Result<Card>> Subsonic::create_playlist(std::string name, bool hidden) {
        auto resp = co_await ok(co_await call("createPlaylist", {{"name", name}}, net::Retry::never));
        const auto &pl = json::field(resp, "playlist");
        Card card = parse_playlist_card(pl);
        card.owned = true;
        if (card.title.empty()) {
            card.title = std::move(name);
        }
        if (!card.id.empty() && (!card.hidden || *card.hidden != hidden)) {
            if (co_await call("updatePlaylist", {{"playlistId", card.id}, {"public", hidden ? "false" : "true"}}, net::Retry::never)) {
                card.hidden = hidden;
            }
        }
        co_return card;
    }

    Task<Result<void>> Subsonic::update_playlist(std::string id, PlaylistUpdate update) {
        Query q{{"playlistId", std::move(id)}, {"name", std::move(update.name)}};
        if (update.about) {
            q.emplace_back("comment", std::move(*update.about));
        }
        if (update.hidden) {
            q.emplace_back("public", *update.hidden ? "false" : "true");
        }
        co_return (co_await call("updatePlaylist", std::move(q), net::Retry::never)).transform([](const auto &) {});
    }

    Task<Result<void>> Subsonic::delete_playlist(std::string id) {
        co_return (co_await call("deletePlaylist", {{"id", std::move(id)}}, net::Retry::never)).transform([](const auto &) {});
    }

    Task<Result<void>> Subsonic::edit_playlist(std::string id, std::vector<Track> tracks, bool add) {
        if (tracks.empty()) {
            co_return Result<void>{};
        }
        Query q{{"playlistId", id}};
        if (add) {
            for (const auto &t : tracks) {
                if (!t.id.empty()) {
                    q.emplace_back("songIdToAdd", t.id);
                }
            }
            co_return (co_await call("updatePlaylist", std::move(q), net::Retry::never)).transform([](const auto &) {});
        }
        // Subsonic removes playlist items by 0-based index, so resolve the current playlist entries first.
        auto current = co_await ok(co_await call("getPlaylist", {{"id", id}}));
        const auto entries = json::array(json::field(json::field(current, "playlist"), "entry"));
        StringMap<int> remove_counts;
        for (const auto &t : tracks) {
            if (!t.id.empty()) {
                ++remove_counts[t.id];
            }
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto eid = json::text(entries[i], "id");
            if (auto it = remove_counts.find(eid); it != remove_counts.end() && it->second > 0) {
                q.emplace_back("songIndexToRemove", std::to_string(i));
                --it->second;
            }
        }
        if (q.size() <= 1) {
            co_return Result<void>{};
        }
        co_return (co_await call("updatePlaylist", std::move(q), net::Retry::never)).transform([](const auto &) {});
    }

    Task<Result<void>> Subsonic::reorder_playlist(std::string id, std::vector<Track> tracks) {
        Query q{{"playlistId", std::move(id)}};
        q.reserve(tracks.size() + 1);
        for (const auto &t : tracks) {
            if (!t.id.empty()) {
                q.emplace_back("songId", t.id);
            }
        }
        co_return (co_await call("createPlaylist", std::move(q), net::Retry::never)).transform([](const auto &) {});
    }

    Task<void> Subsonic::scrobble(std::string id, bool submission) {
        if (!logged_in() || id.empty()) {
            co_return;
        }
        Query q{{"id", std::move(id)}, {"submission", submission ? "true" : "false"}};
        if (submission) {
            q.emplace_back("time", std::to_string(unix_timestamp<std::chrono::milliseconds>()));
        }
        (void)co_await call("scrobble", std::move(q), net::Retry::never);
    }

} // namespace lyren::subsonic
