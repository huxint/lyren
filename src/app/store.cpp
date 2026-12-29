#include "app/store.hpp"

#include <glaze/glaze.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <inplace_vector>
#include <ranges>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

#include "core/json.hpp"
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
                contract_assert(s != nullptr && idx >= 1);
                sqlite3_bind_text(s, idx, v.empty() ? "" : v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
            }
            void bind(int idx, int64_t v) {
                contract_assert(s != nullptr && idx >= 1);
                sqlite3_bind_int64(s, idx, v);
            }
            void bind(int idx, int v) {
                contract_assert(s != nullptr && idx >= 1);
                sqlite3_bind_int(s, idx, v);
            }
            void bind(int idx, double v) {
                contract_assert(s != nullptr && idx >= 1);
                sqlite3_bind_double(s, idx, v);
            }
            template <class... Args>
            void bind_all(const Args &...args) {
                int i = 1;
                (bind(i++, args), ...);
            }
            template <class... Args>
            bool run(const Args &...args) {
                if (!s) {
                    return false;
                }
                reset();
                bind_all(args...);
                return step_done();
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
            double f64(int col) const {
                return sqlite3_column_double(s, col);
            }
        };

        bool exec_sql(sqlite3 *db, const char *sql) {
            if (!db) {
                return false;
            }
            char *err = nullptr;
            if (sqlite3_exec(db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
                log::warn("sqlite exec: {}", err ? err : "unknown error");
                sqlite3_free(err);
                return false;
            }
            return true;
        }

        // RAII IMMEDIATE transaction; automatically rolls back unless commit() succeeds.
        struct Txn {
            sqlite3 *db = nullptr;
            bool active = false;

            explicit Txn(sqlite3 *d)
            : db(d),
              active(exec_sql(d, "BEGIN IMMEDIATE;")) {}
            ~Txn() {
                if (active) {
                    exec_sql(db, "ROLLBACK;");
                }
            }
            Txn(const Txn &) = delete;
            Txn &operator=(const Txn &) = delete;

            explicit operator bool() const {
                return active;
            }
            bool commit() {
                if (!active) {
                    return false;
                }
                const bool ok = exec_sql(db, "COMMIT;");
                if (ok) {
                    active = false;
                }
                return ok;
            }
        };

        int64_t unix_now(int64_t override_now) {
            return override_now > 0 ? override_now : unix_timestamp();
        }

        std::string_view encode_track(const Track &t, std::string &buf) {
            buf.clear();
            static_cast<void>(json::write_to(t, buf));
            return buf;
        }

        std::optional<Track> decode_track(std::string_view json) {
            Track t;
            if (glz::read<glz::opts{.error_on_unknown_keys = false}>(t, json)) {
                return std::nullopt;
            }
            if (!valid_source(t.source)) {
                return std::nullopt;
            }
            if (std::to_underlying(t.entitlement) > std::to_underlying(Entitlement::unplayable)) {
                t.entitlement = Entitlement::free;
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

        std::string first_non_empty_cover(sqlite3 *db, std::string_view playlist_id) {
            Stmt scan(db, "SELECT track_json FROM local_playlist_tracks WHERE playlist_id = ?1 ORDER BY position ASC;");
            if (!scan) {
                return {};
            }
            scan.bind(1, playlist_id);
            while (scan.step_row()) {
                if (auto t = decode_track(scan.text_view(0)); t && !t->cover.empty()) {
                    return std::move(t->cover);
                }
            }
            return {};
        }

        std::optional<int64_t> next_playlist_position(sqlite3 *db, std::string_view id) {
            Stmt last(db, "SELECT COALESCE(MAX(position), -1) FROM local_playlist_tracks WHERE playlist_id = ?1;");
            if (!last.run(id)) {
                return std::nullopt;
            }
            return last.i64(0) + 1;
        }

        bool touch_playlist(sqlite3 *db, std::string_view id, int64_t now, bool update_cover) {
            if (update_cover) {
                Stmt up(db, "UPDATE local_playlists SET cover = ?1, updated_at = ?2 WHERE id = ?3;");
                return up.run(first_non_empty_cover(db, id), unix_now(now), id) && sqlite3_changes(db) > 0;
            }
            Stmt up(db, "UPDATE local_playlists SET updated_at = ?1 WHERE id = ?2;");
            return up.run(unix_now(now), id) && sqlite3_changes(db) > 0;
        }

        std::optional<int> insert_local_playlist_tracks(sqlite3 *db, std::string_view id, std::span<const Track> tracks, int64_t start_pos) {
            Stmt exists(db, "SELECT EXISTS(SELECT 1 FROM local_playlist_tracks WHERE playlist_id = ?1 AND source_id = ?2 AND track_id = ?3);");
            Stmt add(db, "INSERT INTO local_playlist_tracks(playlist_id, position, source_id, track_id, track_json) VALUES(?1, ?2, ?3, ?4, ?5);");
            StringMap<std::unordered_set<std::string_view>> batch_ids;
            int added = 0;
            std::string_view cover;
            std::string json_buf;
            for (const auto &t : tracks) {
                if (t.id.empty()) {
                    continue;
                }
                const std::string sid = source_id(t.source, t.instance);
                if (start_pos == 0) {
                    // All IDs in an empty playlist come from this batch and can be borrowed until it is written.
                    if (!batch_ids[sid].insert(t.id).second) {
                        continue;
                    }
                } else {
                    if (!exists.run(id, sid, t.id)) {
                        return std::nullopt;
                    }
                    if (exists.i32(0)) {
                        continue;
                    }
                }
                if (!add.run(id, start_pos + added, sid, t.id, encode_track(t, json_buf))) {
                    return std::nullopt;
                }
                ++added;
                if (cover.empty()) {
                    cover = t.cover;
                }
            }
            if (!cover.empty()) {
                Stmt up(db, "UPDATE local_playlists SET cover = ?1 WHERE id = ?2 AND cover = '';");
                if (!up.run(cover, id)) {
                    return std::nullopt;
                }
            }
            return added;
        }
    } // namespace

    Store::Store(std::filesystem::path path) {
        const std::string target = path.string();
        if (target != ":memory:" && path.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX;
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
        exec("PRAGMA mmap_size=67108864;");
        migrate();
    }

    Store::~Store() {
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    bool Store::exec(const char *sql) const {
        return exec_sql(db_, sql);
    }

    void Store::migrate() {
        int version = 0;
        if (Stmt st(db_, "PRAGMA user_version;"); st && st.step_row()) {
            version = st.i32(0);
        }
        if (version >= 5) {
            return;
        }
        Txn tx(db_);
        if (!tx) {
            return;
        }
        bool ok = true;
        if (version > 0 && version < 5) {
            // Rebuild only the re-scannable local_tracks cache when its schema changes; keep all user tables intact.
            ok = exec("DROP TABLE IF EXISTS local_tracks;");
        }
        if (ok && version < 4) {
            ok = exec(R"SQL(
            CREATE TABLE IF NOT EXISTS search_history (
                query TEXT PRIMARY KEY,
                count INTEGER NOT NULL DEFAULT 1,
                last_used INTEGER NOT NULL
            ) WITHOUT ROWID;
            CREATE INDEX IF NOT EXISTS idx_search_history_recent ON search_history(last_used DESC);

            CREATE TABLE IF NOT EXISTS listen_tracks (
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                artist TEXT NOT NULL,
                artist_id TEXT NOT NULL,
                cover TEXT NOT NULL,
                track_json TEXT NOT NULL,
                PRIMARY KEY (source_id, track_id)
            );
            CREATE TABLE IF NOT EXISTS listen_events (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                seconds INTEGER NOT NULL,
                ended INTEGER NOT NULL,
                played_at INTEGER NOT NULL
            );
            CREATE INDEX IF NOT EXISTS idx_listen_events_stats ON listen_events(played_at, source_id, track_id, seconds, id);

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
            ) WITHOUT ROWID;
            CREATE TABLE IF NOT EXISTS pinned_list_tracks (
                list_source_id TEXT NOT NULL,
                list_kind INTEGER NOT NULL,
                list_id TEXT NOT NULL,
                track_source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                PRIMARY KEY (list_source_id, list_kind, list_id, track_source_id, track_id),
                FOREIGN KEY (list_source_id, list_kind, list_id)
                    REFERENCES pinned_lists(source_id, kind, list_id) ON DELETE CASCADE
            ) WITHOUT ROWID;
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
            CREATE INDEX IF NOT EXISTS idx_local_playlist_tracks_track ON local_playlist_tracks(playlist_id, source_id, track_id);
            CREATE TABLE IF NOT EXISTS track_lyric_prefs (
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                offset_ms INTEGER NOT NULL DEFAULT 0,
                cand_source_id TEXT NOT NULL DEFAULT '',
                cand_track_id TEXT NOT NULL DEFAULT '',
                PRIMARY KEY (source_id, track_id)
            ) WITHOUT ROWID;
            CREATE TABLE IF NOT EXISTS track_quality_prefs (
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                quality TEXT NOT NULL,
                PRIMARY KEY (source_id, track_id)
            ) WITHOUT ROWID;
            CREATE TABLE IF NOT EXISTS track_speed_prefs (
                source_id TEXT NOT NULL,
                track_id TEXT NOT NULL,
                speed REAL NOT NULL,
                PRIMARY KEY (source_id, track_id)
            ) WITHOUT ROWID;
        )SQL");
        }
        if (ok) {
            ok = exec(R"SQL(
            CREATE TABLE IF NOT EXISTS local_tracks (
                path TEXT PRIMARY KEY,
                mtime INTEGER NOT NULL,
                size INTEGER NOT NULL,
                track_json TEXT NOT NULL,
                album_artist TEXT NOT NULL DEFAULT '',
                date TEXT NOT NULL DEFAULT '',
                disc INTEGER NOT NULL DEFAULT 0,
                track_no INTEGER NOT NULL DEFAULT 0,
                compilation INTEGER NOT NULL DEFAULT 0
            );
        )SQL");
        }
        if (ok && exec("PRAGMA user_version = 5;")) {
            tx.commit();
        }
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
        Txn tx(db_);
        if (!tx) {
            return;
        }
        Stmt up(db_, "INSERT INTO search_history(query, count, last_used) VALUES(?1, 1, ?2) "
                     "ON CONFLICT(query) DO UPDATE SET count = count + 1, last_used = MAX(last_used, excluded.last_used);");
        if (up.run(q, ts) && exec("DELETE FROM search_history WHERE query NOT IN (SELECT query FROM search_history ORDER BY last_used DESC LIMIT 100);") && tx.commit()) {
            search_cache_.reset();
            ++search_serial_;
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
            while (st && st.step_row()) {
                cached.push_back({st.text(0), st.i32(1), st.i64(2)});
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
        if (st.run(query)) {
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
        Txn tx(db_);
        if (!tx) {
            return;
        }
        const std::string sid = source_id(track.source, track.instance);
        std::string json_buf;
        Stmt up_track(db_, "INSERT INTO listen_tracks(source_id, track_id, artist, artist_id, cover, track_json) VALUES(?1, ?2, ?3, ?4, ?5, ?6) "
                           "ON CONFLICT(source_id, track_id) DO UPDATE SET artist = excluded.artist, artist_id = excluded.artist_id, "
                           "cover = excluded.cover, track_json = excluded.track_json;");
        Stmt ins_ev(db_, "INSERT INTO listen_events(source_id, track_id, seconds, ended, played_at) VALUES(?1, ?2, ?3, ?4, ?5);");
        if (up_track.run(std::string_view(sid), std::string_view(track.id), std::string_view(track.artist), std::string_view(track.artist_id), std::string_view(track.cover),
                         encode_track(track, json_buf)) &&
            ins_ev.run(std::string_view(sid), std::string_view(track.id), seconds, ended ? 1 : 0, unix_now(played_at)) && tx.commit()) {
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

        // 1. Covering-index grouped scan per (source_id, track_id) joined once against listen_tracks.
        {
            struct TopTrack {
                std::string source_id;
                std::string track_id;
                int plays = 0;
                int64_t secs = 0;
            };
            struct ArtistAgg {
                ArtistStat stat;
                int64_t best_id_secs = -1;
                int64_t best_cover_secs = -1;
            };
            std::inplace_vector<TopTrack, 31> top;
            auto better_track = [](const TopTrack &a, const TopTrack &b) {
                return a.plays != b.plays ? a.plays > b.plays : a.secs > b.secs;
            };
            StringHashMap<SourceStat> by_source;
            StringHashMap<ArtistAgg> by_artist;

            Stmt st(db_, "SELECT t.source_id, t.artist, t.artist_id, agg.plays, agg.secs, t.cover, t.track_id "
                         "FROM ("
                         "  SELECT source_id, track_id, COUNT(*) AS plays, SUM(seconds) AS secs "
                         "  FROM listen_events WHERE played_at >= ?1 "
                         "  GROUP BY source_id, track_id"
                         ") agg "
                         "JOIN listen_tracks t ON t.source_id = agg.source_id AND t.track_id = agg.track_id;");
            if (st) {
                st.bind(1, since);
                while (st.step_row()) {
                    const std::string_view sid = st.text_view(0);
                    const std::string_view artist_raw = st.text_view(1);
                    const std::string_view aid = st.text_view(2);
                    const int plays = st.i32(3);
                    const int64_t secs = st.i64(4);
                    const std::string_view cov = st.text_view(5);
                    const std::string_view tid = st.text_view(6);

                    out.total_plays += plays;
                    out.total_seconds += secs;
                    ++out.unique_tracks;

                    auto sit = by_source.find(sid);
                    if (sit == by_source.end()) {
                        sit = by_source.emplace(std::string(sid), SourceStat{.source_id = std::string(sid)}).first;
                    }
                    sit->second.plays += plays;
                    sit->second.seconds += secs;

                    const bool qualifies = top.size() < 30 || plays > top.back().plays || (plays == top.back().plays && secs > top.back().secs);
                    if (qualifies) {
                        TopTrack cand{std::string(sid), std::string(tid), plays, secs};
                        auto pos = std::ranges::lower_bound(top, cand, better_track);
                        top.insert(pos, std::move(cand));
                        if (top.size() > 30) {
                            top.pop_back();
                        }
                    }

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
            if (out.total_plays == 0) {
                return out;
            }

            out.by_source.reserve(by_source.size());
            for (auto &[_, stat] : by_source) {
                out.by_source.push_back(std::move(stat));
            }
            std::ranges::sort(out.by_source, [](const SourceStat &a, const SourceStat &b) {
                return a.seconds != b.seconds ? a.seconds > b.seconds : a.plays > b.plays;
            });

            if (Stmt row_st(db_, "SELECT track_json FROM listen_tracks WHERE source_id = ?1 AND track_id = ?2;"); row_st) {
                out.top_tracks.reserve(top.size());
                for (const auto &t : top) {
                    row_st.reset();
                    row_st.bind_all(std::string_view(t.source_id), std::string_view(t.track_id));
                    if (row_st.step_row()) {
                        if (auto track = decode_track(row_st.text_view(0))) {
                            out.top_tracks.push_back({std::move(*track), t.plays, t.secs});
                        }
                    }
                }
            }

            out.unique_artists = static_cast<int>(by_artist.size());
            out.top_artists.resize(std::min<size_t>(15, by_artist.size()));
            auto by_rank = [](const ArtistStat &a, const ArtistStat &b) {
                return a.seconds != b.seconds ? a.seconds > b.seconds : a.plays > b.plays;
            };
            const auto artists = by_artist | std::views::values | std::views::transform(&ArtistAgg::stat) | std::views::as_rvalue;
            std::ranges::partial_sort_copy(artists, out.top_artists, by_rank);
        }

        // 2. 24-hour local listening rhythm and active day count (index-only scan).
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

    void Store::set_track_pin(const Track &track, bool pinned, int64_t now) {
        set_track_pins(std::span{&track, 1}, pinned, now);
    }

    void Store::set_track_pins(std::span<const Track> tracks, bool pinned, int64_t now) {
        if (!db_ || tracks.empty()) {
            return;
        }
        const int64_t ts = unix_now(now);
        Txn tx(db_);
        if (!tx) {
            return;
        }
        bool ok = true;
        if (pinned) {
            Stmt up(db_, "INSERT INTO pinned_tracks(source_id, track_id, manual, pinned_at, track_json) "
                         "VALUES(?1, ?2, 1, ?3, ?4) "
                         "ON CONFLICT(source_id, track_id) DO UPDATE SET manual = 1, pinned_at = excluded.pinned_at, track_json = excluded.track_json;");
            ok = static_cast<bool>(up);
            std::string json_buf;
            for (const auto &track : tracks) {
                if (!ok || track.id.empty() || track.source == Source::local) {
                    continue;
                }
                const std::string sid = source_id(track.source, track.instance);
                ok = up.run(std::string_view(sid), std::string_view(track.id), ts, encode_track(track, json_buf));
            }
        } else {
            Stmt clr(db_, "UPDATE pinned_tracks SET manual = 0 WHERE source_id = ?1 AND track_id = ?2;");
            Stmt prune(db_, "DELETE FROM pinned_tracks WHERE source_id = ?1 AND track_id = ?2 AND manual = 0 "
                            "AND NOT EXISTS (SELECT 1 FROM pinned_list_tracks WHERE track_source_id = ?1 AND track_id = ?2);");
            ok = clr && prune;
            for (const auto &track : tracks) {
                if (!ok || track.id.empty() || track.source == Source::local) {
                    continue;
                }
                const std::string sid = source_id(track.source, track.instance);
                ok = clr.run(std::string_view(sid), std::string_view(track.id)) && prune.run(std::string_view(sid), std::string_view(track.id));
            }
        }
        if (ok && tx.commit()) {
            ++pins_serial_;
        }
    }

    void Store::set_list_pin(const Card &list, std::span<const Track> tracks, bool pinned, int64_t now) {
        if (!db_ || list.id.empty()) {
            return;
        }
        const std::string lsid = source_id(list.source, list.instance);
        const int lkind = static_cast<int>(list.kind);
        const int64_t ts = unix_now(now);
        Txn tx(db_);
        if (!tx) {
            return;
        }
        bool ok = true;
        if (pinned) {
            Stmt up_list(db_, "INSERT INTO pinned_lists(source_id, kind, list_id, title, pinned_at) VALUES(?1, ?2, ?3, ?4, ?5) "
                              "ON CONFLICT(source_id, kind, list_id) DO UPDATE SET title = excluded.title, pinned_at = excluded.pinned_at;");
            Stmt del_links(db_, "DELETE FROM pinned_list_tracks WHERE list_source_id = ?1 AND list_kind = ?2 AND list_id = ?3;");
            Stmt up_track(db_, "INSERT INTO pinned_tracks(source_id, track_id, manual, pinned_at, track_json) VALUES(?1, ?2, 0, ?3, ?4) "
                               "ON CONFLICT(source_id, track_id) DO UPDATE SET track_json = excluded.track_json;");
            Stmt ins_link(db_, "INSERT OR IGNORE INTO pinned_list_tracks(list_source_id, list_kind, list_id, track_source_id, track_id) "
                               "VALUES(?1, ?2, ?3, ?4, ?5);");
            ok = up_list.run(std::string_view(lsid), lkind, std::string_view(list.id), std::string_view(list.title), ts) &&
                 del_links.run(std::string_view(lsid), lkind, std::string_view(list.id)) && up_track && ins_link;
            std::string json_buf;
            for (const auto &t : tracks) {
                if (!ok || t.id.empty()) {
                    continue;
                }
                const std::string tsid = source_id(t.source, t.instance);
                ok = up_track.run(std::string_view(tsid), std::string_view(t.id), ts, encode_track(t, json_buf)) &&
                     ins_link.run(std::string_view(lsid), lkind, std::string_view(list.id), std::string_view(tsid), std::string_view(t.id));
            }
        } else {
            Stmt del_list(db_, "DELETE FROM pinned_lists WHERE source_id = ?1 AND kind = ?2 AND list_id = ?3;");
            ok = del_list.run(std::string_view(lsid), lkind, std::string_view(list.id));
        }
        if (ok) {
            ok = exec("DELETE FROM pinned_tracks WHERE manual = 0 "
                      "AND NOT EXISTS (SELECT 1 FROM pinned_list_tracks p WHERE p.track_source_id = pinned_tracks.source_id AND p.track_id = pinned_tracks.track_id);");
        }
        if (ok && tx.commit()) {
            ++pins_serial_;
        }
    }

    void Store::update_pinned_cache(const Track &track, std::string_view cache_key, std::string_view cache_hash) {
        if (!db_ || track.id.empty() || cache_hash.empty()) {
            return;
        }
        Stmt st(db_, "UPDATE pinned_tracks SET cache_key = ?1, cache_hash = ?2 WHERE source_id = ?3 AND track_id = ?4;");
        const std::string sid = source_id(track.source, track.instance);
        st.run(cache_key, cache_hash, sid, track.id);
    }

    std::vector<Store::PinnedTrack> Store::pinned_tracks() const {
        std::vector<PinnedTrack> out;
        Stmt st(db_, "SELECT track_json, cache_key, cache_hash, manual, pinned_at FROM pinned_tracks ORDER BY pinned_at DESC;");
        while (st && st.step_row()) {
            if (auto t = decode_track(st.text_view(0))) {
                out.push_back({std::move(*t), st.text(1), st.text(2), st.i32(3) != 0, st.i64(4)});
            }
        }
        return out;
    }

    std::vector<Store::PinnedList> Store::pinned_lists() const {
        std::vector<PinnedList> out;
        Stmt st(db_, "SELECT source_id, list_id, title, kind, pinned_at FROM pinned_lists ORDER BY pinned_at DESC;");
        while (st && st.step_row()) {
            out.push_back({st.text(0), st.text(1), st.text(2), static_cast<CardKind>(st.i32(3)), st.i64(4)});
        }
        return out;
    }

    std::string Store::create_local_playlist(std::string_view raw_name, std::span<const Track> initial, int64_t now) {
        const std::string_view name = trim(raw_name);
        if (!db_ || name.empty()) {
            return {};
        }
        const int64_t ts = unix_now(now);
        const int64_t ms = unix_timestamp<std::chrono::milliseconds>();
        std::string id = std::format("pl_{}_{}", ms, next_playlist_seq_++);
        Txn tx(db_);
        if (!tx) {
            return {};
        }
        Stmt ins(db_, "INSERT INTO local_playlists(id, name, created_at, updated_at) VALUES(?1, ?2, ?3, ?3);");
        bool ok = ins.run(id, name, ts);
        if (ok && !initial.empty()) {
            ok = insert_local_playlist_tracks(db_, id, initial, 0).has_value();
        }
        if (ok && tx.commit()) {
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
        if (st.run(name, unix_now(now), id) && sqlite3_changes(db_) > 0) {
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
        if (st.run(id) && sqlite3_changes(db_) > 0) {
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
        while (st && st.step_row()) {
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
        Txn tx(db_);
        const auto next = next_playlist_position(db_, id);
        if (!tx || !next) {
            return 0;
        }
        const int added = insert_local_playlist_tracks(db_, id, tracks, *next).value_or(0);
        if (added > 0 && touch_playlist(db_, id, now, false) && tx.commit()) {
            ++playlists_serial_;
            return added;
        }
        return 0;
    }

    std::vector<Store::RemovedTrack> Store::remove_local_playlist_tracks(std::string_view id, std::span<const Track> tracks, int64_t now) {
        if (!db_ || id.empty() || tracks.empty()) {
            return {};
        }
        Txn tx(db_);
        Stmt del(db_, "DELETE FROM local_playlist_tracks WHERE playlist_id = ?1 AND source_id = ?2 AND track_id = ?3 RETURNING position, track_json;");
        if (!tx || !del) {
            return {};
        }
        std::vector<RemovedTrack> removed;
        removed.reserve(tracks.size());
        bool update_cover = false;
        for (const auto &t : tracks) {
            del.reset();
            del.bind_all(id, source_id(t.source, t.instance), t.id);
            int rc;
            while ((rc = sqlite3_step(del.s)) == SQLITE_ROW) {
                auto track = decode_track(del.text_view(1));
                if (!track) {
                    return {};
                }
                update_cover |= !track->cover.empty();
                removed.emplace_back(del.i64(0), std::move(*track));
            }
            if (rc != SQLITE_DONE) {
                return {};
            }
        }
        auto next = next_playlist_position(db_, id);
        if (removed.empty() || !next || !touch_playlist(db_, id, now, update_cover) || !tx.commit()) {
            return {};
        }
        // A sparse tail must be restored before later appends, even when the user removed it in display order.
        if (!std::ranges::is_sorted(removed, {}, &RemovedTrack::position)) {
            std::ranges::sort(removed, {}, &RemovedTrack::position);
        }
        for (auto &row : removed) {
            if (row.position >= *next) {
                row.position = (*next)++;
            }
        }
        ++playlists_serial_;
        return removed;
    }

    bool Store::restore_local_playlist_tracks(std::string_view id, std::span<const RemovedTrack> removed, int64_t now) {
        if (!db_ || id.empty() || removed.empty()) {
            return false;
        }
        Txn tx(db_);
        if (!tx) {
            return false;
        }
        Stmt check(db_, "SELECT EXISTS(SELECT 1 FROM local_playlist_tracks WHERE playlist_id = ?1 AND source_id = ?2 AND track_id = ?3), "
                        "EXISTS(SELECT 1 FROM local_playlist_tracks WHERE playlist_id = ?1 AND position = ?4);");
        Stmt add(db_, "INSERT INTO local_playlist_tracks(playlist_id, position, source_id, track_id, track_json) VALUES(?1, ?2, ?3, ?4, ?5);");
        std::string json;
        bool changed = false, update_cover = false;
        for (const auto &[position, track] : removed) {
            const auto source = source_id(track.source, track.instance);
            if (!check.run(id, source, track.id, position)) {
                return false;
            }
            if (check.i32(0)) {
                continue; // Re-added since the removal. Keep its new position and metadata.
            }
            if (check.i32(1)) {
                // Appends can reuse a removed tail. Move it past both sets of slots without colliding with the primary key.
                Stmt shift(db_, "UPDATE local_playlist_tracks SET position = position - ?2 + "
                                "(SELECT MAX(MAX(position), ?3) + 1 FROM local_playlist_tracks WHERE playlist_id = ?1) "
                                "WHERE playlist_id = ?1 AND position >= ?2;");
                if (!shift.run(id, position, removed.back().position)) {
                    return false;
                }
            }
            if (!add.run(id, position, source, track.id, encode_track(track, json))) {
                return false;
            }
            changed = true;
            update_cover |= !track.cover.empty();
        }
        if (!changed || !touch_playlist(db_, id, now, update_cover) || !tx.commit()) {
            return false;
        }
        ++playlists_serial_;
        return true;
    }

    bool Store::move_local_playlist_track(std::string_view id, int from, int to, int64_t now) {
        if (!db_ || id.empty() || from < 0 || to < 0 || from == to) {
            return false;
        }
        Txn tx(db_);
        if (!tx) {
            return false;
        }
        const auto [lo, hi] = std::minmax(from, to);
        const int64_t count = static_cast<int64_t>(hi) - lo + 1;
        std::vector<int64_t> positions;
        {
            Stmt st(db_, "SELECT position FROM local_playlist_tracks WHERE playlist_id = ?1 ORDER BY position LIMIT ?2 OFFSET ?3;");
            if (!st) {
                return false;
            }
            st.bind_all(id, count, lo);
            while (st.step_row()) {
                positions.push_back(st.i64(0));
            }
        }
        if (std::ssize(positions) != count) {
            return false;
        }
        if (from > to) {
            std::ranges::reverse(positions);
        }
        // Shift affected positions in collision-free order (zero JSON decode/encode).
        Stmt mv(db_, "UPDATE local_playlist_tracks SET position = ?1 WHERE playlist_id = ?2 AND position = ?3;");
        if (!mv.run(-1, id, positions.front())) {
            return false;
        }
        for (auto [prev, next] : positions | std::views::pairwise) {
            if (!mv.run(prev, id, next)) {
                return false;
            }
        }
        // The first song with artwork can follow any number of songs without it.
        Stmt cover(db_, "SELECT cover <> '' FROM local_playlists WHERE id = ?1;");
        if (mv.run(positions.back(), id, -1) && cover.run(id) && touch_playlist(db_, id, now, cover.i32(0)) && tx.commit()) {
            ++playlists_serial_;
            return true;
        }
        return false;
    }

    size_t Store::local_track_count() const {
        Stmt st(db_, "SELECT COUNT(*) FROM local_tracks;");
        return st && st.step_row() ? static_cast<size_t>(st.i64(0)) : 0;
    }

    void Store::load_local_tracks(std::function_ref<void(Track, FileStamp, LocalMeta)> add) const {
        Stmt st(db_, "SELECT track_json, mtime, size, path, album_artist, date, disc, track_no, compilation FROM local_tracks;");
        while (st && st.step_row()) {
            if (auto track = decode_track(st.text_view(0)); track && track->id == st.text_view(3) && track->source == Source::local) {
                LocalMeta meta{
                    .album_artist = st.text(4),
                    .date = st.text(5),
                    .disc = static_cast<uint16_t>(std::clamp(st.i32(6), 0, 65535)),
                    .track_no = static_cast<uint16_t>(std::clamp(st.i32(7), 0, 65535)),
                    .compilation = st.i32(8) != 0,
                };
                add(std::move(*track), {st.i64(1), st.i64(2)}, std::move(meta));
            }
        }
    }

    bool Store::update_local_tracks(std::span<const LocalTrackCache> changed, std::span<const std::string> removed) {
        if (changed.empty() && removed.empty()) {
            return true;
        }
        Txn tx(db_);
        if (!tx) {
            return false;
        }
        Stmt del(db_, "DELETE FROM local_tracks WHERE path = ?1;");
        Stmt up(db_, "INSERT OR REPLACE INTO local_tracks(path, mtime, size, track_json, album_artist, date, disc, track_no, compilation) "
                     "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9);");
        bool ok = del && up;
        for (const auto &path : removed) {
            if (!ok) {
                break;
            }
            ok = del.run(std::string_view(path));
        }
        std::string json_buf;
        for (const auto &[track, stamp, meta] : changed) {
            if (!ok) {
                break;
            }
            ok = up.run(std::string_view(track.id), stamp.mtime, stamp.size, encode_track(track, json_buf), std::string_view(meta.album_artist), std::string_view(meta.date),
                        static_cast<int>(meta.disc), static_cast<int>(meta.track_no), meta.compilation ? 1 : 0);
        }
        return ok && tx.commit();
    }

    void Store::clear_local_tracks() {
        exec("DELETE FROM local_tracks;");
    }

    Store::LyricPref Store::lyric_pref(const Track &track) const {
        LyricPref out;
        if (!db_ || track.id.empty()) {
            return out;
        }
        const std::string sid = source_id(track.source, track.instance);
        Stmt st(db_, "SELECT offset_ms, cand_source_id, cand_track_id FROM track_lyric_prefs WHERE source_id = ?1 AND track_id = ?2;");
        if (st) {
            st.bind_all(std::string_view(sid), std::string_view(track.id));
            if (st.step_row()) {
                out.offset_ms = st.i32(0);
                out.cand_source_id = st.text(1);
                out.cand_track_id = st.text(2);
            }
        }
        return out;
    }

    void Store::set_lyric_offset(const Track &track, int offset_ms) {
        if (!db_ || track.id.empty()) {
            return;
        }
        const LyricPref cur = lyric_pref(track);
        const std::string sid = source_id(track.source, track.instance);
        if (offset_ms == 0 && cur.cand_source_id.empty()) {
            Stmt del(db_, "DELETE FROM track_lyric_prefs WHERE source_id = ?1 AND track_id = ?2;");
            del.run(std::string_view(sid), std::string_view(track.id));
            return;
        }
        Stmt up(db_, "INSERT INTO track_lyric_prefs(source_id, track_id, offset_ms, cand_source_id, cand_track_id) VALUES(?1, ?2, ?3, ?4, ?5) "
                     "ON CONFLICT(source_id, track_id) DO UPDATE SET offset_ms = excluded.offset_ms;");
        up.run(std::string_view(sid), std::string_view(track.id), offset_ms, std::string_view(cur.cand_source_id), std::string_view(cur.cand_track_id));
    }

    void Store::set_lyric_candidate(const Track &track, std::string_view cand_source_id, std::string_view cand_track_id) {
        if (!db_ || track.id.empty()) {
            return;
        }
        const LyricPref cur = lyric_pref(track);
        const std::string sid = source_id(track.source, track.instance);
        if (cur.offset_ms == 0 && cand_source_id.empty()) {
            Stmt del(db_, "DELETE FROM track_lyric_prefs WHERE source_id = ?1 AND track_id = ?2;");
            del.run(std::string_view(sid), std::string_view(track.id));
            return;
        }
        Stmt up(db_, "INSERT INTO track_lyric_prefs(source_id, track_id, offset_ms, cand_source_id, cand_track_id) VALUES(?1, ?2, ?3, ?4, ?5) "
                     "ON CONFLICT(source_id, track_id) DO UPDATE SET cand_source_id = excluded.cand_source_id, cand_track_id = excluded.cand_track_id;");
        up.run(std::string_view(sid), std::string_view(track.id), cur.offset_ms, cand_source_id, cand_track_id);
    }

    std::optional<Quality> Store::track_quality(const Track &track) const {
        if (!db_ || track.id.empty()) {
            return std::nullopt;
        }
        const std::string sid = source_id(track.source, track.instance);
        Stmt st(db_, "SELECT quality FROM track_quality_prefs WHERE source_id = ?1 AND track_id = ?2;");
        if (st) {
            st.bind_all(std::string_view(sid), std::string_view(track.id));
            if (st.step_row()) {
                return parse_quality_level(st.text(0));
            }
        }
        return std::nullopt;
    }

    void Store::set_track_quality(const Track &track, std::optional<Quality> quality) {
        if (!db_ || track.id.empty()) {
            return;
        }
        const std::string sid = source_id(track.source, track.instance);
        if (!quality) {
            Stmt del(db_, "DELETE FROM track_quality_prefs WHERE source_id = ?1 AND track_id = ?2;");
            del.run(std::string_view(sid), std::string_view(track.id));
            return;
        }
        Stmt up(db_, "INSERT INTO track_quality_prefs(source_id, track_id, quality) VALUES(?1, ?2, ?3) "
                     "ON CONFLICT(source_id, track_id) DO UPDATE SET quality = excluded.quality;");
        up.run(std::string_view(sid), std::string_view(track.id), quality_info(*quality).key);
    }

    std::optional<float> Store::track_speed(const Track &track) const {
        if (!db_ || track.id.empty()) {
            return std::nullopt;
        }
        const std::string sid = source_id(track.source, track.instance);
        Stmt st(db_, "SELECT speed FROM track_speed_prefs WHERE source_id = ?1 AND track_id = ?2;");
        if (st) {
            st.bind_all(std::string_view(sid), std::string_view(track.id));
            if (st.step_row()) {
                return static_cast<float>(st.f64(0));
            }
        }
        return std::nullopt;
    }

    void Store::set_track_speed(const Track &track, float speed) {
        if (!db_ || track.id.empty()) {
            return;
        }
        const std::string sid = source_id(track.source, track.instance);
        if (!std::isfinite(speed) || std::abs(speed - 1.f) < 1e-3f) {
            Stmt del(db_, "DELETE FROM track_speed_prefs WHERE source_id = ?1 AND track_id = ?2;");
            del.run(std::string_view(sid), std::string_view(track.id));
            return;
        }
        Stmt up(db_, "INSERT INTO track_speed_prefs(source_id, track_id, speed) VALUES(?1, ?2, ?3) "
                     "ON CONFLICT(source_id, track_id) DO UPDATE SET speed = excluded.speed;");
        up.run(std::string_view(sid), std::string_view(track.id), static_cast<double>(speed));
    }

} // namespace lyren
