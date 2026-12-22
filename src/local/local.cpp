#include "local/local.hpp"

#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <taglib/audioproperties.h>
#include <taglib/fileref.h>
#include <taglib/tag.h>
#include <taglib/tbytevector.h>
#include <taglib/tfilestream.h>
#include <taglib/tpropertymap.h>
#include <taglib/tvariant.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <numeric>
#include <ranges>
#include <system_error>
#include <tuple>
#include <utility>

#include "core/crypto.hpp"
#include "core/log.hpp"
#include "core/string_map.hpp"
#include "sys/paths.hpp"

namespace lyren::local {

    namespace {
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
            return std::format("local_album:{}:{}:{}", album.size(), album, artist);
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

        bool equals_ci(std::string_view a, std::string_view b) {
            return a.size() == b.size() && std::ranges::equal(a, b, [](unsigned char x, unsigned char y) {
                       return ascii_fold(x) == ascii_fold(y);
                   });
        }

        constexpr std::array<std::string_view, 9> sidecar_cover_names{
            "cover.jpg", "cover.jpeg", "cover.png", "cover.webp", "folder.jpg", "folder.png", "front.jpg", "front.png", "album.jpg",
        };

        bool is_sidecar_cover_name(std::string_view filename) {
            return std::ranges::any_of(sidecar_cover_names, [&](std::string_view name) {
                return equals_ci(filename, name);
            });
        }

