#include "app/model/local_playlists.hpp"

#include <glaze/glaze.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <unordered_set>

#include "app/model/matcher.hpp"
#include "app/store.hpp"
#include "core/string_map.hpp"
#include "local/local.hpp"

namespace lyren {

    namespace {
        struct ExportedPlaylist {
            int version = 1;
            std::string name;
            std::vector<Track> tracks;
        };

        struct LooseImportItem {
            std::optional<std::string> title, name, artist, singer, url, path;
            std::optional<int> duration;
        };

        struct LooseImportDoc {
            std::optional<std::string> name, title;
            std::optional<std::vector<LooseImportItem>> tracks, songs;
        };

        std::string_view next_line(std::string_view &text) {
            const size_t nl = text.find('\n');
            std::string_view line = nl == text.npos ? text : text.substr(0, nl);
            if (line.ends_with('\r')) {
                line.remove_suffix(1);
            }
            text = nl == text.npos ? std::string_view{} : text.substr(nl + 1);
            return line;
        }

        std::pair<std::string, std::string> split_title_artist(std::string_view line) {
            line = trim(line);
            for (std::string_view sep : {" - ", " — ", " – ", "\t"}) {
                if (const size_t at = line.find(sep); at != line.npos) {
                    const std::string_view left = trim(line.substr(0, at));
                    const std::string_view right = trim(line.substr(at + sep.size()));
                    if (!left.empty() && !right.empty()) {
                        return {std::string(left), std::string(right)};
                    }
                }
            }
            return {std::string(line), {}};
        }

        std::string resolve_local_candidate(std::string_view raw, const std::filesystem::path &base_dir) {
            std::string_view v = trim(raw);
            if (v.starts_with("file://")) {
                v.remove_prefix(7);
            }
            if (v.empty()) {
                return {};
            }
            std::filesystem::path p(v);
            if (p.is_relative() && !base_dir.empty()) {
                p = base_dir / p;
            }
            std::error_code ec;
            if (std::filesystem::is_regular_file(p, ec) && local::is_supported_audio_file(p)) {
                auto canon = std::filesystem::weakly_canonical(p, ec);
                return ec ? p.lexically_normal().string() : canon.string();
            }
            return {};
        }

        std::string sanitize_single_line(std::string_view s) {
            std::string out;
            out.reserve(s.size());
            for (char c : s) {
                out.push_back(c == '\r' || c == '\n' ? ' ' : c);
            }
            return out;
        }
    } // namespace

    std::string export_playlist_m3u8(std::string_view name, std::span<const Track> tracks) {
        std::string out = "#EXTM3U\n";
        if (!trim(name).empty()) {
            out += "#PLAYLIST:";
            out += sanitize_single_line(trim(name));
            out += '\n';
        }
        for (const auto &t : tracks) {
            const int dur = t.duration > 0 ? t.duration : -1;
            const std::string label = t.artist.empty() ? sanitize_single_line(t.title) : sanitize_single_line(t.artist) + " - " + sanitize_single_line(t.title);
            std::format_to(std::back_inserter(out), "#EXTINF:{},{}\n", dur, label);
            std::string json;
            if (!glz::write_json(t, json)) {
                out += "#EXT-X-LYREN-TRACK:";
                out += json;
                out += '\n';
            }
            if (t.source == Source::local) {
                out += t.id;
            } else if (std::string url = share_url(t); !url.empty()) {
                out += url;
            } else {
                std::format_to(std::back_inserter(out), "lyren://track/{}/{}", source_id(t.source, t.instance), t.id);
            }
            out += '\n';
        }
        return out;
    }

    std::string export_playlist_json(std::string_view name, std::span<const Track> tracks) {
        ExportedPlaylist doc{
            .version = 1,
            .name = std::string(name),
            .tracks = {tracks.begin(), tracks.end()},
        };
        std::string out;
        static_cast<void>(glz::write<glz::opts{.prettify = true}>(doc, out));
        return out;
    }

    std::string export_playlist_text(std::span<const Track> tracks) {
        std::string out;
        for (const auto &t : tracks) {
            if (!out.empty()) {
                out += '\n';
            }
            out += sanitize_single_line(t.title);
            if (!t.artist.empty()) {
                out += " - ";
                out += sanitize_single_line(t.artist);
            }
        }
        return out;
    }

