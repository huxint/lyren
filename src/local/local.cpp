#include "local/local.hpp"

#include <taglib/audioproperties.h>
#include <taglib/fileref.h>
#include <taglib/tag.h>
#include <taglib/tbytevector.h>
#include <taglib/tpropertymap.h>
#include <taglib/tvariant.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <ranges>
#include <system_error>
#include <unordered_set>

#include "core/crypto.hpp"
#include "core/log.hpp"
#include "core/string_map.hpp"
#include "sys/paths.hpp"

namespace lyren::local {

    namespace {
        std::string ascii_lower(std::string_view s) {
            std::string out(s);
            for (char &c : out) {
                if (c >= 'A' && c <= 'Z') {
                    c = static_cast<char>(c - 'A' + 'a');
                }
            }
            return out;
        }

        std::string ascii_upper(std::string_view s) {
            std::string out(s);
            for (char &c : out) {
                if (c >= 'a' && c <= 'z') {
                    c = static_cast<char>(c - 'a' + 'A');
                }
            }
            return out;
        }

        bool contains_icase(std::string_view haystack, std::string_view needle_lower) {
            if (needle_lower.empty()) {
                return true;
            }
            return ascii_lower(haystack).contains(needle_lower);
        }

        std::filesystem::path normalize_path(const std::filesystem::path &path) {
            std::error_code ec;
            auto canon = std::filesystem::weakly_canonical(path, ec);
            if (!ec) {
                return canon;
            }
            return path.lexically_normal();
        }

        std::string make_artist_id(std::string_view name) {
            return "local_artist:" + std::string(name);
        }

        std::string make_album_id(std::string_view album, std::string_view artist) {
            return std::string("local_album:") + std::string(album) + "\x1f" + std::string(artist);
        }

        std::vector<std::string> split_artist_tag(std::string_view raw) {
            std::vector<std::string> out;
            auto push = [&](std::string_view part) {
                part = trim(part);
                if (!part.empty() && !std::ranges::contains(out, part)) {
                    out.emplace_back(part);
                }
            };
            size_t pos = 0;
            while (pos < raw.size()) {
                size_t sep = raw.find(" / ", pos);
                size_t step = 3;
                if (const size_t semi = raw.find(';', pos); semi != raw.npos && (sep == raw.npos || semi < sep)) {
                    sep = semi;
                    step = 1;
                }
                if (const size_t cn = raw.find("、", pos); cn != raw.npos && (sep == raw.npos || cn < sep)) {
                    sep = cn;
                    step = 3;
                }
                push(sep == raw.npos ? raw.substr(pos) : raw.substr(pos, sep - pos));
                if (sep == raw.npos) {
                    break;
                }
                pos = sep + step;
            }
            return out;
        }

