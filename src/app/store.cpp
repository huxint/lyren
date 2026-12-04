#include "app/store.hpp"

#include <glaze/glaze.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>
#include <inplace_vector>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

#include "core/log.hpp"
#include "core/string_map.hpp"
#include "core/time.hpp"
#include "core/utf8.hpp"

namespace lyren {

    namespace {
        struct Stmt {
            sqlite3_stmt *s = nullptr;

            Stmt() = default;
            Stmt(sqlite3 *db, const char *sql) {
                if (db && sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK) {
                    log::warn("sqlite prepare failed: {}", sqlite3_errmsg(db));
                    s = nullptr;
                }
            }
            ~Stmt() {
                if (s) {
                    sqlite3_finalize(s);
                }
            }
            Stmt(const Stmt &) = delete;
            Stmt &operator=(const Stmt &) = delete;

            explicit operator bool() const {
                return s != nullptr;
            }
            void bind(int idx, std::string_view v) {
                sqlite3_bind_text(s, idx, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
            }
            void bind(int idx, int64_t v) {
                sqlite3_bind_int64(s, idx, v);
            }
            void bind(int idx, int v) {
                sqlite3_bind_int(s, idx, v);
            }
            bool step_row() {
                return sqlite3_step(s) == SQLITE_ROW;
            }
            bool step_done() {
                const int rc = sqlite3_step(s);
                return rc == SQLITE_DONE || rc == SQLITE_ROW;
            }
            void reset() {
                sqlite3_reset(s);
                sqlite3_clear_bindings(s);
            }
            std::string_view text_view(int col) const {
                const auto *p = reinterpret_cast<const char *>(sqlite3_column_text(s, col));
                const int n = sqlite3_column_bytes(s, col);
                return p ? std::string_view(p, static_cast<size_t>(n)) : std::string_view{};
            }
            std::string text(int col) const {
                return std::string(text_view(col));
            }
            int64_t i64(int col) const {
                return sqlite3_column_int64(s, col);
            }
            int i32(int col) const {
                return sqlite3_column_int(s, col);
            }
        };

        int64_t unix_now(int64_t override_now) {
            return override_now > 0 ? override_now : unix_timestamp();
        }

        std::string encode_track(const Track &t) {
            std::string json;
            static_cast<void>(glz::write_json(t, json));
            return json;
        }

        std::optional<Track> decode_track(std::string_view json) {
            Track t;
            if (glz::read<glz::opts{.error_on_unknown_keys = false}>(t, json)) {
                return std::nullopt;
            }
            if (!valid_source(t.source)) {
                return std::nullopt;
            }
            return t;
        }

        // Splits joined artist names ("Artist A / Artist B") into individual names for artist distribution stats.
        std::inplace_vector<std::string_view, 8> split_artists(std::string_view raw) {
            std::inplace_vector<std::string_view, 8> out;
            size_t pos = 0;
            while (pos < raw.size() && out.size() < out.capacity()) {
                const size_t sep = raw.find(" / ", pos);
                std::string_view part = trim(sep == raw.npos ? raw.substr(pos) : raw.substr(pos, sep - pos));
                if (!part.empty() && !std::ranges::contains(out, part)) {
                    out.push_back(part);
                }
                if (sep == raw.npos) {
                    break;
                }
                pos = sep + 3;
            }
            if (out.empty()) {
                if (const auto t = trim(raw); !t.empty()) {
                    out.push_back(t);
                }
            }
            return out;
        }
    } // namespace