    ParsedImport parse_playlist_import(std::string_view content, PlaylistFormat format, const std::filesystem::path &base_dir) {
        if (content.starts_with("\xEF\xBB\xBF")) {
            content.remove_prefix(3);
        }
        const std::string_view trimmed = trim(content);
        if (trimmed.empty()) {
            return {};
        }

        if (format == PlaylistFormat::auto_detect) {
            if (trimmed.starts_with('{') || trimmed.starts_with('[')) {
                format = PlaylistFormat::json;
            } else if (trimmed.starts_with("#EXTM3U") || trimmed.contains("#EXTINF:") || trimmed.contains("#EXT-X-LYREN-TRACK:")) {
                format = PlaylistFormat::m3u8;
            } else {
                format = PlaylistFormat::text;
            }
        }

        ParsedImport result;

        if (format == PlaylistFormat::json) {
            ExportedPlaylist strict;
            if (!glz::read<glz::opts{.error_on_unknown_keys = false}>(strict, trimmed) && !strict.tracks.empty()) {
                result.name = std::move(strict.name);
                bool all_full = true;
                for (const auto &t : strict.tracks) {
                    if (t.id.empty() || !valid_source(t.source)) {
                        all_full = false;
                        break;
                    }
                }
                if (all_full) {
                    result.entries.reserve(strict.tracks.size());
                    for (auto &t : strict.tracks) {
                        result.entries.push_back(ImportEntry{.track = std::move(t)});
                    }
                    return result;
                }
            }
            std::vector<Track> track_array;
            if (!glz::read<glz::opts{.error_on_unknown_keys = false}>(track_array, trimmed) && !track_array.empty() && std::ranges::all_of(track_array, [](const Track &t) {
                    return !t.id.empty() && valid_source(t.source);
                })) {
                result.entries.reserve(track_array.size());
                for (auto &t : track_array) {
                    result.entries.push_back(ImportEntry{.track = std::move(t)});
                }
                return result;
            }
            auto push_loose = [&](const LooseImportItem &item) {
                ImportEntry e;
                if (item.url) {
                    e.link = parse_share_url(*item.url);
                }
                if (item.path) {
                    e.local_path = resolve_local_candidate(*item.path, base_dir);
                }
                e.title = item.title ? *item.title : item.name.value_or("");
                e.artist = item.artist ? *item.artist : item.singer.value_or("");
                e.duration = item.duration.value_or(0);
                if (e.link || !e.local_path.empty() || !trim(e.title).empty()) {
                    result.entries.push_back(std::move(e));
                }
            };
            LooseImportDoc loose;
            if (!glz::read<glz::opts{.error_on_unknown_keys = false}>(loose, trimmed)) {
                result.name = loose.name ? *loose.name : loose.title.value_or("");
                if (loose.tracks) {
                    for (const auto &item : *loose.tracks) {
                        push_loose(item);
                    }
                }
                if (loose.songs) {
                    for (const auto &item : *loose.songs) {
                        push_loose(item);
                    }
                }
                return result;
            }
            std::vector<LooseImportItem> loose_arr;
            if (!glz::read<glz::opts{.error_on_unknown_keys = false}>(loose_arr, trimmed)) {
                for (const auto &item : loose_arr) {
                    push_loose(item);
                }
            }
            return result;
        }

        if (format == PlaylistFormat::m3u8) {
            std::string_view rest = content;
            ImportEntry pending;
            bool has_pending = false;
            auto flush_pending = [&] {
                if (has_pending && (pending.track || pending.link || !pending.local_path.empty() || !pending.title.empty())) {
                    result.entries.push_back(std::move(pending));
                }
                pending = {};
                has_pending = false;
            };
            while (!rest.empty()) {
                const std::string_view line = trim(next_line(rest));
                if (line.empty()) {
                    continue;
                }
                if (line.starts_with("#PLAYLIST:")) {
                    result.name = std::string(trim(line.substr(10)));
                    continue;
                }
                if (line.starts_with("#EXTINF:")) {
                    flush_pending();
                    has_pending = true;
                    std::string_view body = line.substr(8);
                    const size_t comma = body.find(',');
                    if (comma != body.npos) {
                        int dur = 0;
                        std::string_view dstr = trim(body.substr(0, comma));
                        if (std::from_chars(dstr.data(), dstr.data() + dstr.size(), dur).ec == std::errc{} && dur > 0) {
                            pending.duration = dur;
                        }
                        // M3U8 convention is "Artist - Title" after #EXTINF.
                        auto [first, second] = split_title_artist(body.substr(comma + 1));
                        if (!second.empty()) {
                            pending.artist = std::move(first);
                            pending.title = std::move(second);
                        } else {
                            pending.title = std::move(first);
                        }
                    }
                    continue;
                }
                if (line.starts_with("#EXT-X-LYREN-TRACK:")) {
                    Track t;
                    if (!glz::read<glz::opts{.error_on_unknown_keys = false}>(t, line.substr(19)) && !t.id.empty() && valid_source(t.source)) {
                        pending.track = std::move(t);
                        has_pending = true;
                    }
                    continue;
                }
                if (line.starts_with('#')) {
                    continue;
                }
                has_pending = true;
                if (auto link = parse_share_url(line); link && link->kind == ShareLink::Kind::song) {
                    pending.link = std::move(*link);
                } else if (auto local_file = resolve_local_candidate(line, base_dir); !local_file.empty()) {
                    pending.local_path = std::move(local_file);
                } else if (pending.title.empty() && !line.starts_with("lyren://")) {
                    const std::filesystem::path p(line);
                    pending.title = p.stem().string();
                }
                flush_pending();
            }
            flush_pending();
            return result;
        }

        // Plain text: one track per line (URL, local file path, or "Title - Artist").
        std::string_view rest = content;
        while (!rest.empty()) {
            const std::string_view line = trim(next_line(rest));
            if (line.empty() || line.starts_with('#')) {
                continue;
            }
            ImportEntry e;
            if (auto link = parse_share_url(line); link && link->kind == ShareLink::Kind::song) {
                e.link = std::move(*link);
            } else if (auto local_file = resolve_local_candidate(line, base_dir); !local_file.empty()) {
                e.local_path = std::move(local_file);
            } else {
                auto [a, b] = split_title_artist(line);
                e.title = std::move(a);
                e.artist = std::move(b);
            }
            result.entries.push_back(std::move(e));
        }
        return result;
    }