        std::string find_sidecar_cover(const std::filesystem::path &dir) {
            static constexpr std::array<std::string_view, 9> names{
                "cover.jpg", "cover.jpeg", "cover.png", "cover.webp", "folder.jpg", "folder.png", "front.jpg", "front.png", "album.jpg",
            };
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) {
                return {};
            }
            for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
                if (ec || !entry.is_regular_file(ec)) {
                    continue;
                }
                const std::string lower = ascii_lower(entry.path().filename().string());
                if (std::ranges::contains(names, std::string_view{lower})) {
                    return "file://" + normalize_path(entry.path()).string();
                }
            }
            return {};
        }

        std::string extract_embedded_cover(TagLib::File *file, const std::filesystem::path &cover_dir) {
            if (!file || cover_dir.empty()) {
                return {};
            }
            const auto pictures = file->complexProperties("PICTURE");
            for (const auto &pic : pictures) {
                const auto it = pic.find("data");
                if (it == pic.end()) {
                    continue;
                }
                const TagLib::ByteVector bytes = it->second.toByteVector();
                if (bytes.isEmpty()) {
                    continue;
                }
                std::string_view ext = ".jpg";
                if (const auto mime_it = pic.find("mimeType"); mime_it != pic.end()) {
                    const std::string mime = ascii_lower(mime_it->second.toString().to8Bit(true));
                    if (mime.contains("png")) {
                        ext = ".png";
                    } else if (mime.contains("webp")) {
                        ext = ".webp";
                    }
                }
                const std::string_view data_view{bytes.data(), bytes.size()};
                const std::string hash = crypto::md5_hex(data_view);
                std::error_code ec;
                std::filesystem::create_directories(cover_dir, ec);
                const std::filesystem::path out_path = cover_dir / (hash + std::string(ext));
                if (!std::filesystem::exists(out_path, ec)) {
                    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
                    if (!out) {
                        return {};
                    }
                    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                    if (!out) {
                        std::filesystem::remove(out_path, ec);
                        return {};
                    }
                }
                return "file://" + normalize_path(out_path).string();
            }
            return {};
        }

        std::string read_text_file(const std::filesystem::path &path) {
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                return {};
            }
            return {std::istreambuf_iterator<char>(in), {}};
        }

        void collect_audio_files(const std::filesystem::path &root, std::vector<std::filesystem::path> &out, const std::atomic<bool> *cancel) {
            std::error_code ec;
            if (!std::filesystem::exists(root, ec)) {
                return;
            }
            if (std::filesystem::is_regular_file(root, ec)) {
                if (is_supported_audio_file(root)) {
                    out.push_back(normalize_path(root));
                }
                return;
            }
            if (!std::filesystem::is_directory(root, ec)) {
                return;
            }
            auto opts = std::filesystem::directory_options::skip_permission_denied;
            for (std::filesystem::recursive_directory_iterator it(root, opts, ec), end; !ec && it != end; it.increment(ec)) {
                if (cancel && cancel->load(std::memory_order_relaxed)) {
                    return;
                }
                if (it->is_regular_file(ec) && is_supported_audio_file(it->path())) {
                    out.push_back(normalize_path(it->path()));
                }
            }
        }
    } // namespace

    bool is_supported_audio_file(const std::filesystem::path &path) {
        static constexpr std::array<std::string_view, 7> exts{".flac", ".mp3", ".ogg", ".oga", ".m4a", ".mp4", ".aac"};
        const std::string ext = ascii_lower(path.extension().string());
        return std::ranges::contains(exts, std::string_view{ext});
    }

    std::optional<Track> read_local_track(const std::filesystem::path &raw_path, const std::filesystem::path &cover_cache_dir) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(raw_path, ec)) {
            return std::nullopt;
        }
        const std::filesystem::path path = normalize_path(raw_path);
        TagLib::FileRef ref(path.c_str(), true, TagLib::AudioProperties::Fast);
        if (ref.isNull() || !ref.file()) {
            return std::nullopt;
        }
        Track t;
        t.source = Source::local;
        t.id = path.string();

        if (const TagLib::Tag *tag = ref.tag()) {
            t.title = std::string(trim(tag->title().to8Bit(true)));
            t.album = std::string(trim(tag->album().to8Bit(true)));
        }
        if (t.title.empty()) {
            t.title = path.stem().string();
        }

        std::vector<std::string> artist_names;
        const TagLib::PropertyMap props = ref.file()->properties();
        if (const auto it = props.find("ARTIST"); it != props.end()) {
            for (const auto &v : it->second) {
                for (auto &part : split_artist_tag(v.to8Bit(true))) {
                    if (!std::ranges::contains(artist_names, part)) {
                        artist_names.push_back(std::move(part));
                    }
                }
            }
        }
        if (artist_names.empty() && ref.tag()) {
            artist_names = split_artist_tag(ref.tag()->artist().to8Bit(true));
        }
        for (const auto &name : artist_names) {
            if (!t.artist.empty()) {
                t.artist += " / ";
            }
            t.artist += name;
            t.artists.push_back({make_artist_id(name), name});
        }
        if (!t.artists.empty()) {
            t.artist_id = t.artists.front().id;
        }
        if (!t.album.empty()) {
            std::string album_artist = t.artists.empty() ? std::string{} : t.artists.front().name;
            if (const auto it = props.find("ALBUMARTIST"); it != props.end() && !it->second.isEmpty()) {
                if (const auto aa = trim(it->second.front().to8Bit(true)); !aa.empty()) {
                    album_artist = std::string(aa);
                }
            }
            t.album_id = make_album_id(t.album, album_artist);
        }
        if (const TagLib::AudioProperties *audio = ref.audioProperties()) {
            t.duration = std::max(0, audio->lengthInSeconds());
        }

        const std::filesystem::path cache_dir = cover_cache_dir.empty() ? (paths::cache_dir() / "local-covers") : cover_cache_dir;
        t.cover = extract_embedded_cover(ref.file(), cache_dir);
        if (t.cover.empty()) {
            t.cover = find_sidecar_cover(path.parent_path());
        }
        return t;
    }

    std::vector<LyricLine> read_local_lyrics(const std::filesystem::path &audio_path) {
        std::error_code ec;
        for (std::string_view ext : {".lrc", ".LRC"}) {
            std::filesystem::path lrc = audio_path;
            lrc.replace_extension(ext);
            if (std::filesystem::is_regular_file(lrc, ec)) {
                auto lines = parse_timed_lrc(read_text_file(lrc));
                if (!lines.empty()) {
                    return lines;
                }
            }
        }
        TagLib::FileRef ref(audio_path.c_str(), false);
        if (!ref.isNull() && ref.file()) {
            const TagLib::PropertyMap props = ref.file()->properties();
            for (const char *key : {"LYRICS", "UNSYNCEDLYRICS", "USLT"}) {
                if (const auto it = props.find(key); it != props.end() && !it->second.isEmpty()) {
                    auto lines = parse_timed_lrc(it->second.front().to8Bit(true));
                    if (!lines.empty()) {
                        return lines;
                    }
                }
            }
        }
        return {};
    }

    LocalProvider::LocalProvider(Loop &loop, Store *store, std::filesystem::path cover_dir)
    : loop_(loop),
      store_(store),
      cover_dir_(cover_dir.empty() ? (paths::cache_dir() / "local-covers") : std::move(cover_dir)) {
        capabilities.accounts = false;
        capabilities.library = true;
        capabilities.search = {true, true, true, false, false};
        if (store_) {
            std::vector<Track> cached;
            for (auto &entry : store_->local_tracks()) {
                cached.push_back(std::move(entry.track));
            }
            if (!cached.empty()) {
                rebuild_index(std::move(cached));
            }
        }
    }

    LocalProvider::~LocalProvider() {
        alive_->store(false, std::memory_order_release);
        cancel_scan();
    }

    void LocalProvider::cancel_scan() {
        if (cancel_flag_) {
            cancel_flag_->store(true, std::memory_order_release);
        }
        if (scan_thread_.joinable()) {
            scan_thread_.join();
        }
        cancel_flag_.reset();
        scanning_ = false;
    }

    void LocalProvider::set_folders(std::vector<std::string> folders) {
        std::vector<std::string> cleaned;
        for (const auto &raw : folders) {
            std::string_view v = trim(raw);
            if (v.empty()) {
                continue;
            }
            std::string path_str(v);
            if (path_str.starts_with("~/")) {
                if (const char *home = std::getenv("HOME")) {
                    path_str = std::string(home) + path_str.substr(1);
                }
            }
            std::string norm = normalize_path(path_str).string();
            if (!std::ranges::contains(cleaned, norm)) {
                cleaned.push_back(std::move(norm));
            }
        }
        if (cleaned == folders_ && (scanning_ || !tracks_.empty() || cleaned.empty())) {
            return;
        }
        folders_ = std::move(cleaned);
        rescan();
    }

    void LocalProvider::rescan() {
        cancel_scan();
        const uint64_t gen = ++scan_gen_;
        if (folders_.empty()) {
            rebuild_index({});
            if (store_) {
                store_->sync_local_tracks({});
            }
            if (on_change) {
                on_change();
            }
            return;
        }
        scanning_ = true;
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        cancel_flag_ = cancel;

        // Snapshot existing SQLite cache on the main thread to avoid cross-thread SQLite contention.
        StringMap<Store::LocalTrackCache> prev_cache;
        if (store_) {
            for (auto &c : store_->local_tracks()) {
                std::string k = c.path;
                prev_cache.emplace(std::move(k), std::move(c));
            }
        }
        auto folders = folders_;
        auto cover_dir = cover_dir_;
        auto alive = alive_;

        scan_thread_ = std::thread([this, gen, folders = std::move(folders), cover_dir = std::move(cover_dir), prev_cache = std::move(prev_cache), cancel = std::move(cancel),
                                    alive = std::move(alive)]() mutable {
            std::vector<std::filesystem::path> files;
            for (const auto &dir : folders) {
                collect_audio_files(dir, files, cancel.get());
                if (cancel->load(std::memory_order_relaxed)) {
                    return;
                }
            }
            std::ranges::sort(files);
            files.erase(std::ranges::unique(files).begin(), files.end());

            ScanResult res{.gen = gen};
            res.tracks.reserve(files.size());
            res.cache.reserve(files.size());

            for (const auto &file : files) {
                if (cancel->load(std::memory_order_relaxed)) {
                    return;
                }
                std::error_code ec;
                const auto fsize = static_cast<int64_t>(std::filesystem::file_size(file, ec));
                if (ec) {
                    continue;
                }
                const auto ftime = std::filesystem::last_write_time(file, ec);
                if (ec) {
                    continue;
                }
                const int64_t mtime = std::chrono::duration_cast<std::chrono::seconds>(ftime.time_since_epoch()).count();
                const std::string key = file.string();
                if (auto it = prev_cache.find(key); it != prev_cache.end() && it->second.mtime == mtime && it->second.size == fsize) {
                    Track t = it->second.track;
                    // Re-verify sidecar/cached cover still exists.
                    bool cover_ok = true;
                    if (t.cover.starts_with("file://")) {
                        cover_ok = std::filesystem::exists(t.cover.substr(7), ec);
                    }
                    if (cover_ok) {
                        res.tracks.push_back(t);
                        res.cache.push_back({key, mtime, fsize, std::move(t)});
                        continue;
                    }
                }
                if (auto t = read_local_track(file, cover_dir)) {
                    res.tracks.push_back(*t);
                    res.cache.push_back({key, mtime, fsize, std::move(*t)});
                }
            }
            if (cancel->load(std::memory_order_relaxed)) {
                return;
            }
            loop_.post([this, alive, res = std::move(res)]() mutable {
                if (!alive->load(std::memory_order_acquire) || res.gen != scan_gen_) {
                    return;
                }
                scanning_ = false;
                if (store_) {
                    store_->sync_local_tracks(res.cache);
                }
                rebuild_index(std::move(res.tracks));
                log::info("local library: {} tracks, {} albums, {} artists", tracks_.size(), albums_.size(), artists_.size());
                if (on_change) {
                    on_change();
                }
            });
        });
    }

    void LocalProvider::rebuild_index(std::vector<Track> tracks) {
        std::ranges::sort(tracks, [](const Track &a, const Track &b) {
            if (a.artist != b.artist) {
                return a.artist < b.artist;
            }
            if (a.album != b.album) {
                return a.album < b.album;
            }
            return a.title < b.title;
        });
        tracks_ = std::move(tracks);
        albums_.clear();
        artists_.clear();
        album_tracks_.clear();
        artist_tracks_.clear();
        artist_albums_.clear();
        track_by_id_.clear();

        StringMap<size_t> album_idx;
        StringMap<size_t> artist_idx;

        for (size_t i = 0; i < tracks_.size(); ++i) {
            const Track &t = tracks_[i];
            track_by_id_[t.id] = i;

            if (!t.album.empty() && !t.album_id.empty()) {
                auto [it, inserted] = album_idx.emplace(t.album_id, albums_.size());
                if (inserted) {
                    albums_.push_back(Card{
                        .kind = CardKind::album,
                        .source = Source::local,
                        .id = t.album_id,
                        .title = t.album,
                        .subtitle = t.artist,
                        .cover = t.cover,
                        .count = 0,
                        .count_kind = Card::Count::songs,
                    });
                }
                Card &alb = albums_[it->second];
                ++alb.count;
                if (alb.cover.empty() && !t.cover.empty()) {
                    alb.cover = t.cover;
                }
                album_tracks_[t.album_id].push_back(i);
            }

            const auto arts = track_artists(t);
            for (const auto &a : arts) {
                const std::string aid = a.id.empty() ? make_artist_id(a.name) : a.id;
                auto [it, inserted] = artist_idx.emplace(aid, artists_.size());
                if (inserted) {
                    artists_.push_back(Card{
                        .kind = CardKind::artist,
                        .source = Source::local,
                        .id = aid,
                        .title = a.name,
                        .cover = t.cover,
                        .count = 0,
                        .count_kind = Card::Count::songs,
                    });
                }
                Card &art = artists_[it->second];
                ++art.count;
                if (art.cover.empty() && !t.cover.empty()) {
                    art.cover = t.cover;
                }
                artist_tracks_[aid].push_back(i);
                if (!t.album_id.empty()) {
                    if (auto ait = album_idx.find(t.album_id); ait != album_idx.end()) {
                        auto &albs = artist_albums_[aid];
                        if (!std::ranges::contains(albs, ait->second)) {
                            albs.push_back(ait->second);
                        }
                    }
                }
            }
        }

        std::ranges::sort(albums_, {}, &Card::title);
        std::ranges::sort(artists_, {}, &Card::title);
        // Re-map artist_albums_ indices after sorting albums_.
        album_idx.clear();
        for (size_t i = 0; i < albums_.size(); ++i) {
            album_idx[albums_[i].id] = i;
        }
        artist_albums_.clear();
        for (const auto &[aid, indices] : artist_tracks_) {
            auto &albs = artist_albums_[aid];
            for (size_t ti : indices) {
                if (const auto &albid = tracks_[ti].album_id; !albid.empty()) {
                    if (auto it = album_idx.find(albid); it != album_idx.end() && !std::ranges::contains(albs, it->second)) {
                        albs.push_back(it->second);
                    }
                }
            }
        }
        ++serial_;
    }

    std::vector<Track> LocalProvider::resolve_paths(std::span<const std::string> paths) const {
        std::vector<std::filesystem::path> files;
        for (const auto &raw : paths) {
            std::string_view v = trim(raw);
            if (v.starts_with("file://")) {
                v.remove_prefix(7);
            }
            if (v.empty()) {
                continue;
            }
            collect_audio_files(std::filesystem::path(v), files, nullptr);
        }
        std::vector<Track> out;
        std::unordered_set<std::string> seen;
        out.reserve(files.size());
        for (const auto &f : files) {
            const std::string key = f.string();
            if (!seen.insert(key).second) {
                continue;
            }
            if (auto it = track_by_id_.find(key); it != track_by_id_.end()) {
                out.push_back(tracks_[it->second]);
            } else if (auto t = read_local_track(f, cover_dir_)) {
                out.push_back(std::move(*t));
            }
        }
        return out;
    }

    Task<Result<Batch>> LocalProvider::search(std::string query, SearchKind kind, int offset, int limit) {
        Batch page;
        const std::string needle = ascii_lower(trim(query));
        if (kind == SearchKind::tracks) {
            std::vector<Track> matches;
            for (const auto &t : tracks_) {
                if (contains_icase(t.title, needle) || contains_icase(t.artist, needle) || contains_icase(t.album, needle)) {
                    matches.push_back(t);
                }
            }
            page.total = static_cast<int>(matches.size());
            const size_t start = static_cast<size_t>(std::max(0, offset));
            const size_t end = std::min(matches.size(), start + static_cast<size_t>(std::max(0, limit)));
            for (size_t i = start; i < end; ++i) {
                page.tracks.push_back(std::move(matches[i]));
            }
            page.next_offset = end < matches.size() ? static_cast<int>(end) : -1;
        } else if (kind == SearchKind::albums || kind == SearchKind::artists) {
            const auto &src = kind == SearchKind::albums ? albums_ : artists_;
            std::vector<Card> matches;
            for (const auto &c : src) {
                if (contains_icase(c.title, needle) || contains_icase(c.subtitle, needle)) {
                    matches.push_back(c);
                }
            }
            page.total = static_cast<int>(matches.size());
            const size_t start = static_cast<size_t>(std::max(0, offset));
            const size_t end = std::min(matches.size(), start + static_cast<size_t>(std::max(0, limit)));
            for (size_t i = start; i < end; ++i) {
                page.cards.push_back(std::move(matches[i]));
            }
            page.next_offset = end < matches.size() ? static_cast<int>(end) : -1;
        }
        co_return page;
    }

    Task<Result<Stream>> LocalProvider::stream(Track track, Quality) {
        std::error_code ec;
        const std::filesystem::path p(track.id);
        if (track.id.empty() || !std::filesystem::is_regular_file(p, ec)) {
            co_return std::unexpected("Local audio file not found");
        }
        std::string ext = p.extension().string();
        if (ext.starts_with('.')) {
            ext.erase(0, 1);
        }
        co_return Stream{.url = "file://" + track.id, .level = ascii_upper(ext)};
    }

    Task<Result<std::vector<LyricLine>>> LocalProvider::lyrics(Track track) {
        co_return read_local_lyrics(track.id);
    }

    Task<Result<std::vector<Track>>> LocalProvider::tracks(Card card) {
        std::vector<Track> out;
        if (card.kind == CardKind::album) {
            if (auto it = album_tracks_.find(card.id); it != album_tracks_.end()) {
                out.reserve(it->second.size());
                for (size_t idx : it->second) {
                    out.push_back(tracks_[idx]);
                }
            }
        } else if (card.kind == CardKind::artist) {
            if (auto it = artist_tracks_.find(card.id); it != artist_tracks_.end()) {
                out.reserve(it->second.size());
                for (size_t idx : it->second) {
                    out.push_back(tracks_[idx]);
                }
            }
        }
        co_return out;
    }

    Task<Result<Track>> LocalProvider::track_detail(std::string id) {
        if (auto it = track_by_id_.find(id); it != track_by_id_.end()) {
            co_return tracks_[it->second];
        }
        if (auto t = read_local_track(id, cover_dir_)) {
            co_return *t;
        }
        co_return std::unexpected("Local audio file not found");
    }

    Task<Result<AlbumInfo>> LocalProvider::album(std::string id) {
        auto it = std::ranges::find(albums_, id, &Card::id);
        if (it == albums_.end()) {
            co_return std::unexpected("Album not found");
        }
        AlbumInfo info;
        if (auto tit = album_tracks_.find(id); tit != album_tracks_.end()) {
            info.tracks.reserve(tit->second.size());
            for (size_t idx : tit->second) {
                info.tracks.push_back(tracks_[idx]);
            }
            if (!info.tracks.empty()) {
                info.artist = info.tracks.front().artist;
                info.artist_id = info.tracks.front().artist_id;
            }
        }
        co_return info;
    }

    Task<Result<ArtistInfo>> LocalProvider::artist(std::string id) {
        auto it = std::ranges::find(artists_, id, &Card::id);
        if (it == artists_.end()) {
            co_return std::unexpected("Artist not found");
        }
        ArtistInfo info{.name = it->title, .avatar = it->cover};
        if (auto sit = artist_tracks_.find(id); sit != artist_tracks_.end()) {
            info.songs = static_cast<int>(sit->second.size());
        }
        if (auto ait = artist_albums_.find(id); ait != artist_albums_.end()) {
            info.albums = static_cast<int>(ait->second.size());
        }
        co_return info;
    }

    Task<Result<Batch>> LocalProvider::artist_songs(std::string id, int offset) {
        Batch b;
        if (auto it = artist_tracks_.find(id); it != artist_tracks_.end()) {
            b.total = static_cast<int>(it->second.size());
            const size_t start = static_cast<size_t>(std::max(0, offset));
            const size_t end = std::min(it->second.size(), start + 100);
            for (size_t i = start; i < end; ++i) {
                b.tracks.push_back(tracks_[it->second[i]]);
            }
            b.next_offset = end < it->second.size() ? static_cast<int>(end) : -1;
        }
        co_return b;
    }

    Task<Result<Batch>> LocalProvider::artist_albums(std::string id, int offset) {
        Batch b;
        if (auto it = artist_albums_.find(id); it != artist_albums_.end()) {
            b.total = static_cast<int>(it->second.size());
            const size_t start = static_cast<size_t>(std::max(0, offset));
            const size_t end = std::min(it->second.size(), start + 50);
            for (size_t i = start; i < end; ++i) {
                b.cards.push_back(albums_[it->second[i]]);
            }
            b.next_offset = end < it->second.size() ? static_cast<int>(end) : -1;
        }
        co_return b;
    }

} // namespace lyren::local