        std::string find_sidecar_cover(const std::filesystem::path &dir) {
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) {
                return {};
            }
            for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
                if (ec || !entry.is_regular_file(ec)) {
                    continue;
                }
                const std::string_view native = entry.path().native();
                const size_t slash = native.rfind('/');
                const std::string_view fname = slash == std::string_view::npos ? native : native.substr(slash + 1);
                if (is_sidecar_cover_name(fname)) {
                    return paths::file_uri(normalize_path(entry.path()));
                }
            }
            return {};
        }

        struct CoverLookup {
            const std::filesystem::path &cache_dir;
            bool cache_ready = false;
            std::filesystem::path last_dir;
            std::string last_url;

            const std::string &sidecar(const std::filesystem::path &dir) {
                if (dir != last_dir) {
                    last_url = find_sidecar_cover(dir);
                    last_dir = dir;
                }
                return last_url;
            }
        };

        template <class T>
        std::optional<T> tag_number(std::string_view raw) {
            raw = trim(raw);
            if (raw.starts_with('+')) {
                raw.remove_prefix(1);
            }
            if (raw.empty()) {
                return {};
            }
            T value;
            const auto [end, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
            if (ec != std::errc{} || end != raw.data() + raw.size() || !std::isfinite(value)) {
                return {};
            }
            return value;
        }

        std::string extract_embedded_cover(TagLib::File *file, const std::filesystem::path &cover_dir, bool &cover_dir_ready) {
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
                const std::filesystem::path out_path = cover_dir / (hash + std::string(ext));
                if (::access(out_path.c_str(), F_OK) != 0) {
                    if (!cover_dir_ready) {
                        std::filesystem::create_directories(cover_dir, ec);
                        cover_dir_ready = !ec;
                    }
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
                return paths::file_uri(out_path);
            }
            return {};
        }

        std::string read_text_file(const std::filesystem::path &path) {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in) {
                return {};
            }
            std::string out;
            if (const auto sz = in.tellg(); sz > 0) {
                out.resize(static_cast<size_t>(sz));
                in.seekg(0);
                in.read(out.data(), sz);
                out.resize(static_cast<size_t>(in.gcount()));
            }
            return out;
        }

        void collect_audio_files(const std::filesystem::path &root, std::vector<std::filesystem::path> &out, std::stop_token stop,
                                 std::function_ref<void(const std::filesystem::path &)> visit_dir) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(root, ec)) {
                if (is_supported_audio_file(root)) {
                    out.push_back(normalize_path(root));
                }
                return;
            }
            if (!std::filesystem::is_directory(root, ec)) {
                return;
            }
            const bool root_symlink = std::filesystem::is_symlink(root, ec);
            const std::filesystem::path canon_root = normalize_path(root);
            if (!root_symlink) {
                visit_dir(canon_root);
            }
            auto opts = std::filesystem::directory_options::skip_permission_denied;
            for (std::filesystem::recursive_directory_iterator it(canon_root, opts, ec), end; !ec && it != end; it.increment(ec)) {
                if (stop.stop_requested()) {
                    return;
                }
                const bool is_link = it->is_symlink(ec);
                if (it->is_directory(ec) && !is_link) {
                    visit_dir(it->path());
                } else if (it->is_regular_file(ec) && is_supported_audio_file(it->path())) {
                    out.push_back(is_link ? normalize_path(it->path()) : it->path());
                }
            }
        }
    } // namespace

    bool is_supported_audio_file(const std::filesystem::path &path) {
        static constexpr std::array<std::string_view, 9> exts{".flac", ".mp3", ".ogg", ".oga", ".opus", ".m4a", ".mp4", ".aac", ".wav"};
        const std::string_view native = path.native();
        const size_t slash = native.rfind('/');
        const std::string_view fname = slash == std::string_view::npos ? native : native.substr(slash + 1);
        const size_t dot = fname.rfind('.');
        if (dot == std::string_view::npos || dot == 0) {
            return false;
        }
        const std::string_view ext = fname.substr(dot);
        return std::ranges::any_of(exts, [&](std::string_view candidate) {
            return equals_ci(ext, candidate);
        });
    }

    static std::optional<Track> read_tags(const std::filesystem::path &path, CoverLookup &covers) {
        // FileRef(path) opens writable files for update. Closing one would trigger our own IN_CLOSE_WRITE watch.
        TagLib::FileStream input(path.c_str(), true);
        TagLib::FileRef ref(&input, true, TagLib::AudioProperties::Fast);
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
        set_track_artists(t, artist_names, make_artist_id, std::identity{});
        if (!t.album.empty()) {
            std::string album_artist = artist_names.empty() ? std::string{} : artist_names.front();
            if (const auto it = props.find("ALBUMARTIST"); it != props.end() && !it->second.isEmpty()) {
                if (auto aa = trimmed(it->second.front().to8Bit(true)); !aa.empty()) {
                    album_artist = std::move(aa);
                }
            }
            t.album_id = make_album_id(t.album, album_artist);
        }
        if (const TagLib::AudioProperties *audio = ref.audioProperties()) {
            t.duration = std::max(0, audio->lengthInSeconds());
        }

        t.cover = extract_embedded_cover(ref.file(), covers.cache_dir, covers.cache_ready);
        if (t.cover.empty()) {
            t.cover = covers.sidecar(path.parent_path());
        }
        return t;
    }

    std::optional<Track> read_local_track(const std::filesystem::path &path, const std::filesystem::path &cover_cache_dir) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            return std::nullopt;
        }
        const auto dir = normalize_path(cover_cache_dir.empty() ? paths::cache_dir() / "local-covers" : cover_cache_dir);
        CoverLookup covers{dir};
        return read_tags(normalize_path(path), covers);
    }

    ReplayGain read_local_replaygain(const std::filesystem::path &audio_path) {
        TagLib::FileStream input(audio_path.c_str(), true);
        TagLib::FileRef ref(&input, false);
        if (ref.isNull() || !ref.file()) {
            return {};
        }
        const TagLib::PropertyMap props = ref.file()->properties();
        auto first_val = [&](const char *key) -> std::string {
            if (const auto it = props.find(key); it != props.end() && !it->second.isEmpty()) {
                return it->second.front().to8Bit(true);
            }
            return {};
        };
        for (auto [gain_key, peak_key] : {std::pair{"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK"}, {"REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK"}}) {
            const auto tag = first_val(gain_key);
            auto raw = trim(tag);
            if (std::ranges::ends_with(raw, std::string_view("db"), {}, ascii_fold, ascii_fold)) {
                raw.remove_suffix(2);
            }
            if (auto gain = tag_number<float>(raw)) {
                const float peak = tag_number<float>(first_val(peak_key)).value_or(0.f);
                return {.gain = std::clamp(*gain, -30.f, 30.f), .peak = peak > 0.f && peak <= 10.f ? peak : 0.f, .valid = true};
            }
        }
        // RFC 7845 stores Q7.8 dB relative to -23 LUFS. ReplayGain 2.0 uses -18 LUFS.
        for (const char *key : {"R128_TRACK_GAIN", "R128_ALBUM_GAIN"}) {
            if (auto gain = tag_number<int>(first_val(key))) {
                return {.gain = std::clamp(*gain / 256.f + 5.f, -30.f, 30.f), .valid = true};
            }
        }
        return {};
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
        TagLib::FileStream input(audio_path.c_str(), true);
        TagLib::FileRef ref(&input, false);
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
      store_(store && store->open() ? store : nullptr),
      cover_dir_(normalize_path(cover_dir.empty() ? (paths::cache_dir() / "local-covers") : std::move(cover_dir))) {
        capabilities.accounts = false;
        capabilities.search = {true, true, true, false, false};
        if (store_) {
            const auto count = store_->local_track_count();
            tracks_.reserve(count);
            track_by_id_.reserve(count);
            store_->load_local_tracks([&](Track track, Store::FileStamp stamp) {
                track_by_id_.emplace(track.id, IndexedFile{stamp, 0});
                tracks_.push_back(std::move(track));
            });
            rebuild_index();
        }
    }

    LocalProvider::~LocalProvider() {
        {
            std::lock_guard lk(scan_mutex_);
            active_scan_stop_.request_stop();
            pending_scan_.reset();
        }
        if (scan_thread_.joinable()) {
            scan_thread_.request_stop();
            scan_cv_.notify_all();
            scan_thread_.join();
        }
        {
            std::lock_guard lk(io_mutex_);
            io_queue_.clear();
        }
        if (io_thread_.joinable()) {
            io_thread_.request_stop();
            io_cv_.notify_all();
            io_thread_.join();
        }
        clear_watches();
    }

    template <class Fn>
    auto LocalProvider::offload(Fn fn) {
        using R = std::invoke_result_t<Fn>;
        struct State {
            std::optional<R> value;
            std::coroutine_handle<> h;
            bool cancelled = false;
        };
        struct Awaiter {
            LocalProvider &self;
            Fn fn;
            std::shared_ptr<State> state = std::make_shared<State>();

            ~Awaiter() {
                state->cancelled = true;
                state->h = {};
            }
            bool await_ready() const noexcept {
                return false;
            }
            void await_suspend(std::coroutine_handle<> h) {
                state->h = h;
                Loop *loop = &self.loop_;
                self.submit_io([loop, st = state, fn = std::move(fn)]() mutable {
                    R res = fn();
                    loop->post([st = std::move(st), res = std::move(res)]() mutable {
                        if (st->cancelled) {
                            return;
                        }
                        st->value.emplace(std::move(res));
                        if (auto handle = std::exchange(st->h, {})) {
                            handle.resume();
                        }
                    });
                });
            }
            R await_resume() {
                return std::move(*state->value);
            }
        };
        return Awaiter{*this, std::move(fn)};
    }

    void LocalProvider::submit_io(std::move_only_function<void()> fn) {
        {
            std::lock_guard lk(io_mutex_);
            if (!io_thread_.joinable()) {
                io_thread_ = std::jthread([this](std::stop_token stop) {
                    run_io_worker(stop);
                });
            }
            io_queue_.push_back(std::move(fn));
        }
        io_cv_.notify_one();
    }

    void LocalProvider::run_io_worker(std::stop_token thread_stop) {
        for (;;) {
            std::move_only_function<void()> task;
            {
                std::unique_lock lk(io_mutex_);
                if (!io_cv_.wait(lk, thread_stop, [this] {
                        return !io_queue_.empty();
                    })) {
                    return;
                }
                task = std::move(io_queue_.front());
                io_queue_.pop_front();
            }
            if (task) {
                task();
            }
        }
    }

    void LocalProvider::clear_watches() {
        loop_.cancel(std::exchange(watch_timer_, 0));
        int fd = -1;
        {
            std::lock_guard lock(watches_mutex_);
            ++watch_gen_;
            watch_paths_.clear();
            watched_dirs_.clear();
            ancestor_targets_.clear();
            fd = std::exchange(watch_fd_, -1);
        }
        if (fd >= 0) {
            loop_.unwatch(fd);
            close(fd);
        }
    }

    void LocalProvider::add_watch(const std::filesystem::path &dir, uint64_t gen) {
        std::lock_guard lock(watches_mutex_);
        if (watch_fd_ < 0 || watch_gen_ != gen) {
            return;
        }
        const auto &key = dir.native();
        if (watched_dirs_.contains(key)) {
            return;
        }
        constexpr uint32_t full_mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;
        const int wd = inotify_add_watch(watch_fd_, dir.c_str(), full_mask);
        if (wd < 0) {
            if (errno == ENOSPC && !watch_limit_warned_) {
                watch_limit_warned_ = true;
                log::warn("local library watcher hit inotify watch limit; some subdirectories require manual rescan");
            }
            return;
        }
        watch_paths_.insert_or_assign(wd, dir);
        watched_dirs_.insert(key);
    }

    void LocalProvider::watch_missing_root(const std::filesystem::path &root, uint64_t gen) {
        std::filesystem::path cur = root;
        std::error_code ec;
        while (!cur.empty()) {
            const auto parent = cur.parent_path();
            if (parent == cur) {
                break;
            }
            std::string child = cur.filename().string();
            cur = parent;
            if (!std::filesystem::is_symlink(cur, ec) && std::filesystem::is_directory(cur, ec)) {
                const auto norm = normalize_path(cur);
                add_watch(norm, gen);
                std::lock_guard lock(watches_mutex_);
                auto &targets = ancestor_targets_[norm.native()];
                if (!child.empty() && !std::ranges::contains(targets, child)) {
                    targets.push_back(std::move(child));
                }
                break;
            }
        }
    }

    bool LocalProvider::is_under_folders(const std::filesystem::path &dir) const {
        const std::string &s = dir.native();
        for (const auto &root : folders_) {
            if (s == root) {
                return true;
            }
            if (s.size() > root.size() && s.starts_with(root) && (root == "/" || s[root.size()] == '/')) {
                return true;
            }
        }
        return false;
    }

    void LocalProvider::sync_watches() {
        clear_watches();
        watch_limit_warned_ = false;
        if (folders_.empty()) {
            return;
        }
        const int fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
        if (fd < 0) {
            log::warn("local library watcher unavailable: {}", std::strerror(errno));
            return;
        }
        uint64_t gen = 0;
        {
            std::lock_guard lock(watches_mutex_);
            watch_fd_ = fd;
            gen = watch_gen_;
        }
        // Watch roots immediately. The worker installs descendant watches before enumerating their contents.
        std::error_code ec;
        for (const auto &dir : folders_) {
            if (std::filesystem::is_directory(dir, ec)) {
                add_watch(dir, gen);
            } else {
                watch_missing_root(dir, gen);
            }
        }
        loop_.watch(fd, EPOLLIN, [this](uint32_t) {
            on_watch_event();
        });
    }

    void LocalProvider::schedule_watch_rescan() {
        loop_.cancel(watch_timer_);
        watch_timer_ = loop_.after(300ms, [this] {
            watch_timer_ = 0;
            dispatch_watch_work();
        });
    }

    void LocalProvider::dispatch_watch_work() {
        if (scanning_) {
            return;
        }
        if (full_rescan_pending_) {
            rescan();
        } else if (!dirty_paths_.empty()) {
            scan_paths(std::exchange(dirty_paths_, {}));
        }
    }

    void LocalProvider::on_watch_event() {
        std::lock_guard lock(watches_mutex_);
        if (watch_fd_ < 0) {
            return;
        }
        alignas(inotify_event) std::array<char, 8192> buf{};
        bool trigger = false;

        auto mark_dirty = [&](std::filesystem::path p) {
            if (!full_rescan_pending_) {
                if (!std::ranges::contains(dirty_paths_, p)) {
                    dirty_paths_.push_back(std::move(p));
                }
                if (dirty_paths_.size() > 64) {
                    full_rescan_pending_ = true;
                    dirty_paths_.clear();
                }
            }
            trigger = true;
        };

        ssize_t n = 0;
        while ((n = read(watch_fd_, buf.data(), buf.size())) > 0) {
            for (char *p = buf.data(); p < buf.data() + n;) {
                const auto *e = reinterpret_cast<const inotify_event *>(p);
                p += sizeof(inotify_event) + e->len;
                if (e->mask & IN_Q_OVERFLOW) {
                    full_rescan_pending_ = true;
                    trigger = true;
                    continue;
                }
                const auto it = watch_paths_.find(e->wd);
                if (e->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                    std::filesystem::path removed_dir;
                    if (it != watch_paths_.end()) {
                        removed_dir = it->second;
                        watched_dirs_.erase(removed_dir.native());
                        watch_paths_.erase(it);
                    }
                    if (e->mask & (IN_DELETE_SELF | IN_MOVE_SELF)) {
                        const bool is_root_or_anc =
                            removed_dir.empty() || std::ranges::contains(folders_, removed_dir.native()) || ancestor_targets_.contains(removed_dir.native());
                        if (is_root_or_anc || (e->mask & IN_MOVE_SELF)) {
                            full_rescan_pending_ = true;
                            trigger = true;
                        } else {
                            mark_dirty(std::move(removed_dir));
                        }
                    }
                    continue;
                }
                if (it == watch_paths_.end()) {
                    continue;
                }
                const std::filesystem::path &dir = it->second;
                const std::string_view name = e->len ? std::string_view(e->name) : std::string_view{};

                if (const auto anc = ancestor_targets_.find(dir.native()); anc != ancestor_targets_.end()) {
                    if (std::ranges::contains(anc->second, name)) {
                        if (e->mask & IN_ISDIR) {
                            full_rescan_pending_ = true;
                            trigger = true;
                        } else if (std::ranges::contains(folders_, (dir / name).native())) {
                            mark_dirty(dir / name);
                        }
                    }
                    if (!is_under_folders(dir)) {
                        continue;
                    }
                }
                if (!name.empty()) {
                    if ((e->mask & IN_ISDIR) || is_supported_audio_file(name)) {
                        mark_dirty(dir / name);
                    } else if (is_sidecar_cover_name(name)) {
                        mark_dirty(dir);
                    }
                }
            }
        }

        if (trigger) {
            schedule_watch_rescan();
        }
    }

    void LocalProvider::cancel_scan() {
        {
            std::lock_guard lk(scan_mutex_);
            active_scan_stop_.request_stop();
            pending_scan_.reset();
        }
        ++scan_gen_;
        scanning_ = false;
    }

    void LocalProvider::set_folders(std::vector<std::string> folders) {
        std::vector<std::string> cleaned;
        for (const auto &raw : folders) {
            std::string_view v = trim(raw);
            if (v.empty()) {
                continue;
            }
            std::string norm = normalize_path(paths::expand_user_path(v)).string();
            if (!std::ranges::contains(cleaned, norm)) {
                cleaned.push_back(std::move(norm));
            }
        }
        if (cleaned == folders_ && (scanning_ || cleaned.empty() == tracks_.empty())) {
            return;
        }
        folders_ = std::move(cleaned);
        full_rescan_pending_ = true;
        rescan();
    }

    void LocalProvider::rescan() {
        cancel_scan();
        loop_.cancel(std::exchange(watch_timer_, 0));
        dirty_paths_.clear();
        if (std::exchange(full_rescan_pending_, false) || watch_fd_ < 0) {
            sync_watches();
        }
        if (folders_.empty()) {
            tracks_ = std::vector<Track>{};
            track_by_id_ = StringHashMap<IndexedFile>{};
            rebuild_index();
            if (store_) {
                store_->clear_local_tracks();
            }
            if (on_change) {
                on_change();
            }
            return;
        }
        scan_paths({});
    }

    void LocalProvider::scan_paths(std::vector<std::filesystem::path> targets) {
        const bool full = targets.empty();
        if (full) {
            targets = std::vector<std::filesystem::path>(folders_.begin(), folders_.end());
        }
        // Snapshot the known stamps and covers from memory so the worker never borrows live index containers or blocks on SQLite.
        StringHashMap<CachedEntry> known;
        constexpr Store::FileStamp reread{0, -1};
        if (full) {
            known.reserve(track_by_id_.size());
            for (const auto &[id, file] : track_by_id_) {
                known.emplace(id, CachedEntry{file.stamp, tracks_[file.index].cover});
            }
        } else {
            std::vector<std::string> prefixes;
            for (const auto &path : targets) {
                if (auto it = track_by_id_.find(path.native()); it != track_by_id_.end()) {
                    // An explicit write can preserve both mtime and size.
                    known.insert_or_assign(it->first, CachedEntry{reread, tracks_[it->second.index].cover});
                }
                std::error_code ec;
                if (!std::filesystem::is_regular_file(path, ec)) {
                    prefixes.push_back((path / "").native());
                }
            }
            if (!prefixes.empty()) {
                for (const auto &[id, file] : track_by_id_) {
                    if (std::ranges::any_of(prefixes, [&](const auto &prefix) {
                            return id.starts_with(prefix);
                        })) {
                        known.try_emplace(id, CachedEntry{file.stamp, tracks_[file.index].cover});
                    }
                }
            }
        }
        uint64_t watch_gen = 0;
        {
            std::lock_guard lock(watches_mutex_);
            watch_gen = watch_gen_;
        }
        const uint64_t gen = ++scan_gen_;
        scanning_ = true;
        {
            std::lock_guard lk(scan_mutex_);
            active_scan_stop_.request_stop();
            pending_scan_ = ScanJob{
                .gen = gen,
                .watch_gen = watch_gen,
                .full = full,
                .targets = std::move(targets),
                .known = std::move(known),
                .cover_dir = cover_dir_,
                .stop = std::stop_source{},
            };
            if (!scan_thread_.joinable()) {
                scan_thread_ = std::jthread([this](std::stop_token stop) {
                    run_scan_worker(stop);
                });
            }
        }
        scan_cv_.notify_one();
    }

    void LocalProvider::run_scan_worker(std::stop_token thread_stop) {
        for (;;) {
            ScanJob job;
            {
                std::unique_lock lk(scan_mutex_);
                if (!scan_cv_.wait(lk, thread_stop, [this] {
                        return pending_scan_.has_value();
                    })) {
                    return;
                }
                job = std::move(*pending_scan_);
                pending_scan_.reset();
                active_scan_stop_ = job.stop;
            }
            auto stop = job.stop.get_token();
            auto aborted = [&] {
                return stop.stop_requested() || thread_stop.stop_requested();
            };
            std::vector<std::filesystem::path> files;
            for (const auto &path : job.targets) {
                if (aborted()) {
                    break;
                }
                collect_audio_files(path, files, stop, [this, gen = job.watch_gen](const auto &dir) {
                    add_watch(dir, gen);
                });
            }
            if (aborted()) {
                continue;
            }
            std::ranges::sort(files);
            files.erase(std::ranges::unique(files).begin(), files.end());
            std::vector<Store::LocalTrackCache> changed;
            std::vector<std::string> removed;
            CoverLookup covers{job.cover_dir};
            StringHashSet live_covers;
            StringHashMap<bool> verified_covers;
            const std::string cover_prefix = job.cover_dir.empty() ? std::string{} : paths::file_uri(job.cover_dir / "");
            auto note_cover = [&](std::string_view cover) {
                if (job.full && !cover_prefix.empty() && cover.starts_with(cover_prefix)) {
                    live_covers.emplace(paths::expand_user_path(cover).filename().string());
                }
            };
            auto cover_exists = [&](std::string_view cover) -> bool {
                if (!cover.starts_with("file://")) {
                    return true;
                }
                if (auto it = verified_covers.find(cover); it != verified_covers.end()) {
                    return it->second;
                }
                const bool ok = ::access(paths::expand_user_path(cover).c_str(), F_OK) == 0;
                verified_covers.emplace(std::string(cover), ok);
                return ok;
            };
            for (const auto &file : files) {
                if (aborted()) {
                    break;
                }
                struct stat st{};
                if (::stat(file.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
                    continue;
                }
                const int64_t mtime_ns = static_cast<int64_t>(st.st_mtim.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(st.st_mtim.tv_nsec);
                const Store::FileStamp stamp{mtime_ns, static_cast<int64_t>(st.st_size)};
                const auto &path = file.native();
                auto saved = job.known.extract(path);
                if (saved && saved.mapped().stamp == stamp) {
                    const auto &cover = saved.mapped().cover;
                    if (cover.empty() ? covers.sidecar(file.parent_path()).empty() : cover_exists(cover)) {
                        note_cover(cover);
                        continue;
                    }
                }
                if (auto track = read_tags(file, covers)) {
                    note_cover(track->cover);
                    changed.push_back({std::move(*track), stamp});
                } else if (saved) {
                    removed.push_back(std::move(saved.key()));
                }
            }
            if (aborted()) {
                continue;
            }
            removed.append_range(job.known | std::views::keys);
            if (job.full && !job.cover_dir.empty()) {
                std::error_code ec;
                const auto now_sec = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                for (const auto &entry : std::filesystem::directory_iterator(job.cover_dir, ec)) {
                    if (ec || aborted()) {
                        break;
                    }
                    const std::string name = entry.path().filename().string();
                    if (live_covers.contains(name)) {
                        continue;
                    }
                    struct stat cst{};
                    if (::stat(entry.path().c_str(), &cst) == 0 && S_ISREG(cst.st_mode) && now_sec - cst.st_mtim.tv_sec > 60) {
                        std::filesystem::remove(entry.path(), ec);
                    }
                }
            }
            loop_.post([this, stop, gen = job.gen, full = job.full, changed = std::move(changed), removed = std::move(removed)]() mutable {
                if (stop.stop_requested() || gen != scan_gen_) {
                    return;
                }
                scanning_ = false;
                if (!changed.empty() || !removed.empty()) {
                    const bool saved = !store_ || store_->update_local_tracks(changed, removed);
                    if (tracks_.empty()) {
                        tracks_.reserve(changed.size());
                        track_by_id_.reserve(changed.size());
                    }
                    for (auto &[track, stamp] : changed) {
                        // Retry a failed transaction even when only the cover changed.
                        if (!saved) {
                            stamp.size = -1;
                        }
                        auto [it, inserted] = track_by_id_.try_emplace(track.id, IndexedFile{stamp, tracks_.size()});
                        if (inserted) {
                            tracks_.push_back(std::move(track));
                        } else {
                            it->second.stamp = stamp;
                            tracks_[it->second.index] = std::move(track);
                        }
                    }
                    for (const auto &id : removed) {
                        track_by_id_.erase(id);
                    }
                    if (!removed.empty()) {
                        std::erase_if(tracks_, [this](const Track &t) {
                            return !track_by_id_.contains(t.id);
                        });
                    }
                    rebuild_index();
                } else if (full) {
                    ++serial_;
                }
                if (full) {
                    log::info("local library: {} tracks, {} albums, {} artists", tracks_.size(), albums_.size(), artists_.size());
                }
                if ((full || !changed.empty() || !removed.empty()) && on_change) {
                    on_change();
                }
                if (!stop.stop_requested() && gen == scan_gen_ && !watch_timer_) {
                    dispatch_watch_work();
                }
            });
        }
    }

    void LocalProvider::rebuild_index() {
        search_ = {};
        // Sort inexpensive indices, then move each full row and its associated track list once per cycle.
        auto sort_rows = [](auto &rows, auto key, auto &...related) {
            if (std::ranges::is_sorted(rows, {}, key)) {
                return;
            }
            std::vector<size_t> order(rows.size());
            std::ranges::iota(order, 0uz);
            std::ranges::sort(order, {}, [&](size_t i) {
                return key(rows[i]);
            });
            for (size_t i = 0; i < order.size(); ++i) {
                if (order[i] == i) {
                    continue;
                }
                std::tuple saved{std::move(rows[i]), std::move(related[i])...};
                size_t j = i;
                while (order[j] != i) {
                    const size_t from = std::exchange(order[j], j);
                    rows[j] = std::move(rows[from]);
                    ((related[j] = std::move(related[from])), ...);
                    j = from;
                }
                std::tie(rows[j], related[j]...) = std::move(saved);
                order[j] = j;
            }
        };
        sort_rows(tracks_, [](const Track &t) {
            return std::tie(t.artist, t.album, t.title, t.id);
        });
        albums_.clear();
        artists_.clear();
        album_idx_.clear();
        artist_idx_.clear();
        album_tracks_.clear();
        artist_tracks_.clear();
        artist_albums_.clear();

        for (size_t i = 0; i < tracks_.size(); ++i) {
            const Track &t = tracks_[i];
            track_by_id_.at(t.id).index = i;

            if (!t.album.empty() && !t.album_id.empty()) {
                auto [it, inserted] = album_idx_.try_emplace(t.album_id, albums_.size());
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
                    album_tracks_.emplace_back();
                }
                const size_t idx = it->second;
                Card &alb = albums_[idx];
                ++alb.count;
                if (alb.cover.empty() && !t.cover.empty()) {
                    alb.cover = t.cover;
                }
                album_tracks_[idx].push_back(i);
            }

            for_each_track_artist(t, [&](std::string_view id, std::string_view name) {
                std::string aid_buf;
                const std::string_view aid = id.empty() ? (aid_buf = make_artist_id(name), std::string_view(aid_buf)) : id;
                auto it = artist_idx_.find(aid);
                if (it == artist_idx_.end()) {
                    const size_t idx = artists_.size();
                    it = artist_idx_.emplace(std::string(aid), idx).first;
                    artists_.push_back(Card{
                        .kind = CardKind::artist,
                        .source = Source::local,
                        .id = it->first,
                        .title = std::string(name),
                        .cover = t.cover,
                        .count = 0,
                        .count_kind = Card::Count::songs,
                    });
                    artist_tracks_.emplace_back();
                }
                const size_t idx = it->second;
                Card &art = artists_[idx];
                ++art.count;
                if (art.cover.empty() && !t.cover.empty()) {
                    art.cover = t.cover;
                }
                artist_tracks_[idx].push_back(i);
            });
        }

        auto order_cards = [&](auto &cards, auto &lists, auto &index) {
            sort_rows(
                cards,
                [](const Card &card) {
                    return std::tie(card.title, card.id);
                },
                lists);
            for (auto &&[i, card] : std::views::enumerate(cards)) {
                index.at(card.id) = static_cast<size_t>(i);
            }
        };
        order_cards(albums_, album_tracks_, album_idx_);
        order_cards(artists_, artist_tracks_, artist_idx_);

        artist_albums_.resize(artists_.size());
        std::vector<size_t> last_artist(albums_.size(), artists_.size());
        for (size_t ai = 0; ai < artist_tracks_.size(); ++ai) {
            auto &albums = artist_albums_[ai];
            for (size_t ti : artist_tracks_[ai]) {
                if (const auto it = album_idx_.find(tracks_[ti].album_id); it != album_idx_.end() && std::exchange(last_artist[it->second], ai) != ai) {
                    albums.push_back(it->second);
                }
            }
        }
        ++serial_;
    }

    Task<std::vector<Track>> LocalProvider::resolve_paths(std::vector<std::string> paths) {
        auto files = co_await offload([paths = std::move(paths)]() {
            std::vector<std::filesystem::path> raw_files;
            for (const auto &raw : paths) {
                const std::string_view v = trim(raw);
                if (v.empty()) {
                    continue;
                }
                collect_audio_files(paths::expand_user_path(v), raw_files, {}, [](const auto &) {});
            }
            StringHashSet seen;
            std::erase_if(raw_files, [&](const auto &file) {
                return !seen.insert(file.native()).second;
            });
            return raw_files;
        });

        std::vector<Track> resolved(files.size());
        bool all_cached = true;
        for (auto &&[file, track] : std::views::zip(files, resolved)) {
            if (auto it = track_by_id_.find(file.native()); it != track_by_id_.end()) {
                track = tracks_[it->second.index];
            } else {
                all_cached = false;
            }
        }
        if (all_cached) {
            co_return resolved;
        }
        co_return co_await offload([files = std::move(files), resolved = std::move(resolved), dir = cover_dir_]() mutable {
            CoverLookup covers{dir};
            std::error_code ec;
            for (auto &&[file, track] : std::views::zip(files, resolved)) {
                if (track.id.empty() && std::filesystem::is_regular_file(file, ec)) {
                    if (auto t = read_tags(file, covers)) {
                        track = std::move(*t);
                    }
                }
            }
            std::erase_if(resolved, [](const Track &t) {
                return t.id.empty();
            });
            return std::move(resolved);
        });
    }

    namespace {
        template <class T>
        int slice_indexed(const auto &idxs, const std::vector<T> &items, int offset, size_t page_size, std::vector<T> &out) {
            const size_t start = std::min(idxs.size(), static_cast<size_t>(std::max(0, offset)));
            const size_t end = std::min(idxs.size(), start + page_size);
            out.reserve(end - start);
            for (size_t i = start; i < end; ++i) {
                out.push_back(items[idxs[i]]);
            }
            return end < idxs.size() ? static_cast<int>(end) : -1;
        }
    } // namespace

    Task<Result<Batch>> LocalProvider::search(std::string query, SearchKind kind, int offset, int limit) {
        Batch page;
        const std::string_view needle = trim(query);
        const int start = std::max(0, offset);
        const int count = std::max(0, limit);
        const auto match = matches_query(needle);
        const auto collect = [&](const auto &items, auto &rows, auto matches) {
            if (needle.empty()) {
                page.total = static_cast<int>(items.size());
                rows.assign_range(items | std::views::drop(start) | std::views::take(count));
                const int end = start + static_cast<int>(rows.size());
                page.next_offset = end < page.total ? end : -1;
                return;
            }
            // Scrolling through one search only scans the library once. Index rebuilds invalidate the row numbers.
            if (search_.kind != kind || search_.query.empty() || !needle.starts_with(search_.query)) {
                search_ = {.query = std::string(needle), .kind = kind};
                for (auto &&[i, item] : std::views::enumerate(items)) {
                    if (matches(item)) {
                        search_.rows.push_back(static_cast<uint32_t>(i));
                    }
                }
            } else if (needle.size() > search_.query.size()) {
                std::erase_if(search_.rows, [&](uint32_t i) {
                    return !matches(items[i]);
                });
                search_.query = needle;
            }
            page.total = static_cast<int>(search_.rows.size());
            page.next_offset = slice_indexed(search_.rows, items, start, count, rows);
        };
        if (kind == SearchKind::tracks) {
            collect(tracks_, page.tracks, [&](const Track &t) {
                return match(t.title) || match(t.artist) || match(t.album);
            });
        } else if (kind == SearchKind::albums || kind == SearchKind::artists) {
            collect(kind == SearchKind::albums ? albums_ : artists_, page.cards, [&](const Card &c) {
                return match(c.title) || match(c.subtitle);
            });
        }
        co_return page;
    }

    Task<Result<Stream>> LocalProvider::stream(Track track, Quality) {
        if (track.id.empty()) {
            co_return std::unexpected("Local audio file not found");
        }
        co_return co_await offload([id = std::move(track.id)]() -> Result<Stream> {
            std::error_code ec;
            const std::filesystem::path p(id);
            if (!std::filesystem::is_regular_file(p, ec)) {
                return std::unexpected("Local audio file not found");
            }
            std::string ext = p.extension().string();
            if (ext.starts_with('.')) {
                ext.erase(0, 1);
            }
            Stream s{.url = paths::file_uri(p), .level = ascii_upper(ext)};
            if (const ReplayGain rg = read_local_replaygain(p); rg.valid) {
                s.gain = rg.gain;
                s.peak = rg.peak;
            }
            return s;
        });
    }

    Task<Result<std::vector<LyricLine>>> LocalProvider::lyrics(Track track) {
        if (track.id.empty()) {
            co_return std::vector<LyricLine>{};
        }
        co_return co_await offload([id = std::move(track.id)]() -> Result<std::vector<LyricLine>> {
            return read_local_lyrics(id);
        });
    }

    Task<Result<std::vector<Track>>> LocalProvider::tracks(Card card) {
        std::vector<Track> out;
        if (card.kind == CardKind::album) {
            if (auto it = album_idx_.find(card.id); it != album_idx_.end()) {
                const auto &idxs = album_tracks_[it->second];
                out.reserve(idxs.size());
                for (size_t idx : idxs) {
                    out.push_back(tracks_[idx]);
                }
            }
        } else if (card.kind == CardKind::artist) {
            if (auto it = artist_idx_.find(card.id); it != artist_idx_.end()) {
                const auto &idxs = artist_tracks_[it->second];
                out.reserve(idxs.size());
                for (size_t idx : idxs) {
                    out.push_back(tracks_[idx]);
                }
            }
        }
        co_return out;
    }

    Task<Result<Track>> LocalProvider::track_detail(std::string id) {
        if (auto it = track_by_id_.find(id); it != track_by_id_.end()) {
            co_return tracks_[it->second.index];
        }
        auto t = co_await offload([id = std::move(id), cover_dir = cover_dir_]() {
            return read_local_track(id, cover_dir);
        });
        if (t) {
            co_return std::move(*t);
        }
        co_return std::unexpected("Local audio file not found");
    }

    Task<Result<AlbumInfo>> LocalProvider::album(std::string id) {
        auto it = album_idx_.find(id);
        if (it == album_idx_.end()) {
            co_return std::unexpected("Album not found");
        }
        const Card &card = albums_[it->second];
        AlbumInfo info{.id = card.id, .title = card.title, .cover = card.cover};
        const auto &idxs = album_tracks_[it->second];
        info.tracks.reserve(idxs.size());
        for (size_t idx : idxs) {
            info.tracks.push_back(tracks_[idx]);
        }
        if (!info.tracks.empty()) {
            info.artist = info.tracks.front().artist;
            info.artist_id = info.tracks.front().artist_id;
        }
        co_return info;
    }

    Task<Result<ArtistInfo>> LocalProvider::artist(std::string id) {
        auto it = artist_idx_.find(id);
        if (it == artist_idx_.end()) {
            co_return std::unexpected("Artist not found");
        }
        const Card &card = artists_[it->second];
        co_return ArtistInfo{
            .name = card.title,
            .avatar = card.cover,
            .songs = static_cast<int>(artist_tracks_[it->second].size()),
            .albums = static_cast<int>(artist_albums_[it->second].size()),
        };
    }

    Task<Result<Batch>> LocalProvider::artist_songs(std::string id, int offset, bool) {
        Batch b;
        if (auto it = artist_idx_.find(id); it != artist_idx_.end()) {
            const auto &idxs = artist_tracks_[it->second];
            b.total = static_cast<int>(idxs.size());
            b.next_offset = slice_indexed(idxs, tracks_, offset, 100, b.tracks);
        }
        co_return b;
    }

    Task<Result<Batch>> LocalProvider::artist_albums(std::string id, int offset) {
        Batch b;
        if (auto it = artist_idx_.find(id); it != artist_idx_.end()) {
            const auto &idxs = artist_albums_[it->second];
            b.total = static_cast<int>(idxs.size());
            b.next_offset = slice_indexed(idxs, albums_, offset, 50, b.cards);
        }
        co_return b;
    }

} // namespace lyren::local