    Task<std::vector<Track>> resolve_import_entries(Env &env, std::vector<ImportEntry> entries, std::optional<SourceKey> preferred_target,
                                                    std::move_only_function<void(const MigrationProgress &)> on_progress, std::shared_ptr<std::atomic<bool>> cancel) {
        std::vector<Track> out;
        std::unordered_set<std::string> seen;
        MigrationProgress prog{.total = entries.size(), .running = true};
        auto emit = [&] {
            if (on_progress) {
                on_progress(prog);
            }
        };
        emit();

        auto search_order = [&]() {
            std::vector<SourceKey> order;
            if (preferred_target) {
                order.push_back(*preferred_target);
                return order;
            }
            for (const auto &entry : env.providers.entries()) {
                if (entry.source == Source::local) {
                    continue;
                }
                if (entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                    order.push_back({entry.source, entry.instance});
                }
            }
            std::ranges::stable_partition(order, [&](const SourceKey &k) {
                return env.signed_in(k.source, k.instance);
            });
            return order;
        }();

        auto match_across = [&](const Track &query_track) -> Task<std::optional<Track>> {
            for (const auto &sk : search_order) {
                if (auto m = co_await find_best_match(env, query_track, sk)) {
                    co_return m;
                }
            }
            co_return std::nullopt;
        };

        for (const auto &entry : entries) {
            if (cancel && cancel->load(std::memory_order_relaxed)) {
                break;
            }
            prog.current = entry.track ? entry.track->title : !entry.title.empty() ? entry.title : entry.local_path;
            emit();

            std::optional<Track> resolved;
            if (entry.track) {
                const bool same_target = !preferred_target || (entry.track->source == preferred_target->source && entry.track->instance == preferred_target->instance);
                if (same_target) {
                    resolved = *entry.track;
                } else {
                    resolved = co_await find_best_match(env, *entry.track, *preferred_target);
                }
            } else if (!entry.local_path.empty()) {
                if (auto local_t = local::read_local_track(entry.local_path)) {
                    if (!preferred_target || preferred_target->source == Source::local) {
                        resolved = std::move(*local_t);
                    } else {
                        resolved = co_await find_best_match(env, *local_t, *preferred_target);
                    }
                }
            } else if (entry.link && entry.link->kind == ShareLink::Kind::song) {
                if (Provider *p = env.providers.find(entry.link->source)) {
                    if (auto detail = co_await p->track_detail(entry.link->id)) {
                        const bool same_target = !preferred_target || (detail->source == preferred_target->source && detail->instance == preferred_target->instance);
                        resolved = same_target ? std::optional<Track>(std::move(*detail)) : co_await find_best_match(env, *detail, *preferred_target);
                    }
                }
            } else if (!trim(entry.title).empty()) {
                Track query{.title = entry.title, .artist = entry.artist, .duration = static_cast<uint32_t>(std::max(0, entry.duration)), .source = Source::local};
                resolved = co_await match_across(query);
                // Plain text lines may be written as either "Title - Artist" or "Artist - Title".
                if (!resolved && !entry.artist.empty()) {
                    Track swapped{.title = entry.artist, .artist = entry.title, .duration = static_cast<uint32_t>(std::max(0, entry.duration)), .source = Source::local};
                    resolved = co_await match_across(swapped);
                }
            }

            if (resolved && seen.insert(key(*resolved)).second) {
                out.push_back(std::move(*resolved));
                ++prog.matched;
            } else {
                ++prog.skipped;
            }
            ++prog.done;
            emit();
        }

        prog.running = false;
        prog.current.clear();
        emit();
        co_return out;
    }