    Store::Store(std::filesystem::path path) {
        const std::string target = path.string();
        if (target != ":memory:" && path.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
        if (sqlite3_open_v2(target.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
            log::warn("sqlite open {}: {}", target, db_ ? sqlite3_errmsg(db_) : "out of memory");
            if (db_) {
                sqlite3_close(db_);
                db_ = nullptr;
            }
            return;
        }
        sqlite3_busy_timeout(db_, 3000);
        exec("PRAGMA journal_mode=WAL;");
        exec("PRAGMA synchronous=NORMAL;");
        exec("PRAGMA foreign_keys=ON;");
        exec("PRAGMA temp_store=MEMORY;");
        migrate();
    }

    Store::~Store() {
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    bool Store::exec(const char *sql) const {
        if (!db_) {
            return false;
        }
        char *err = nullptr;
        if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
            log::warn("sqlite exec: {}", err ? err : "unknown error");
            sqlite3_free(err);
            return false;
        }
        return true;
    }

    void Store::migrate() {
        int version = 0;
        if (Stmt st(db_, "PRAGMA user_version;"); st && st.step_row()) {
            version = st.i32(0);
        }
        if (version >= 1) {
            return;
        }
        exec("BEGIN IMMEDIATE;");
        const bool ok = exec(R"SQL(
            CREATE TABLE IF NOT EXISTS kv (
                key TEXT PRIMARY KEY,
                value TEXT NOT NULL,
                updated_at INTEGER NOT NULL
            );
            CREATE TABLE IF NOT EXISTS search_history (
                query TEXT PRIMARY KEY,
                count INTEGER NOT NULL DEFAULT 1,
                last_used INTEGER NOT NULL
            );
            CREATE INDEX IF NOT EXISTS idx_search_history_recent ON search_history(last_used DESC);

            CREATE TABLE IF NOT EXISTS listen_events (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                title TEXT NOT NULL,
                artist TEXT NOT NULL,
                album TEXT NOT NULL,
                artist_id TEXT NOT NULL,
                album_id TEXT NOT NULL,
                cover TEXT NOT NULL,
                duration INTEGER NOT NULL,
                seconds INTEGER NOT NULL,
                ended INTEGER NOT NULL,
                played_at INTEGER NOT NULL,
                track_json TEXT NOT NULL
            );
            CREATE INDEX IF NOT EXISTS idx_listen_events_time ON listen_events(played_at DESC);
            CREATE INDEX IF NOT EXISTS idx_listen_events_track ON listen_events(source_id, track_id);

            CREATE TABLE IF NOT EXISTS pinned_tracks (
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                cache_key TEXT NOT NULL DEFAULT '',
                cache_hash TEXT NOT NULL DEFAULT '',
                manual INTEGER NOT NULL DEFAULT 0,
                pinned_at INTEGER NOT NULL,
                track_json TEXT NOT NULL,
                PRIMARY KEY (source_id, track_id)
            );
            CREATE TABLE IF NOT EXISTS pinned_lists (
                source_id TEXT NOT NULL,
                kind INTEGER NOT NULL,
                list_id TEXT NOT NULL,
                title TEXT NOT NULL,
                pinned_at INTEGER NOT NULL,
                PRIMARY KEY (source_id, kind, list_id)
            );
            CREATE TABLE IF NOT EXISTS pinned_list_tracks (
                list_source_id TEXT NOT NULL,
                list_kind INTEGER NOT NULL,
                list_id TEXT NOT NULL,
                track_source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                PRIMARY KEY (list_source_id, list_kind, list_id, track_source_id, track_id),
                FOREIGN KEY (list_source_id, list_kind, list_id)
                    REFERENCES pinned_lists(source_id, kind, list_id) ON DELETE CASCADE
            );
            CREATE INDEX IF NOT EXISTS idx_pinned_list_tracks_track ON pinned_list_tracks(track_source_id, track_id);

            CREATE TABLE IF NOT EXISTS local_playlists (
                id TEXT PRIMARY KEY,
                name TEXT NOT NULL,
                cover TEXT NOT NULL DEFAULT '',
                created_at INTEGER NOT NULL,
                updated_at INTEGER NOT NULL
            );
            CREATE TABLE IF NOT EXISTS local_playlist_tracks (
                playlist_id TEXT NOT NULL,
                position INTEGER NOT NULL,
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                track_json TEXT NOT NULL,
                PRIMARY KEY (playlist_id, position),
                FOREIGN KEY (playlist_id) REFERENCES local_playlists(id) ON DELETE CASCADE
            );
            CREATE INDEX IF NOT EXISTS idx_local_playlist_tracks_pl ON local_playlist_tracks(playlist_id, position);
            CREATE TABLE IF NOT EXISTS local_tracks (
                path TEXT PRIMARY KEY,
                mtime INTEGER NOT NULL,
                size INTEGER NOT NULL,
                track_json TEXT NOT NULL
            );
            PRAGMA user_version = 1;
        )SQL");
        exec(ok ? "COMMIT;" : "ROLLBACK;");
    }

    std::optional<std::string> Store::get_kv(std::string_view key) const {
        Stmt st(db_, "SELECT value FROM kv WHERE key = ?1;");
        if (!st) {
            return std::nullopt;
        }
        st.bind(1, key);
        if (!st.step_row()) {
            return std::nullopt;
        }
        return st.text(0);
    }

    void Store::set_kv(std::string_view key, std::string_view value) {
        Stmt st(db_, "INSERT INTO kv(key, value, updated_at) VALUES(?1, ?2, ?3) "
                     "ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at;");
        if (!st) {
            return;
        }
        st.bind(1, key);
        st.bind(2, value);
        st.bind(3, unix_timestamp());
        st.step_done();
    }

    void Store::remove_kv(std::string_view key) {
        Stmt st(db_, "DELETE FROM kv WHERE key = ?1;");
        if (!st) {
            return;
        }
        st.bind(1, key);
        st.step_done();
    }

    void Store::record_search(std::string_view raw, int64_t now) {
        const std::string_view q = trim(raw);
        if (q.empty() || !db_) {
            return;
        }
        int64_t ts = now;
        if (ts <= 0) {
            ts = unix_timestamp<std::chrono::milliseconds>();
            if (ts <= last_search_ts_) {
                ts = last_search_ts_ + 1;
            }
        }
        last_search_ts_ = std::max(last_search_ts_, ts);
        exec("BEGIN IMMEDIATE;");
        Stmt up(db_, "INSERT INTO search_history(query, count, last_used) VALUES(?1, 1, ?2) "
                     "ON CONFLICT(query) DO UPDATE SET count = count + 1, last_used = MAX(last_used, excluded.last_used);");
        if (!up) {
            exec("ROLLBACK;");
            return;
        }
        up.bind(1, q);
        up.bind(2, ts);
        if (up.step_done()) {
            exec("DELETE FROM search_history WHERE query NOT IN "
                 "(SELECT query FROM search_history ORDER BY last_used DESC LIMIT 100);");
            exec("COMMIT;");
            search_cache_.reset();
            ++search_serial_;
        } else {
            exec("ROLLBACK;");
        }
    }

    std::vector<Store::SearchEntry> Store::search_history(std::string_view prefix, int limit) const {
        std::vector<SearchEntry> out;
        if (!db_ || limit <= 0) {
            return out;
        }
        if (!search_cache_) {
            std::vector<SearchEntry> cached;
            Stmt st(db_, "SELECT query, count, last_used FROM search_history ORDER BY last_used DESC LIMIT 100;");
            if (st) {
                while (st.step_row()) {
                    cached.push_back({st.text(0), st.i32(1), st.i64(2)});
                }
            }
            search_cache_ = std::move(cached);
        }
        const auto &all = *search_cache_;
        const std::string_view p = trim(prefix);
        const size_t cap = static_cast<size_t>(limit);
        out.reserve(std::min(cap, all.size()));
        if (p.empty()) {
            const size_t n = std::min(cap, all.size());
            out.assign(all.begin(), all.begin() + static_cast<ptrdiff_t>(n));
            return out;
        }
        // Prefix matches first, then substring matches, preserving most-recent-first order.
        for (const auto &entry : all) {
            if (out.size() >= cap) {
                return out;
            }
            if (std::ranges::starts_with(entry.query, p, {}, ascii_fold, ascii_fold)) {
                out.push_back(entry);
            }
        }
        for (const auto &entry : all) {
            if (out.size() >= cap) {
                break;
            }
            if (!std::ranges::starts_with(entry.query, p, {}, ascii_fold, ascii_fold) && contains_ci(entry.query, p)) {
                out.push_back(entry);
            }
        }
        return out;
    }

    void Store::remove_search(std::string_view query) {
        Stmt st(db_, "DELETE FROM search_history WHERE query = ?1;");
        if (!st) {
            return;
        }
        st.bind(1, query);
        if (st.step_done()) {
            search_cache_.reset();
            ++search_serial_;
        }
    }

    void Store::clear_search_history() {
        if (exec("DELETE FROM search_history;")) {
            search_cache_.reset();
            ++search_serial_;
        }
    }

    void Store::record_listen(const Track &track, int seconds, bool ended, int64_t played_at) {
        if (!db_ || track.id.empty() || seconds <= 0) {
            return;
        }
        Stmt st(db_, "INSERT INTO listen_events(source_id, track_id, title, artist, album, artist_id, album_id, cover, duration, seconds, ended, played_at, track_json) "
                     "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13);");
        if (!st) {
            return;
        }
        st.bind(1, source_id(track.source, track.instance));
        st.bind(2, track.id);
        st.bind(3, track.title);
        st.bind(4, track.artist);
        st.bind(5, track.album);
        st.bind(6, track.artist_id);
        st.bind(7, track.album_id);
        st.bind(8, track.cover);
        st.bind(9, static_cast<int64_t>(track.duration));
        st.bind(10, seconds);
        st.bind(11, ended ? 1 : 0);
        st.bind(12, unix_now(played_at));
        st.bind(13, encode_track(track));
        if (st.step_done()) {
            ++stats_serial_;
        }
    }

    Store::ListeningStats Store::listening_stats(StatsRange range, int64_t now) const {
        ListeningStats out;
        if (!db_) {
            return out;
        }
        const int64_t ts = unix_now(now);
        const auto window = std::chrono::days(range == StatsRange::week ? 7 : 30);
        const int64_t since = range == StatsRange::all ? 0 : ts - std::chrono::seconds(window).count();

        // 1. Totals & distinct tracks.
        {
            Stmt st(db_, "SELECT COALESCE(SUM(seconds), 0), COUNT(*), COUNT(DISTINCT source_id || ':' || track_id) "
                         "FROM listen_events WHERE played_at >= ?1;");
            if (st) {
                st.bind(1, since);
                if (st.step_row()) {
                    out.total_seconds = st.i64(0);
                    out.total_plays = st.i32(1);
                    out.unique_tracks = st.i32(2);
                }
            }
        }
        if (out.total_plays == 0) {
            return out;
        }

        // 2. Platform distribution.
        {
            Stmt st(db_, "SELECT source_id, COUNT(*), COALESCE(SUM(seconds), 0) "
                         "FROM listen_events WHERE played_at >= ?1 "
                         "GROUP BY source_id ORDER BY SUM(seconds) DESC, COUNT(*) DESC;");
            if (st) {
                st.bind(1, since);
                while (st.step_row()) {
                    out.by_source.push_back({st.text(0), st.i32(1), st.i64(2)});
                }
            }
        }

        // 3. Top tracks (latest metadata via MAX(id)).
        {
            Stmt st(db_, "SELECT e.track_json, agg.plays, agg.secs "
                         "FROM ("
                         "  SELECT source_id, track_id, COUNT(*) AS plays, SUM(seconds) AS secs, MAX(id) AS latest_id "
                         "  FROM listen_events WHERE played_at >= ?1 "
                         "  GROUP BY source_id, track_id "
                         "  ORDER BY plays DESC, secs DESC LIMIT 30"
                         ") agg "
                         "JOIN listen_events e ON e.id = agg.latest_id "
                         "ORDER BY agg.plays DESC, agg.secs DESC;");
            if (st) {
                st.bind(1, since);
                while (st.step_row()) {
                    if (auto track = decode_track(st.text_view(0))) {
                        out.top_tracks.push_back({std::move(*track), st.i32(1), st.i64(2)});
                    }
                }
            }
        }

        // 4. Artist distribution across all platforms (splitting collaborations cleanly).
        // Each row is already unique per (source_id, track_id), so unique track count is a simple counter.
        {
            struct ArtistAgg {
                ArtistStat stat;
                int64_t best_id_secs = -1;
                int64_t best_cover_secs = -1;
            };
            StringHashMap<ArtistAgg> by_artist;
            Stmt st(db_, "SELECT e.source_id, e.artist, e.artist_id, agg.plays, agg.secs, e.cover "
                         "FROM ("
                         "  SELECT source_id, track_id, COUNT(*) AS plays, SUM(seconds) AS secs, MAX(id) AS latest_id "
                         "  FROM listen_events WHERE played_at >= ?1 "
                         "  GROUP BY source_id, track_id"
                         ") agg "
                         "JOIN listen_events e ON e.id = agg.latest_id;");
            if (st) {
                st.bind(1, since);
                while (st.step_row()) {
                    const std::string_view sid = st.text_view(0);
                    const std::string_view artist_raw = st.text_view(1);
                    const std::string_view aid = st.text_view(2);
                    const int plays = st.i32(3);
                    const int64_t secs = st.i64(4);
                    const std::string_view cov = st.text_view(5);
                    const auto sk = parse_source_key(sid).value_or(SourceKey{});
                    const auto names = split_artists(artist_raw);
                    for (size_t i = 0; i < names.size(); ++i) {
                        const std::string_view name = names[i];
                        auto it = by_artist.find(name);
                        if (it == by_artist.end()) {
                            it = by_artist.emplace(std::string(name), ArtistAgg{}).first;
                            it->second.stat.name = it->first;
                            it->second.stat.source = sk.source;
                            it->second.stat.instance = sk.instance;
                        }
                        auto &agg = it->second;
                        agg.stat.plays += plays;
                        agg.stat.seconds += secs;
                        ++agg.stat.tracks;
                        // First artist owns Track::artist_id; pick the link from their most-played platform.
                        if (i == 0 && !aid.empty() && secs > agg.best_id_secs) {
                            agg.best_id_secs = secs;
                            agg.stat.artist_id.assign(aid);
                            agg.stat.source = sk.source;
                            agg.stat.instance = sk.instance;
                        }
                        if (!cov.empty() && secs > agg.best_cover_secs) {
                            agg.best_cover_secs = secs;
                            agg.stat.cover.assign(cov);
                        }
                    }
                }
            }
            out.unique_artists = static_cast<int>(by_artist.size());
            out.top_artists.reserve(by_artist.size());
            for (auto &[_, agg] : by_artist) {
                out.top_artists.push_back(std::move(agg.stat));
            }
            auto by_rank = [](const ArtistStat &a, const ArtistStat &b) {
                return a.seconds != b.seconds ? a.seconds > b.seconds : a.plays > b.plays;
            };
            if (out.top_artists.size() > 12) {
                std::ranges::partial_sort(out.top_artists, out.top_artists.begin() + 12, by_rank);
                out.top_artists.resize(12);
            } else {
                std::ranges::sort(out.top_artists, by_rank);
            }
        }

        // 5. 24-hour local listening rhythm and active day count.
        {
            std::unordered_set<std::chrono::year_month_day> days;
            Stmt st(db_, "SELECT played_at, seconds FROM listen_events WHERE played_at >= ?1;");
            if (st) {
                st.bind(1, since);
                while (st.step_row()) {
                    const auto [date, time] = local_calendar(std::chrono::seconds(st.i64(0)));
                    if (date.ok()) {
                        const auto h = static_cast<size_t>(std::min(std::chrono::floor<std::chrono::hours>(time), std::chrono::hours{23}).count());
                        out.by_hour[h] += std::max<int64_t>(0, st.i64(1));
                        ++out.plays_by_hour[h];
                        days.insert(date);
                    }
                }
            }
            out.active_days = static_cast<int>(days.size());
        }
        return out;
    }

    void Store::clear_listening_stats() {
        if (exec("DELETE FROM listen_events;")) {
            ++stats_serial_;
        }
    }

    void Store::set_track_pin(const Track &track, bool pinned, int64_t now) {
        set_track_pins(std::span{&track, 1}, pinned, now);
    }

    void Store::set_track_pins(std::span<const Track> tracks, bool pinned, int64_t now) {
        if (!db_ || tracks.empty()) {
            return;
        }
        const int64_t ts = unix_now(now);
        if (!exec("BEGIN IMMEDIATE;")) {
            return;
        }
        bool ok = true;
        if (pinned) {
            Stmt up(db_, "INSERT INTO pinned_tracks(source_id, track_id, manual, pinned_at, track_json) "
                         "VALUES(?1, ?2, 1, ?3, ?4) "
                         "ON CONFLICT(source_id, track_id) DO UPDATE SET manual = 1, pinned_at = excluded.pinned_at, track_json = excluded.track_json;");
            ok = static_cast<bool>(up);
            for (const auto &track : tracks) {
                if (!ok || track.id.empty()) {
                    continue;
                }
                up.reset();
                up.bind(1, source_id(track.source, track.instance));
                up.bind(2, track.id);
                up.bind(3, ts);
                up.bind(4, encode_track(track));
                ok = up.step_done();
            }
        } else {
            Stmt clr(db_, "UPDATE pinned_tracks SET manual = 0 WHERE source_id = ?1 AND track_id = ?2;");
            Stmt prune(db_, "DELETE FROM pinned_tracks WHERE source_id = ?1 AND track_id = ?2 AND manual = 0 "
                            "AND NOT EXISTS (SELECT 1 FROM pinned_list_tracks WHERE track_source_id = ?1 AND track_id = ?2);");
            ok = static_cast<bool>(clr) && static_cast<bool>(prune);
            for (const auto &track : tracks) {
                if (!ok || track.id.empty()) {
                    continue;
                }
                const std::string sid = source_id(track.source, track.instance);
                clr.reset();
                clr.bind(1, sid);
                clr.bind(2, track.id);
                ok = clr.step_done();
                if (ok) {
                    prune.reset();
                    prune.bind(1, sid);
                    prune.bind(2, track.id);
                    ok = prune.step_done();
                }
            }
        }
        if (ok && exec("COMMIT;")) {
            ++pins_serial_;
        } else {
            exec("ROLLBACK;");
        }
    }

    void Store::set_list_pin(const Card &list, std::span<const Track> tracks, bool pinned, int64_t now) {
        if (!db_ || list.id.empty()) {
            return;
        }
        const std::string lsid = source_id(list.source, list.instance);
        const int lkind = static_cast<int>(list.kind);
        const int64_t ts = unix_now(now);
        exec("BEGIN IMMEDIATE;");
        if (pinned) {
            Stmt up_list(db_, "INSERT INTO pinned_lists(source_id, kind, list_id, title, pinned_at) VALUES(?1, ?2, ?3, ?4, ?5) "
                              "ON CONFLICT(source_id, kind, list_id) DO UPDATE SET title = excluded.title, pinned_at = excluded.pinned_at;");
            if (up_list) {
                up_list.bind(1, lsid);
                up_list.bind(2, lkind);
                up_list.bind(3, list.id);
                up_list.bind(4, list.title);
                up_list.bind(5, ts);
                up_list.step_done();
            }
            Stmt del_links(db_, "DELETE FROM pinned_list_tracks WHERE list_source_id = ?1 AND list_kind = ?2 AND list_id = ?3;");
            if (del_links) {
                del_links.bind(1, lsid);
                del_links.bind(2, lkind);
                del_links.bind(3, list.id);
                del_links.step_done();
            }
            Stmt up_track(db_, "INSERT INTO pinned_tracks(source_id, track_id, manual, pinned_at, track_json) VALUES(?1, ?2, 0, ?3, ?4) "
                               "ON CONFLICT(source_id, track_id) DO UPDATE SET track_json = excluded.track_json;");
            Stmt ins_link(db_, "INSERT OR IGNORE INTO pinned_list_tracks(list_source_id, list_kind, list_id, track_source_id, track_id) "
                               "VALUES(?1, ?2, ?3, ?4, ?5);");
            for (const auto &t : tracks) {
                if (t.id.empty()) {
                    continue;
                }
                const std::string tsid = source_id(t.source, t.instance);
                if (up_track) {
                    up_track.reset();
                    up_track.bind(1, tsid);
                    up_track.bind(2, t.id);
                    up_track.bind(3, ts);
                    up_track.bind(4, encode_track(t));
                    up_track.step_done();
                }
                if (ins_link) {
                    ins_link.reset();
                    ins_link.bind(1, lsid);
                    ins_link.bind(2, lkind);
                    ins_link.bind(3, list.id);
                    ins_link.bind(4, tsid);
                    ins_link.bind(5, t.id);
                    ins_link.step_done();
                }
            }
        } else {
            Stmt del_list(db_, "DELETE FROM pinned_lists WHERE source_id = ?1 AND kind = ?2 AND list_id = ?3;");
            if (del_list) {
                del_list.bind(1, lsid);
                del_list.bind(2, lkind);
                del_list.bind(3, list.id);
                del_list.step_done();
            }
            exec("DELETE FROM pinned_tracks WHERE manual = 0 "
                 "AND NOT EXISTS (SELECT 1 FROM pinned_list_tracks p WHERE p.track_source_id = pinned_tracks.source_id AND p.track_id = pinned_tracks.track_id);");
        }
        exec("COMMIT;");
        ++pins_serial_;
    }

    void Store::update_pinned_cache(const Track &track, std::string_view cache_key, std::string_view cache_hash) {
        if (!db_ || track.id.empty() || cache_hash.empty()) {
            return;
        }
        Stmt st(db_, "UPDATE pinned_tracks SET cache_key = ?1, cache_hash = ?2 WHERE source_id = ?3 AND track_id = ?4;");
        if (!st) {
            return;
        }
        st.bind(1, cache_key);
        st.bind(2, cache_hash);
        st.bind(3, source_id(track.source, track.instance));
        st.bind(4, track.id);
        if (st.step_done() && sqlite3_changes(db_) > 0) {
            ++pins_serial_;
        }
    }

    std::vector<Store::PinnedTrack> Store::pinned_tracks() const {
        std::vector<PinnedTrack> out;
        Stmt st(db_, "SELECT track_json, cache_key, cache_hash, manual, pinned_at FROM pinned_tracks ORDER BY pinned_at DESC;");
        if (!st) {
            return out;
        }
        while (st.step_row()) {
            if (auto t = decode_track(st.text_view(0))) {
                out.push_back({std::move(*t), st.text(1), st.text(2), st.i32(3) != 0, st.i64(4)});
            }
        }
        return out;
    }

    std::vector<Store::PinnedList> Store::pinned_lists() const {
        std::vector<PinnedList> out;
        Stmt st(db_, "SELECT source_id, list_id, title, kind, pinned_at FROM pinned_lists ORDER BY pinned_at DESC;");
        if (!st) {
            return out;
        }
        while (st.step_row()) {
            out.push_back({st.text(0), st.text(1), st.text(2), static_cast<CardKind>(st.i32(3)), st.i64(4)});
        }
        return out;
    }

    std::vector<std::string> Store::pinned_cache_hashes() const {
        std::vector<std::string> out;
        Stmt st(db_, "SELECT DISTINCT cache_hash FROM pinned_tracks WHERE cache_hash != '';");
        if (!st) {
            return out;
        }
        while (st.step_row()) {
            out.push_back(st.text(0));
        }
        return out;
    }

    std::optional<std::string> Store::pinned_cache_hash(const Track &track) const {
        Stmt st(db_, "SELECT cache_hash FROM pinned_tracks WHERE source_id = ?1 AND track_id = ?2 AND cache_hash != '';");
        if (!st) {
            return std::nullopt;
        }
        st.bind(1, source_id(track.source, track.instance));
        st.bind(2, track.id);
        if (!st.step_row()) {
            return std::nullopt;
        }
        return st.text(0);
    }

    std::string Store::create_local_playlist(std::string_view raw_name, std::span<const Track> initial, int64_t now) {
        const std::string_view name = trim(raw_name);
        if (!db_ || name.empty()) {
            return {};
        }
        const int64_t ts = unix_now(now);
        const int64_t ms = unix_timestamp<std::chrono::milliseconds>();
        std::string id = std::format("pl_{}_{}", ms, next_playlist_seq_++);
        std::string cover;
        for (const auto &t : initial) {
            if (!t.cover.empty()) {
                cover = t.cover;
                break;
            }
        }
        exec("BEGIN IMMEDIATE;");
        Stmt ins(db_, "INSERT INTO local_playlists(id, name, cover, created_at, updated_at) VALUES(?1, ?2, ?3, ?4, ?5);");
        bool ok = false;
        if (ins) {
            ins.bind(1, id);
            ins.bind(2, name);
            ins.bind(3, cover);
            ins.bind(4, ts);
            ins.bind(5, ts);
            ok = ins.step_done();
        }
        if (ok && !initial.empty()) {
            Stmt add(db_, "INSERT INTO local_playlist_tracks(playlist_id, position, source_id, track_id, track_json) VALUES(?1, ?2, ?3, ?4, ?5);");
            std::unordered_set<std::string> seen;
            int pos = 0;
            for (const auto &t : initial) {
                if (t.id.empty()) {
                    continue;
                }
                const std::string sid = source_id(t.source, t.instance);
                if (!seen.insert(sid + ":" + t.id).second) {
                    continue;
                }
                if (add) {
                    add.reset();
                    add.bind(1, id);
                    add.bind(2, pos++);
                    add.bind(3, sid);
                    add.bind(4, t.id);
                    add.bind(5, encode_track(t));
                    add.step_done();
                }
            }
        }
        exec(ok ? "COMMIT;" : "ROLLBACK;");
        if (ok) {
            ++playlists_serial_;
            return id;
        }
        return {};
    }

    bool Store::rename_local_playlist(std::string_view id, std::string_view raw_name, int64_t now) {
        const std::string_view name = trim(raw_name);
        if (!db_ || id.empty() || name.empty()) {
            return false;
        }
        Stmt st(db_, "UPDATE local_playlists SET name = ?1, updated_at = ?2 WHERE id = ?3;");
        if (!st) {
            return false;
        }
        st.bind(1, name);
        st.bind(2, unix_now(now));
        st.bind(3, id);
        if (st.step_done() && sqlite3_changes(db_) > 0) {
            ++playlists_serial_;
            return true;
        }
        return false;
    }

    bool Store::delete_local_playlist(std::string_view id) {
        if (!db_ || id.empty()) {
            return false;
        }
        Stmt st(db_, "DELETE FROM local_playlists WHERE id = ?1;");
        if (!st) {
            return false;
        }
        st.bind(1, id);
        if (st.step_done() && sqlite3_changes(db_) > 0) {
            ++playlists_serial_;
            return true;
        }
        return false;
    }

    std::vector<Store::LocalPlaylist> Store::local_playlists() const {
        std::vector<LocalPlaylist> out;
        Stmt st(db_, "SELECT p.id, p.name, p.cover, COUNT(t.position), p.created_at, p.updated_at "
                     "FROM local_playlists p "
                     "LEFT JOIN local_playlist_tracks t ON t.playlist_id = p.id "
                     "GROUP BY p.id ORDER BY p.updated_at DESC, p.created_at DESC;");
        if (!st) {
            return out;
        }
        while (st.step_row()) {
            out.push_back({st.text(0), st.text(1), st.text(2), st.i32(3), st.i64(4), st.i64(5)});
        }
        return out;
    }

    std::vector<Track> Store::local_playlist_tracks(std::string_view id) const {
        std::vector<Track> out;
        if (!db_ || id.empty()) {
            return out;
        }
        Stmt st(db_, "SELECT track_json FROM local_playlist_tracks WHERE playlist_id = ?1 ORDER BY position ASC;");
        if (!st) {
            return out;
        }
        st.bind(1, id);
        while (st.step_row()) {
            if (auto t = decode_track(st.text_view(0))) {
                out.push_back(std::move(*t));
            }
        }
        return out;
    }

    int Store::add_local_playlist_tracks(std::string_view id, std::span<const Track> tracks, int64_t now) {
        if (!db_ || id.empty() || tracks.empty()) {
            return 0;
        }
        auto existing = local_playlist_tracks(id);
        std::unordered_set<std::string> seen;
        seen.reserve(existing.size() + tracks.size());
        for (const auto &t : existing) {
            seen.insert(source_id(t.source, t.instance) + ":" + t.id);
        }
        int added = 0;
        for (const auto &t : tracks) {
            if (t.id.empty()) {
                continue;
            }
            if (seen.insert(source_id(t.source, t.instance) + ":" + t.id).second) {
                existing.push_back(t);
                ++added;
            }
        }
        if (added > 0 && replace_local_playlist_tracks(id, existing, now)) {
            return added;
        }
        return 0;
    }

    int Store::remove_local_playlist_tracks(std::string_view id, std::span<const Track> tracks, int64_t now) {
        if (!db_ || id.empty() || tracks.empty()) {
            return 0;
        }
        std::unordered_set<std::string> drop;
        drop.reserve(tracks.size());
        for (const auto &t : tracks) {
            drop.insert(source_id(t.source, t.instance) + ":" + t.id);
        }
        auto existing = local_playlist_tracks(id);
        const size_t before = existing.size();
        std::erase_if(existing, [&](const Track &t) {
            return drop.contains(source_id(t.source, t.instance) + ":" + t.id);
        });
        const int removed = static_cast<int>(before - existing.size());
        if (removed > 0 && replace_local_playlist_tracks(id, existing, now)) {
            return removed;
        }
        return 0;
    }

    bool Store::replace_local_playlist_tracks(std::string_view id, std::span<const Track> tracks, int64_t now) {
        if (!db_ || id.empty()) {
            return false;
        }
        std::string cover;
        for (const auto &t : tracks) {
            if (!t.cover.empty()) {
                cover = t.cover;
                break;
            }
        }
        exec("BEGIN IMMEDIATE;");
        Stmt del(db_, "DELETE FROM local_playlist_tracks WHERE playlist_id = ?1;");
        if (del) {
            del.bind(1, id);
            del.step_done();
        }
        Stmt add(db_, "INSERT INTO local_playlist_tracks(playlist_id, position, source_id, track_id, track_json) VALUES(?1, ?2, ?3, ?4, ?5);");
        int pos = 0;
        for (const auto &t : tracks) {
            if (t.id.empty() || !add) {
                continue;
            }
            add.reset();
            add.bind(1, id);
            add.bind(2, pos++);
            add.bind(3, source_id(t.source, t.instance));
            add.bind(4, t.id);
            add.bind(5, encode_track(t));
            add.step_done();
        }
        Stmt up(db_, "UPDATE local_playlists SET cover = ?1, updated_at = ?2 WHERE id = ?3;");
        bool ok = false;
        if (up) {
            up.bind(1, cover);
            up.bind(2, unix_now(now));
            up.bind(3, id);
            ok = up.step_done() && sqlite3_changes(db_) > 0;
        }
        exec(ok ? "COMMIT;" : "ROLLBACK;");
        if (ok) {
            ++playlists_serial_;
        }
        return ok;
    }

    void Store::load_local_tracks(std::function_ref<void(Track, FileStamp)> add) const {
        Stmt st(db_, "SELECT track_json, mtime, size, path FROM local_tracks;");
        while (st && st.step_row()) {
            if (auto track = decode_track(st.text_view(0)); track && track->id == st.text_view(3) && track->source == Source::local) {
                add(std::move(*track), {st.i64(1), st.i64(2)});
            }
        }
    }

    StringHashMap<Store::FileStamp> Store::local_file_stamps() const {
        StringHashMap<FileStamp> stamps;
        Stmt st(db_, "SELECT path, mtime, size FROM local_tracks;");
        while (st && st.step_row()) {
            stamps.emplace(st.text(0), FileStamp{st.i64(1), st.i64(2)});
        }
        return stamps;
    }

    bool Store::update_local_tracks(std::span<const LocalTrackCache> changed, std::span<const std::string> removed) {
        if (changed.empty() && removed.empty()) {
            return true;
        }
        if (!exec("BEGIN IMMEDIATE;")) {
            return false;
        }
        Stmt del(db_, "DELETE FROM local_tracks WHERE path = ?1;");
        Stmt up(db_, "INSERT OR REPLACE INTO local_tracks(path, mtime, size, track_json) VALUES(?1, ?2, ?3, ?4);");
        bool ok = del && up;
        for (const auto &path : removed) {
            if (!ok) {
                break;
            }
            del.reset();
            del.bind(1, path);
            ok = del.step_done();
        }
        for (const auto &[track, stamp] : changed) {
            if (!ok) {
                break;
            }
            up.reset();
            up.bind(1, track.id);
            up.bind(2, stamp.mtime);
            up.bind(3, stamp.size);
            up.bind(4, encode_track(track));
            ok = up.step_done();
        }
        if (ok && exec("COMMIT;")) {
            return true;
        }
        exec("ROLLBACK;");
        return false;
    }

    void Store::clear_local_tracks() {
        exec("DELETE FROM local_tracks;");
    }

} // namespace lyren