    LocalPlaylists::LocalPlaylists(Env &env)
    : env_(env) {}

    void LocalPlaylists::refresh_if_needed() const {
        if (!env_.store) {
            cards_.clear();
            return;
        }
        const uint64_t s = env_.store->playlists_serial();
        if (s == cached_serial_) {
            return;
        }
        cached_serial_ = s;
        cards_.clear();
        for (const auto &pl : env_.store->local_playlists()) {
            cards_.push_back(Card{
                .kind = CardKind::playlist,
                .source = Source::local,
                .id = card_id(pl.id),
                .title = pl.name,
                .cover = pl.cover,
                .count = pl.track_count,
                .count_kind = Card::Count::songs,
                .owned = true,
            });
        }
    }

    void LocalPlaylists::notify() {
        cached_serial_ = 0;
        refresh_if_needed();
        if (on_change) {
            on_change();
        }
        env_.redraw();
    }

    const std::vector<Card> &LocalPlaylists::cards() const {
        refresh_if_needed();
        return cards_;
    }

    std::optional<Card> LocalPlaylists::card(std::string_view id) const {
        const std::string cid = card_id(id);
        for (const auto &c : cards()) {
            if (c.id == cid) {
                return c;
            }
        }
        return std::nullopt;
    }

    std::vector<Track> LocalPlaylists::tracks(std::string_view id) const {
        return env_.store ? env_.store->local_playlist_tracks(raw_id(id)) : std::vector<Track>{};
    }

    std::string LocalPlaylists::create(std::string_view name, std::span<const Track> initial) {
        if (!env_.store) {
            return {};
        }
        std::string id = env_.store->create_local_playlist(name, initial);
        if (!id.empty()) {
            notify();
        }
        return id;
    }

    bool LocalPlaylists::rename(std::string_view id, std::string_view name) {
        if (!env_.store || !env_.store->rename_local_playlist(raw_id(id), name)) {
            return false;
        }
        notify();
        return true;
    }

    bool LocalPlaylists::remove(std::string_view id) {
        if (!env_.store || !env_.store->delete_local_playlist(raw_id(id))) {
            return false;
        }
        notify();
        return true;
    }

    int LocalPlaylists::add_tracks(std::string_view id, std::span<const Track> tracks) {
        if (!env_.store) {
            return 0;
        }
        const int added = env_.store->add_local_playlist_tracks(raw_id(id), tracks);
        if (added > 0) {
            notify();
        }
        return added;
    }

    int LocalPlaylists::remove_tracks(std::string_view id, std::span<const Track> tracks) {
        if (!env_.store) {
            return 0;
        }
        const int removed = env_.store->remove_local_playlist_tracks(raw_id(id), tracks);
        if (removed > 0) {
            notify();
        }
        return removed;
    }

    bool LocalPlaylists::move_track(std::string_view id, int from, int to) {
        if (!env_.store) {
            return false;
        }
        auto list = env_.store->local_playlist_tracks(raw_id(id));
        const int n = static_cast<int>(list.size());
        if (from < 0 || from >= n || to < 0 || to >= n || from == to) {
            return false;
        }
        if (from < to) {
            std::rotate(list.begin() + from, list.begin() + from + 1, list.begin() + to + 1);
        } else {
            std::rotate(list.begin() + to, list.begin() + from, list.begin() + from + 1);
        }
        if (!env_.store->replace_local_playlist_tracks(raw_id(id), list)) {
            return false;
        }
        notify();
        return true;
    }

    bool LocalPlaylists::replace_tracks(std::string_view id, std::span<const Track> tracks) {
        if (!env_.store || !env_.store->replace_local_playlist_tracks(raw_id(id), tracks)) {
            return false;
        }
        notify();
        return true;
    }

} // namespace lyren
