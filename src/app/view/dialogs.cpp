#include "app/view/dialogs.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>

#include "app/model/local_playlists.hpp"
#include "app/model/matcher.hpp"
#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"
#include "gfx/image.hpp"
#include "sys/paths.hpp"

namespace lyren {

    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;

    namespace {
        std::filesystem::path xdg_user_dir(const char *env_name, std::string_view key_prefix, std::string_view home_fallback, std::filesystem::path last_resort) {
            const char *home = std::getenv("HOME");
            if (const char *env = std::getenv(env_name); env && env[0] == '/') {
                return std::filesystem::path(env) / "Lyren";
            }
            std::filesystem::path user_dirs;
            if (const char *cfg = std::getenv("XDG_CONFIG_HOME"); cfg && cfg[0] == '/') {
                user_dirs = std::filesystem::path(cfg) / "user-dirs.dirs";
            } else if (home && home[0]) {
                user_dirs = std::filesystem::path(home) / ".config" / "user-dirs.dirs";
            }
            if (!user_dirs.empty()) {
                std::ifstream in(user_dirs);
                std::string line;
                while (std::getline(in, line)) {
                    const std::string_view sv = trim(line);
                    if (!sv.starts_with(key_prefix)) {
                        continue;
                    }
                    std::string_view val = sv.substr(key_prefix.size());
                    if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
                        val = val.substr(1, val.size() - 2);
                    }
                    if (val.starts_with("$HOME/") && home && home[0]) {
                        return std::filesystem::path(home) / std::string(val.substr(6)) / "Lyren";
                    }
                    if (!val.empty() && val.front() == '/') {
                        return std::filesystem::path(val) / "Lyren";
                    }
                }
            }
            if (home && home[0]) {
                return std::filesystem::path(home) / std::string(home_fallback) / "Lyren";
            }
            return last_resort;
        }

        std::filesystem::path pictures_dir() {
            return xdg_user_dir("XDG_PICTURES_DIR", "XDG_PICTURES_DIR=", "Pictures", paths::cache_dir() / "pictures");
        }

        std::filesystem::path playlists_dir() {
            return xdg_user_dir("XDG_MUSIC_DIR", "XDG_MUSIC_DIR=", "Music", paths::state_dir() / "exports");
        }

        std::string sanitize_filename(std::string_view name) {
            std::string out;
            out.reserve(name.size());
            for (unsigned char c : name) {
                if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
                    out.push_back('_');
                } else {
                    out.push_back(static_cast<char>(c));
                }
            }
            const std::string_view t = trim(out);
            return t.empty() ? std::string("playlist") : std::string(t);
        }

        std::filesystem::path expand_user_path(std::string_view raw) {
            std::string_view sv = trim(raw);
            if (sv.starts_with("file://")) {
                sv.remove_prefix(7);
                if (sv.starts_with("localhost/")) {
                    sv.remove_prefix(9);
                }
            }
            if (sv == "~" || sv.starts_with("~/")) {
                if (const char *home = std::getenv("HOME"); home && home[0]) {
                    return sv.size() <= 2 ? std::filesystem::path(home) : std::filesystem::path(home) / std::string(sv.substr(2));
                }
            }
            return std::filesystem::path(sv);
        }

        std::string toml_string_array(std::span<const std::string> values) {
            std::string out = "[";
            for (size_t i = 0; i < values.size(); ++i) {
                if (i > 0) {
                    out += ", ";
                }
                out += toml_quote(values[i]);
            }
            out.push_back(']');
            return out;
        }
    } // namespace

    void Dialogs::edit_playlist(ui::Ui &ui, Card card, std::vector<Track> tracks) {
        edit_name_ = card.title;
        edit_hidden_ = false;
        edit_focus_ = true;
        edit_source_ = card.id.empty() ? tracks.empty() ? browser_.active() : tracks.front().source : card.source;
        const bool with_privacy = card.id.empty() && provider(edit_source_).capabilities.private_playlists;
        ui.open_modal(400, with_privacy ? 290 : 226, [this, card = std::move(card), tracks = std::move(tracks)](ui::Ui &u, Rect r) mutable {
            editor(u, r, card, tracks);
        });
    }

    void Dialogs::editor(ui::Ui &ui, Rect r, const Card &card, std::vector<Track> &tracks) {
        const auto &t = ui.theme();
        const bool create = card.id.empty();
        dialog_title(ui, r, create ? lyren::tr("New playlist") : lyren::tr("Rename playlist"), lyren::tr(platform(edit_source_).name));
        const ui::Id field = ui.id("playlist-name");
        if (std::exchange(edit_focus_, false)) {
            ui.focus = field;
        }
        bool submit = ui.text_box(field, {r.x, r.y + 66, r.w, 38}, edit_name_, lyren::tr("Playlist name"));
        if (create && provider(edit_source_).capabilities.private_playlists) {
            const float y = r.y + 122;
            ui.label({r.x, y, r.w - 60, 20}, lyren::tr("Private playlist"), t.style(type::body, t.text));
            ui.label({r.x, y + 22, r.w - 60, 18}, lyren::tr("Only you can see it"), t.style(type::caption, t.text_dim));
            ui.toggle(ui.id("playlist-hidden"), {r.right() - 40, y + 9, 40, 22}, edit_hidden_);
        }
        const auto name = trim(edit_name_);
        const bool busy = library_.writing(edit_source_, card.id);
        submit |= dialog_actions(ui, r, create ? lyren::tr("Create") : lyren::tr("Save changes"), !busy && !name.empty());
        if (!submit || name.empty() || busy || !ui.modal_open()) {
            return;
        }
        ui.close_modal();
        if (create) {
            spawn(library_.create_playlist(edit_source_, std::string(name), edit_hidden_, std::move(tracks)));
        } else if (name != card.title) {
            spawn(library_.rename_playlist(card, std::string(name)));
        }
    }

    void Dialogs::edit_local_playlist(ui::Ui &ui, Card card, std::vector<Track> tracks) {
        edit_name_ = card.title;
        edit_focus_ = true;
        ui.open_modal(400, 220, [this, card = std::move(card), tracks = std::move(tracks)](ui::Ui &u, Rect r) mutable {
            local_editor(u, r, card, tracks);
        });
    }

    void Dialogs::local_editor(ui::Ui &ui, Rect r, const Card &card, std::vector<Track> &tracks) {
        const bool create = card.id.empty();
        dialog_title(ui, r, create ? lyren::tr("New local playlist") : lyren::tr("Rename playlist"), lyren::tr("Local playlists"));
        const ui::Id field = ui.id("local-playlist-name");
        if (std::exchange(edit_focus_, false)) {
            ui.focus = field;
        }
        bool submit = ui.text_box(field, {r.x, r.y + 66, r.w, 38}, edit_name_, lyren::tr("Playlist name"));
        const auto name = trim(edit_name_);
        submit |= dialog_actions(ui, r, create ? lyren::tr("Create") : lyren::tr("Save changes"), !name.empty());
        if (!submit || name.empty() || !ui.modal_open()) {
            return;
        }
        ui.close_modal();
        if (create) {
            const std::string id = local_playlists_.create(name, tracks);
            if (!id.empty()) {
                if (tracks.empty()) {
                    if (auto created = local_playlists_.card(id)) {
                        browser_.open(*created);
                    }
                } else {
                    env_.notify(lyren::trf("Added {} songs to {}", tracks.size(), name), "folder-plus");
                }
            }
        } else if (name != card.title) {
            local_playlists_.rename(card.id, name);
        }
    }

    void Dialogs::confirm_delete(ui::Ui &ui, Card card) {
        std::string detail = lyren::trf("{} will be permanently deleted.", card.title);
        ui.confirm(std::string(lyren::tr("Delete playlist")), std::move(detail), std::string(lyren::tr("Delete")), "trash", [this, card = std::move(card)] {
            if (LocalPlaylists::is_local_playlist(card)) {
                local_playlists_.remove(card.id);
                browser_.close_local_playlist(card.id);
            } else {
                browser_.delete_playlist(card);
            }
        });
    }

    void Dialogs::pick_playlist(ui::Ui &ui, std::vector<Track> tracks, uint64_t selection_tag) {
        if (tracks.empty()) {
            return;
        }
        std::optional<Source> online_source;
        const Source first_src = tracks.front().source;
        if (first_src != Source::local && provider(first_src).capabilities.playlist_edit && env_.signed_in(first_src) && std::ranges::all_of(tracks, [first_src](const Track &tr) {
                return tr.source == first_src;
            })) {
            online_source = first_src;
        }
        std::string sub = tracks.size() == 1 ? tracks.front().title + " · " + tracks.front().artist : lyren::trf("{} songs", tracks.size());
        ui.open_modal(420, 480, [this, online_source, selection_tag, sub = std::move(sub), tracks = std::move(tracks)](ui::Ui &u, Rect r) mutable {
            picker(u, r, online_source, sub, tracks, selection_tag);
        });
    }

    void Dialogs::picker(ui::Ui &ui, Rect r, std::optional<Source> online_source, std::string_view sub, std::vector<Track> &tracks, uint64_t selection_tag) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        dialog_title(ui, r, lyren::tr("Add to playlist"), sub);

        const auto &local_lists = local_playlists_.cards();
        std::vector<const Card *> own;
        if (online_source) {
            const auto &playlists = library_.shelf(*online_source).playlists;
            own.reserve(playlists.size());
            for (const Card &playlist : playlists) {
                if (playlist.owned) {
                    own.push_back(&playlist);
                }
            }
        }
        constexpr float row_h = 56.f, head_h = 26.f, top = 66.f;
        const float local_h = head_h + static_cast<float>(local_lists.size() + 1) * row_h;
        const float online_h = online_source ? (10.f + head_h + static_cast<float>(own.size() + 1) * row_h) : 0.f;
        const float list_h = local_h + online_h;
        ui.resize_modal(420, std::min(ui.height - 120, top + list_h + 48));
        const Rect view{r.x - 8, r.y + top, r.w + 24, r.h - top};
        const float off = ui.begin_scroll(ui.id("picker"), view, list_h);
        const Rect clip = ui.clip();

        auto entry = [&](uint64_t key, float y, std::string_view title, std::string_view detail, const std::string *art, bool busy) {
            const Rect row{view.x, y, r.w + 16, row_h};
            if (row.bottom() < clip.y || row.y > clip.bottom()) {
                return false;
            }
            const ui::Id id = ui.id(key);
            ui::Enabled idle(ui, !busy, 0.45f);
            const auto it = ui.interact(id, row);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const float hot = ui.anim(id, it.hovered ? 1 : 0, pace::quick);
            if (hot > 0) {
                p.rect(row.inset(2), t.fill(hot), t.radius_s());
            }
            const Rect art_box{row.x + 10, row.y + 8, 40, 40};
            if (art) {
                cover(ui, art_box, *art, t.radius_s(), "list-music");
            } else {
                p.rect(art_box, t.fill(1.4f), t.radius_s());
                p.icon("plus", ui::center(art_box, 18, 18), t.text_dim);
            }
            p.text(art_box.right() + 14, row.y + (detail.empty() ? 34 : 25), title, t.style(type::body, t.text), row.w - 80);
            if (!detail.empty()) {
                p.text(art_box.right() + 14, row.y + 43, detail, t.style(type::caption, t.text_dim), row.w - 80);
            }
            return it.clicked;
        };

        bool create_local = false, create_online = false;
        std::optional<Card> picked_local, picked_online;
        float y = view.y - off;
        ui.label({view.x + 10, y, r.w, head_h}, lyren::tr("Local playlists"), t.style(type::micro, t.faint(), text::semibold));
        y += head_h;
        ui.push_id(ui.id("picker-local"));
        if (entry(0, y, lyren::tr("New local playlist"), {}, nullptr, false)) {
            create_local = true;
        }
        y += row_h;
        for (size_t i = 0; i < local_lists.size(); ++i) {
            if (entry(i + 1, y, local_lists[i].title, card_subtitle(local_lists[i]), &local_lists[i].cover, false)) {
                picked_local = local_lists[i];
            }
            y += row_h;
        }
        ui.pop_id();

        if (online_source) {
            y += 10.f;
            ui.label({view.x + 10, y, r.w, head_h}, lyren::tr(platform(*online_source).name), t.style(type::micro, t.faint(), text::semibold));
            y += head_h;
            ui.push_id(ui.id("picker-online"));
            if (entry(0, y, lyren::tr("New playlist"), {}, nullptr, library_.writing(*online_source, ""))) {
                create_online = true;
            }
            y += row_h;
            for (size_t i = 0; i < own.size(); ++i) {
                if (entry(i + 1, y, own[i]->title, card_subtitle(*own[i]), &own[i]->cover, library_.writing(*online_source, own[i]->id))) {
                    picked_online = *own[i];
                }
                y += row_h;
            }
            ui.pop_id();
        }
        ui.end_scroll();

        if (!ui.modal_open()) {
            return;
        }
        if (create_local) {
            edit_local_playlist(ui, {}, std::move(tracks));
        } else if (picked_local) {
            const int added = local_playlists_.add_tracks(picked_local->id, tracks);
            if (selection_tag != 0 && browser_.selection().revision == selection_tag) {
                browser_.reset_selection();
            }
            ui.close_modal();
            if (added > 0) {
                ui.toast(lyren::trf("Added {} songs to {}", added, picked_local->title), "folder-plus");
            } else {
                ui.toast(std::string(lyren::tr("These songs are already in the playlist")), "folder-plus");
            }
        } else if (create_online) {
            edit_playlist(ui, {}, std::move(tracks));
        } else if (picked_online) {
            ui.close_modal();
            browser_.add_to_playlist(std::move(tracks), std::move(*picked_online), selection_tag);
        }
    }

    void Dialogs::sleep_timer(ui::Ui &ui) {
        sleep_input_ = "30";
        sleep_focus_ = true;
        ui.open_modal(360, 272, [this](ui::Ui &u, Rect r) {
            const auto smode = playback_.sleep_mode();
            const bool active = smode != Playback::SleepMode::off;
            std::string sub;
            if (smode == Playback::SleepMode::after_track) {
                sub = std::string(lyren::tr("Sleep timer: after current song"));
            } else if (smode == Playback::SleepMode::timed) {
                sub = lyren::trf("Sleep timer: {}", std::string_view(mmss(playback_.sleep_remaining_seconds())));
                u.wake(u.now + 1.0);
            } else {
                sub = std::string(lyren::tr("Pause playback after a set duration"));
            }
            dialog_title(u, r, lyren::tr("Sleep timer"), sub);
            const ui::Id field = u.id("sleep-minutes");
            if (std::exchange(sleep_focus_, false)) {
                u.focus = field;
            }
            bool submit = u.text_box(field, {r.x, r.y + 66, r.w, 38}, sleep_input_, lyren::tr("Minutes (e.g. 25)"));
            constexpr std::array<int, 4> presets{15, 30, 45, 60};
            float cx = r.x;
            const float cy = r.y + 114;
            for (int m : presets) {
                const auto lbl = small_format<16>("{}m", m);
                const float cw = u.chip_width(lbl);
                if (u.chip(u.id(static_cast<uint64_t>(m)), {cx, cy, cw, 28}, lbl, false)) {
                    playback_.set_sleep_timer(std::chrono::minutes(m));
                    u.toast(lyren::trf("Sleep timer set for {} min", m), "clock");
                    u.close_modal();
                    return;
                }
                cx += cw + 8;
            }
            const float row2_y = r.y + 150;
            const std::string_view after_lbl = lyren::tr("After current song");
            const float after_w = u.chip_width(after_lbl, true);
            if (u.chip(u.id("sleep-after-track"), {r.x, row2_y, after_w, 28}, after_lbl, smode == Playback::SleepMode::after_track, "skip-forward")) {
                playback_.set_sleep_after_track();
                u.toast(std::string(lyren::tr("Will pause after current song")), "clock");
                u.close_modal();
                return;
            }
            if (active) {
                const std::string_view cancel_lbl = lyren::tr("Cancel timer");
                const float cancel_w = u.chip_width(cancel_lbl, true);
                if (u.chip(u.id("sleep-cancel"), {r.x + after_w + 8, row2_y, cancel_w, 28}, cancel_lbl, false, "x")) {
                    playback_.cancel_sleep_timer();
                    u.toast(std::string(lyren::tr("Sleep timer cancelled")), "clock");
                    u.close_modal();
                    return;
                }
            }
            int mins = 0;
            const std::string_view sv = trim(sleep_input_);
            const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), mins);
            const bool valid = ec == std::errc{} && ptr == sv.data() + sv.size() && mins >= 1 && mins <= 1440;
            submit |= dialog_actions(u, r, lyren::tr("Start"), valid);
            if (submit && valid && u.modal_open()) {
                playback_.set_sleep_timer(std::chrono::minutes(mins));
                u.toast(lyren::trf("Sleep timer set for {} min", mins), "clock");
                u.close_modal();
            }
        });
    }

    void Dialogs::export_playlist_menu(ui::Ui &ui, float x, float y, std::string name, std::vector<Track> tracks) {
        if (tracks.empty()) {
            ui.toast(std::string(lyren::tr("No songs here yet")), "download");
            return;
        }
        auto write_file = [&ui](std::string_view pl_name, std::string_view ext, const std::string &content) {
            const auto dir = playlists_dir();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (ec) {
                ui.toast(std::string(lyren::tr("Could not export playlist")), "triangle-alert", true);
                return;
            }
            const std::string stem = sanitize_filename(pl_name);
            std::filesystem::path target = dir / std::format("{}.{}", stem, ext);
            for (int n = 1; std::filesystem::exists(target, ec) && n < 100; ++n) {
                target = dir / std::format("{}-{}.{}", stem, n, ext);
            }
            std::ofstream out(target, std::ios::binary | std::ios::trunc);
            if (out.write(content.data(), static_cast<std::streamsize>(content.size())) && out.good()) {
                ui.toast(lyren::trf("Exported: {}", target.filename().string()), "download");
            } else {
                ui.toast(std::string(lyren::tr("Could not export playlist")), "triangle-alert", true);
            }
        };
        auto shared = std::make_shared<std::vector<Track>>(std::move(tracks));
        std::vector<ui::MenuItem> items;
        items.push_back({"download", std::string(lyren::tr("Export M3U8")), [write_file, name, shared] {
                             write_file(name, "m3u8", export_playlist_m3u8(name, *shared));
                         }});
        items.push_back({"download", std::string(lyren::tr("Export JSON")), [write_file, name, shared] {
                             write_file(name, "json", export_playlist_json(name, *shared));
                         }});
        items.push_back({"download", std::string(lyren::tr("Export plain text")), [write_file, name, shared] {
                             write_file(name, "txt", export_playlist_text(*shared));
                         }});
        items.push_back({});
        items.push_back({"copy", std::string(lyren::tr("Copy as text")), [&ui, shared] {
                             ui.copy = export_playlist_text(*shared);
                             ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
                         }});
        ui.open_menu(x, y, std::move(items));
    }

    struct Dialogs::ImportJob {
        std::string name;
        std::string source_input;
        std::string initial_content;
        std::filesystem::path base_dir;
        std::optional<ParsedImport> initial_parsed;
        int target_idx = 0; // 0 = Auto, 1..N = online platforms
        std::vector<std::pair<SourceKey, std::string>> targets;
        MigrationProgress progress;
        std::string error;
        bool focus_name = true;
        bool done_close = false;
        bool cancelled = false;
    };

    void Dialogs::import_playlist(ui::Ui &ui, std::string initial_content, std::string initial_name, std::filesystem::path base_dir) {
        auto job = std::make_shared<ImportJob>();
        job->name = std::move(initial_name);
        job->initial_content = std::move(initial_content);
        job->base_dir = std::move(base_dir);
        if (!job->initial_content.empty()) {
            job->initial_parsed = parse_playlist_import(job->initial_content, PlaylistFormat::auto_detect, job->base_dir);
        }
        for (const auto &entry : env_.providers.entries()) {
            if (entry.source != Source::local && entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                job->targets.push_back({{entry.source, entry.instance}, std::string(lyren::tr(entry.short_name))});
            }
        }
        ui.open_modal(500, 360, [this, job](ui::Ui &u, Rect r) {
            import_modal(u, r, job);
        });
    }

    void Dialogs::import_modal(ui::Ui &ui, Rect r, const std::shared_ptr<ImportJob> &job) {
        if (job->done_close) {
            ui.close_modal();
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        dialog_title(ui, r, lyren::tr("Import playlist"), lyren::tr("M3U8, JSON, or plain text (Artist - Title)"));

        float y = r.y + 66;
        const bool busy = job->progress.running;
        {
            ui::Enabled editable(ui, !busy);
            const ui::Id name_id = ui.id("import-name");
            if (std::exchange(job->focus_name, false)) {
                ui.focus = name_id;
            }
            ui.text_box(name_id, {r.x, y, r.w, 38}, job->name, lyren::tr("Playlist name"));
            y += 48;
            if (job->initial_parsed) {
                const Rect info{r.x, y, r.w, 38};
                p.rect(info, t.fill(0.9f), t.radius_s(), t.surface_edge(), 1);
                ui.label(info.inset(12, 0), lyren::trf("Loaded file · {} entries", job->initial_parsed->entries.size()), t.style(type::label, t.text));
                y += 48;
            } else {
                ui.text_box(ui.id("import-source"), {r.x, y, r.w, 38}, job->source_input, lyren::tr("File path (.m3u8 / .json / .txt) or Artist - Title"));
                y += 48;
            }

            if (!job->targets.empty()) {
                ui.label({r.x, y, r.w, 20}, lyren::tr("Match platform"), t.style(type::caption, t.text_dim));
                y += 24;
                float cx = r.x;
                const auto auto_lbl = lyren::tr("Auto");
                const float aw = ui.chip_width(auto_lbl);
                if (ui.chip(ui.id("import-auto"), {cx, y, aw, 28}, auto_lbl, job->target_idx == 0)) {
                    job->target_idx = 0;
                }
                cx += aw + 8;
                for (size_t i = 0; i < job->targets.size(); ++i) {
                    const float cw = ui.chip_width(job->targets[i].second);
                    if (cx + cw > r.right()) {
                        cx = r.x;
                        y += 34;
                    }
                    if (ui.chip(ui.id(static_cast<uint64_t>(0x40 + i)), {cx, y, cw, 28}, job->targets[i].second, job->target_idx == static_cast<int>(i + 1))) {
                        job->target_idx = static_cast<int>(i + 1);
                    }
                    cx += cw + 8;
                }
                y += 38;
            }
        }

        if (busy) {
            const float ratio = job->progress.total > 0 ? static_cast<float>(job->progress.done) / static_cast<float>(job->progress.total) : 0.f;
            const Rect track_r{r.x, y + 6, r.w, 4};
            p.rect(track_r, t.fill(1.4f), 2);
            if (ratio > 0) {
                p.rect({track_r.x, track_r.y, track_r.w * std::clamp(ratio, 0.f, 1.f), 4}, t.accent, 2);
            }
            ui.label({r.x, y + 16, r.w, 18}, lyren::trf("Matching {}/{} · {} matched", job->progress.done, job->progress.total, job->progress.matched),
                     t.style(type::caption, t.text_dim, text::tabular_nums));
            if (!job->progress.current.empty()) {
                ui.label({r.x, y + 36, r.w, 18}, job->progress.current, t.style(type::caption, t.faint()));
            }
            y += 62;
        } else if (!job->error.empty()) {
            ui.label({r.x, y, r.w, 22}, lyren::tr(job->error), t.style(type::caption, t.danger));
            y += 28;
        }

        ui.resize_modal(500, std::clamp(y - r.y + 84, 290.f, ui.height - 96));

        const bool has_input = !job->initial_content.empty() || !trim(job->source_input).empty();
        if (busy) {
            const auto cancel_lbl = lyren::tr("Cancel");
            const float cw = ui.button_width(cancel_lbl);
            if (ui.button(ui.id("import-cancel"), {r.right() - cw, r.bottom() - ui::control::large, cw, ui::control::large}, cancel_lbl, ui::ButtonKind::secondary)) {
                job->cancelled = true;
                ui.close_modal();
            }
            return;
        }
        if (dialog_actions(ui, r, lyren::tr("Import"), has_input)) {
            std::string auto_name = std::string(trim(job->name));
            ParsedImport parsed;
            if (job->initial_parsed) {
                parsed = *job->initial_parsed;
            } else {
                std::string content;
                std::filesystem::path base = job->base_dir;
                const std::string_view raw = trim(job->source_input);
                if (raw.find('\n') == std::string_view::npos) {
                    const auto path = expand_user_path(raw);
                    std::error_code ec;
                    if (std::filesystem::is_regular_file(path, ec)) {
                        std::ifstream in(path, std::ios::binary);
                        if (in) {
                            std::ostringstream ss;
                            ss << in.rdbuf();
                            content = ss.str();
                            base = path.parent_path();
                            if (auto_name.empty()) {
                                auto_name = path.stem().string();
                            }
                        }
                    }
                }
                if (content.empty()) {
                    content = std::string(raw);
                }
                parsed = parse_playlist_import(content, PlaylistFormat::auto_detect, base);
            }
            if (parsed.entries.empty()) {
                job->error = "No songs found in input";
                return;
            }
            if (auto_name.empty()) {
                auto_name = parsed.name.empty() ? std::string(lyren::tr("Imported playlist")) : parsed.name;
            }
            job->error.clear();
            job->cancelled = false;
            job->progress = {.done = 0, .total = parsed.entries.size(), .matched = 0, .skipped = 0, .running = true};
            std::optional<SourceKey> target;
            if (job->target_idx > 0 && static_cast<size_t>(job->target_idx - 1) < job->targets.size()) {
                target = job->targets[static_cast<size_t>(job->target_idx - 1)].first;
            }
            spawn(run_import(job, std::move(auto_name), std::move(parsed.entries), std::move(target)));
        }
    }

    Task<void> Dialogs::run_import(std::weak_ptr<ImportJob> weak, std::string name, std::vector<ImportEntry> entries, std::optional<SourceKey> target) {
        const std::weak_ptr<int> alive = life_;
        if (weak.expired()) {
            co_return;
        }
        auto is_cancelled = [alive, weak] {
            auto st = weak.lock();
            return alive.expired() || !st || st->cancelled;
        };
        auto resolved = co_await resolve_import_entries(
            env_, std::move(entries), std::move(target),
            [this, alive, weak](const MigrationProgress &pr) {
                if (alive.expired()) {
                    return;
                }
                if (auto st = weak.lock()) {
                    st->progress = pr;
                    env_.redraw();
                }
            },
            is_cancelled);
        if (is_cancelled()) {
            co_return;
        }
        if (auto st = weak.lock()) {
            st->progress.running = false;
            if (resolved.empty()) {
                st->error = "No matching songs found";
                env_.redraw();
                co_return;
            }
            const std::string id = local_playlists_.create(name, resolved);
            if (!id.empty()) {
                if (auto created = local_playlists_.card(id)) {
                    browser_.open(*created);
                }
            }
            env_.notify(lyren::trf("Imported {} songs", resolved.size()), "upload");
            st->done_close = true;
            env_.redraw();
        }
    }

    struct Dialogs::MigrateJob {
        std::string name;
        std::vector<Track> tracks;
        int target_idx = 0;
        bool create_online = false;
        std::vector<std::pair<SourceKey, std::string>> targets;
        MigrationProgress progress;
        std::string error;
        bool done_close = false;
        bool cancelled = false;
    };

    void Dialogs::migrate_playlist(ui::Ui &ui, std::string name, std::vector<Track> tracks) {
        if (tracks.empty()) {
            ui.toast(std::string(lyren::tr("No songs here yet")), "arrow-left-right");
            return;
        }
        auto job = std::make_shared<MigrateJob>();
        job->name = std::move(name);
        job->tracks = std::move(tracks);
        for (const auto &entry : env_.providers.entries()) {
            if (entry.source != Source::local && entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                job->targets.push_back({{entry.source, entry.instance}, std::string(lyren::tr(entry.name))});
            }
        }
        if (job->targets.empty()) {
            ui.toast(std::string(lyren::tr("No other platforms available")), "arrow-left-right");
            return;
        }
        ui.open_modal(480, 320, [this, job](ui::Ui &u, Rect r) {
            migrate_modal(u, r, job);
        });
    }

    void Dialogs::migrate_modal(ui::Ui &ui, Rect r, const std::shared_ptr<MigrateJob> &job) {
        if (job->done_close) {
            ui.close_modal();
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        dialog_title(ui, r, lyren::tr("Migrate to platform"), lyren::trf("{} · {} songs", job->name, job->tracks.size()));

        float y = r.y + 66;
        const bool busy = job->progress.running;
        const auto &chosen = job->targets[static_cast<size_t>(std::clamp(job->target_idx, 0, static_cast<int>(job->targets.size()) - 1))];
        const bool can_online = env_.provider(chosen.first.source, chosen.first.instance).capabilities.playlist_edit && env_.signed_in(chosen.first.source, chosen.first.instance);
        if (!can_online) {
            job->create_online = false;
        }
        {
            ui::Enabled editable(ui, !busy);
            ui.label({r.x, y, r.w, 20}, lyren::tr("Target platform"), t.style(type::caption, t.text_dim));
            y += 24;
            float cx = r.x;
            for (size_t i = 0; i < job->targets.size(); ++i) {
                const float cw = ui.chip_width(job->targets[i].second);
                if (cx + cw > r.right()) {
                    cx = r.x;
                    y += 34;
                }
                if (ui.chip(ui.id(static_cast<uint64_t>(0x80 + i)), {cx, y, cw, 28}, job->targets[i].second, job->target_idx == static_cast<int>(i))) {
                    job->target_idx = static_cast<int>(i);
                }
                cx += cw + 8;
            }
            y += 42;
            {
                ui::Enabled allow(ui, can_online);
                ui.label({r.x, y, r.w - 56, 20}, lyren::tr("Create playlist on target platform"), t.style(type::body, can_online ? t.text : t.text_dim));
                ui.label({r.x, y + 21, r.w - 56, 18},
                         can_online ? lyren::tr("Otherwise saves as a new local playlist") : lyren::tr("Sign in on the target platform to create online"),
                         t.style(type::caption, t.text_dim));
                ui.toggle(ui.id("migrate-online"), {r.right() - 40, y + 8, 40, 22}, job->create_online);
            }
            y += 50;
        }

        if (busy) {
            const float ratio = job->progress.total > 0 ? static_cast<float>(job->progress.done) / static_cast<float>(job->progress.total) : 0.f;
            const Rect track_r{r.x, y + 4, r.w, 4};
            p.rect(track_r, t.fill(1.4f), 2);
            if (ratio > 0) {
                p.rect({track_r.x, track_r.y, track_r.w * std::clamp(ratio, 0.f, 1.f), 4}, t.accent, 2);
            }
            ui.label({r.x, y + 14, r.w, 18}, lyren::trf("Matching {}/{} · {} matched", job->progress.done, job->progress.total, job->progress.matched),
                     t.style(type::caption, t.text_dim, text::tabular_nums));
            if (!job->progress.current.empty()) {
                ui.label({r.x, y + 34, r.w, 18}, job->progress.current, t.style(type::caption, t.faint()));
            }
            y += 60;
        } else if (!job->error.empty()) {
            ui.label({r.x, y, r.w, 22}, lyren::tr(job->error), t.style(type::caption, t.danger));
            y += 28;
        }

        ui.resize_modal(480, std::clamp(y - r.y + 80, 270.f, ui.height - 96));

        if (busy) {
            const auto cancel_lbl = lyren::tr("Cancel");
            const float cw = ui.button_width(cancel_lbl);
            if (ui.button(ui.id("migrate-cancel"), {r.right() - cw, r.bottom() - ui::control::large, cw, ui::control::large}, cancel_lbl, ui::ButtonKind::secondary)) {
                job->cancelled = true;
                ui.close_modal();
            }
            return;
        }
        if (dialog_actions(ui, r, lyren::tr("Start migration"), true)) {
            std::vector<ImportEntry> entries;
            entries.reserve(job->tracks.size());
            for (const auto &tr : job->tracks) {
                entries.push_back({.title = tr.title, .artist = tr.artist, .duration = static_cast<int>(tr.duration)});
            }
            job->error.clear();
            job->cancelled = false;
            job->progress = {.done = 0, .total = entries.size(), .matched = 0, .skipped = 0, .running = true};
            const std::string target_name = std::format("{} ({})", job->name, chosen.second);
            spawn(run_migrate(job, target_name, std::move(entries), chosen.first, job->create_online && can_online));
        }
    }

    Task<void> Dialogs::run_migrate(std::weak_ptr<MigrateJob> weak, std::string name, std::vector<ImportEntry> entries, SourceKey target, bool create_online) {
        const std::weak_ptr<int> alive = life_;
        if (weak.expired()) {
            co_return;
        }
        auto is_cancelled = [alive, weak] {
            auto st = weak.lock();
            return alive.expired() || !st || st->cancelled;
        };
        auto resolved = co_await resolve_import_entries(
            env_, std::move(entries), target,
            [this, alive, weak](const MigrationProgress &pr) {
                if (alive.expired()) {
                    return;
                }
                if (auto st = weak.lock()) {
                    st->progress = pr;
                    env_.redraw();
                }
            },
            is_cancelled);
        if (is_cancelled()) {
            co_return;
        }
        if (auto st = weak.lock()) {
            st->progress.running = false;
            if (resolved.empty()) {
                st->error = "No matching songs found";
                env_.redraw();
                co_return;
            }
            if (create_online) {
                spawn(library_.create_playlist(target.source, name, false, std::move(resolved)));
            } else {
                const std::string id = local_playlists_.create(name, resolved);
                if (!id.empty()) {
                    if (auto created = local_playlists_.card(id)) {
                        browser_.open(*created);
                    }
                }
                env_.notify(lyren::trf("Migrated {} songs", resolved.size()), "arrow-left-right");
            }
            st->done_close = true;
            env_.redraw();
        }
    }

    void Dialogs::manage_local_folders(ui::Ui &ui) {
        folder_input_.clear();
        folder_focus_ = true;
        ui.open_modal(520, 380, [this](ui::Ui &u, Rect r) {
            folders_modal(u, r);
        });
    }

    void Dialogs::folders_modal(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        dialog_title(ui, r, lyren::tr("Local music folders"), lyren::tr("Scanned for MP3, FLAC, OGG, and M4A files"));

        const float input_y = r.y + 66;
        const auto add_lbl = lyren::tr("Add");
        const float add_w = ui.button_width(add_lbl, true);
        const ui::Id field = ui.id("folder-path-input");
        if (std::exchange(folder_focus_, false)) {
            ui.focus = field;
        }
        bool submit = ui.text_box(field, {r.x, input_y, r.w - add_w - 8, 36}, folder_input_, lyren::tr("Folder path (e.g. ~/Music)"));
        submit |= ui.button(ui.id("folder-add-btn"), {r.right() - add_w, input_y, add_w, 36}, add_lbl, ui::ButtonKind::tonal, "plus");
        if (submit) {
            const std::string_view raw = trim(folder_input_);
            if (!raw.empty()) {
                const auto expanded = expand_user_path(raw);
                std::error_code ec;
                if (!std::filesystem::is_directory(expanded, ec)) {
                    ui.toast(std::string(lyren::tr("Folder does not exist")), "triangle-alert", true);
                } else {
                    std::error_code canon_ec;
                    std::filesystem::path resolved_path = std::filesystem::weakly_canonical(expanded, canon_ec);
                    if (canon_ec || resolved_path.empty()) {
                        resolved_path = expanded.lexically_normal();
                    }
                    const std::string canonical = resolved_path.string();
                    auto folders = env_.config.local.folders;
                    if (std::ranges::find(folders, canonical) == folders.end()) {
                        folders.push_back(canonical);
                        shell_.set_setting("local", "folders", toml_string_array(folders));
                        ui.toast(std::string(lyren::tr("Folder added")), "folder");
                    }
                    folder_input_.clear();
                }
            }
        }

        const auto &folders = env_.config.local.folders;
        const float list_top = input_y + 48;
        const float footer_h = 48;
        const Rect list_view{r.x, list_top, r.w, std::max(80.f, r.bottom() - footer_h - list_top)};
        constexpr float row_h = 42.f;
        const float list_h = std::max(list_view.h, static_cast<float>(folders.size()) * row_h);
        const float off = ui.begin_scroll(ui.id("local-folders-list"), list_view, list_h);
        if (folders.empty()) {
            empty(ui, list_view, "folder", lyren::tr("No folders added"));
        } else {
            int remove_idx = -1;
            ui.push_id(ui.id("folder-rows"));
            for (size_t i = 0; i < folders.size(); ++i) {
                const Rect row{list_view.x, list_view.y + static_cast<float>(i) * row_h - off, list_view.w, row_h};
                p.rect(row.inset(0, 2), t.fill(0.75f), t.radius_s());
                p.icon("folder", {row.x + 12, row.y + (row.h - 16) / 2, 16, 16}, t.accent);
                ui.label({row.x + 36, row.y, std::max(0.f, row.w - 76), row.h}, folders[i], t.style(type::label, t.text));
                if (ui.icon_button(ui.id(static_cast<uint64_t>(i)), {row.right() - 34, row.y + (row.h - 28) / 2, 28, 28}, "x", 14, false, lyren::tr("Remove"))) {
                    remove_idx = static_cast<int>(i);
                }
            }
            ui.pop_id();
            if (remove_idx >= 0) {
                auto next = folders;
                next.erase(next.begin() + remove_idx);
                shell_.set_setting("local", "folders", toml_string_array(next));
            }
        }
        ui.end_scroll();

        const float by = r.bottom() - ui::control::large;
        const auto done_lbl = lyren::tr("Done");
        const float done_w = ui.button_width(done_lbl);
        if (ui.button(ui.id("folders-done"), {r.right() - done_w, by, done_w, ui::control::large}, done_lbl, ui::ButtonKind::primary)) {
            ui.close_modal();
            return;
        }
        float left_right = r.right() - done_w - 8;
        if (local_) {
            const auto rescan_lbl = lyren::tr("Rescan");
            const float rw = ui.button_width(rescan_lbl, true);
            ui::Enabled idle(ui, !local_->scanning());
            if (ui.button(ui.id("folders-rescan"), {left_right - rw, by, rw, ui::control::large}, rescan_lbl, ui::ButtonKind::secondary, "refresh-cw")) {
                local_->rescan();
            }
            left_right -= rw + 12;
            const std::string status = local_->scanning() ? std::string(lyren::tr("Scanning folders...")) : lyren::trf("{} songs", local_->all_tracks().size());
            ui.label({r.x, by, std::max(0.f, left_right - r.x), ui::control::large}, status, t.style(type::caption, t.text_dim));
        }
    }

    void Dialogs::link_menu(ui::Ui &ui, float x, float y, const Card &card) {
        auto link = share_url(card);
        if (link.empty()) {
            return;
        }
        std::vector<ui::MenuItem> items;
        items.push_back({"link", std::string(lyren::tr("Copy link")), [&ui, link = std::move(link)] {
                             ui.copy = link;
                             ui.toast(std::string(lyren::tr("Link copied")), "link");
                         }});
        ui.open_menu(x, y, std::move(items));
    }

    void Dialogs::show_picture(ui::Ui &ui, std::string url, float aspect) {
        const float safe_aspect = std::clamp(aspect > 0 ? aspect : 1.f, 0.25f, 4.f);
        float w = ui.width * 0.84f, h = w / safe_aspect;
        if (h > ui.height * 0.84f) {
            h = ui.height * 0.84f, w = h * safe_aspect;
        }
        ui.open_modal(
            std::round(w), std::round(h),
            [this, url = std::move(url)](ui::Ui &u, Rect r) {
                auto &p = u.painter();
                const auto &t = u.theme();
                const auto &e = images_.picture(url, 1024);
                p.shadow({r.x, r.y + 12, r.w, r.h}, t.radius_l(), 48, t.shadow);
                if (e.ready) {
                    p.image(r, e.tex, t.radius_l(), white, cover_uv(static_cast<float>(e.w) / static_cast<float>(std::max(e.h, 1u)), r.w / r.h));
                } else if (e.failed || url.empty()) {
                    p.rect(r, t.elevated, t.radius_l());
                    empty(u, r, "cloud-off", lyren::tr("Could not load this"));
                } else {
                    p.rect(r, t.elevated, t.radius_l());
                    u.spinner(ui::center(r, 24, 24), t.text_dim, 2);
                }
                float rx = 0, ry = 0;
                if (u.context_click(r, &rx, &ry)) {
                    picture_menu(u, rx, ry, url);
                }
                const auto it = u.interact(u.id("picture-view"), r);
                if (it.hovered) {
                    u.cursor = wl::Cursor::pointer;
                }
                if (it.clicked) {
                    u.close_modal();
                }
            },
            true);
    }

    void Dialogs::picture_menu(ui::Ui &ui, float x, float y, std::string url) {
        if (url.empty()) {
            return;
        }
        std::vector<ui::MenuItem> items;
        items.push_back({"copy", std::string(lyren::tr("Copy image")), [this, url] {
                             copy_image(url);
                         }});
        items.push_back({"download", std::string(lyren::tr("Save image")), [this, url = std::move(url)] {
                             save_image(std::move(url));
                         }});
        ui.open_menu(x, y, std::move(items));
    }

    void Dialogs::copy_image(std::string url) {
        if (url.empty()) {
            return;
        }
        Loop *loop = &env_.loop;
        std::weak_ptr<int> alive = life_;
        env_.http.request({.url = std::move(url)}, [this, loop, alive = std::move(alive)](net::Response r) {
            std::string png;
            if (r.error.empty() && r.status >= 200 && r.status < 300 && !r.body.empty()) {
                const auto raw = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(r.body.data()), r.body.size());
                if (gfx::image_extension(raw) == "png") {
                    png = std::move(r.body);
                } else {
                    std::string err;
                    if (const gfx::Image img = gfx::decode_fit(raw, 4096, err); img.w > 0 && img.h > 0 && !img.px.empty()) {
                        png = gfx::encode_png(img);
                    }
                }
            }
            loop->post([this, alive, png = std::move(png)]() mutable {
                if (alive.expired()) {
                    return;
                }
                if (png.empty()) {
                    env_.notify(std::string(lyren::tr("Could not copy image")), "triangle-alert", true);
                    return;
                }
                shell_.pending_copy_data = ui::Ui::CopyData{std::move(png), "image/png"};
                env_.notify(std::string(lyren::tr("Image copied")), "copy");
                env_.redraw();
            });
        });
    }

    void Dialogs::save_image(std::string url) {
        if (url.empty()) {
            return;
        }
        Loop *loop = &env_.loop;
        std::weak_ptr<int> alive = life_;
        env_.http.request({.url = std::move(url)}, [this, loop, alive = std::move(alive)](net::Response r) {
            std::string saved_name;
            if (r.error.empty() && r.status >= 200 && r.status < 300 && !r.body.empty()) {
                const auto raw = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(r.body.data()), r.body.size());
                const std::string_view ext = gfx::image_extension(raw);
                const auto dir = pictures_dir();
                std::error_code ec;
                std::filesystem::create_directories(dir, ec);
                if (!ec) {
                    const std::time_t now = std::time(nullptr);
                    std::tm local{};
                    localtime_r(&now, &local);
                    const std::string stem =
                        std::format("lyren-{:04}{:02}{:02}-{:02}{:02}{:02}", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
                    std::filesystem::path target = dir / std::format("{}.{}", stem, ext);
                    for (int n = 1; std::filesystem::exists(target, ec) && n < 100; ++n) {
                        target = dir / std::format("{}-{}.{}", stem, n, ext);
                    }
                    std::ofstream out(target, std::ios::binary | std::ios::trunc);
                    if (out.write(r.body.data(), static_cast<std::streamsize>(r.body.size())) && out.good()) {
                        saved_name = target.filename().string();
                    }
                }
            }
            loop->post([this, alive, saved_name = std::move(saved_name)]() mutable {
                if (alive.expired()) {
                    return;
                }
                if (saved_name.empty()) {
                    env_.notify(std::string(lyren::tr("Could not save image")), "triangle-alert", true);
                    return;
                }
                env_.notify(lyren::trf("Image saved: {}", saved_name), "download");
            });
        });
    }

    struct Dialogs::Alternatives {
        struct Row {
            SourceKey key;
            std::string name;
            bool searching = true;
            bool probing = false;
            std::optional<Track> match;
            std::optional<Stream> stream;
            std::string error;
        };
        Track target;
        std::vector<Row> rows;
    };

    void Dialogs::find_alternatives(ui::Ui &ui, Track track) {
        auto state = std::make_shared<Alternatives>();
        state->target = std::move(track);
        for (const auto &entry : env_.providers.entries()) {
            if (entry.source == state->target.source && entry.instance == state->target.instance) {
                continue;
            }
            if (!entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                continue;
            }
            state->rows.push_back({.key = {entry.source, entry.instance}, .name = std::string(lyren::tr(entry.name))});
        }
        if (state->rows.empty()) {
            ui.toast(std::string(lyren::tr("No other platforms available")), "arrow-left-right");
            return;
        }
        const Quality quality = env_.config.playback.quality;
        for (size_t i = 0; i < state->rows.size(); ++i) {
            spawn(probe_alternative(state, i, state->target, state->rows[i].key, quality));
        }
        ui.open_modal(520, 360, [this, state](ui::Ui &u, Rect r) {
            alternatives_modal(u, r, state);
        });
    }

    Task<void> Dialogs::probe_alternative(std::weak_ptr<Alternatives> weak, size_t index, Track target, SourceKey source, Quality quality) {
        const std::weak_ptr<int> alive = life_;
        const std::string q = match_query(target);
        if (q.empty()) {
            if (auto st = weak.lock(); st && !alive.expired()) {
                st->rows[index].searching = false;
                st->rows[index].error = "No matching song found";
                env_.redraw();
            }
            co_return;
        }
        Provider &prov = env_.provider(source.source, source.instance);
        auto res = co_await prov.search(q, SearchKind::tracks, 0, 10);
        if (alive.expired() || weak.expired()) {
            co_return;
        }
        std::optional<Track> best;
        int best_score = -1;
        if (res) {
            for (const auto &cand : res->tracks) {
                if (const auto m = score_match(target, cand); m.acceptable && m.score > best_score) {
                    best_score = m.score;
                    best = cand;
                }
            }
        }
        if (!best) {
            if (auto st = weak.lock()) {
                st->rows[index].searching = false;
                st->rows[index].error = res ? "No matching song found" : "Currently unavailable";
                env_.redraw();
            }
            co_return;
        }
        if (auto st = weak.lock()) {
            st->rows[index].match = *best;
            st->rows[index].searching = false;
            st->rows[index].probing = true;
            env_.redraw();
        }
        auto stream = co_await prov.stream(*best, quality);
        if (alive.expired()) {
            co_return;
        }
        if (auto st = weak.lock()) {
            auto &row = st->rows[index];
            row.probing = false;
            if (stream) {
                row.stream = std::move(*stream);
            } else {
                row.error = "Currently unavailable";
            }
            env_.redraw();
        }
    }

    void Dialogs::alternatives_modal(ui::Ui &ui, Rect r, const std::shared_ptr<Alternatives> &state) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const std::string sub = state->target.title + (state->target.artist.empty() ? "" : " · " + state->target.artist);
        dialog_title(ui, r, lyren::tr("Find on other platforms"), sub);
        constexpr float top = 66.f, row_h = 64.f;
        p.rect({r.x, r.y + top - 6, r.w, 1}, t.line(0.8f));
        const float list_h = static_cast<float>(state->rows.size()) * row_h;
        ui.resize_modal(std::min(520.f, ui.width - 40), std::min(ui.height - 96, top + list_h + 44));

        const Rect view{r.x - 6, r.y + top, r.w + 12, std::max(0.f, r.h - top)};
        const bool scrolls = list_h > view.h + 1;
        const float content_w = view.w - (scrolls ? 10.f : 0.f);
        const float off = ui.begin_scroll(ui.id("alternatives-scroll"), view, list_h);

        std::optional<Track> play_now_track, play_next_track;
        ui.push_id(ui.id("alternatives-rows"));
        for (size_t i = 0; i < state->rows.size(); ++i) {
            const auto &row = state->rows[i];
            const Rect rr{view.x, view.y + static_cast<float>(i) * row_h - off, content_w, row_h};
            const bool active = row.searching || row.probing;
            const bool playable = !active && row.match && row.stream;
            const ui::Id rid = ui.id(static_cast<uint64_t>(i));
            const float hot = playable ? ui.anim(rid, ui.pointing(rr) ? 1.f : 0.f, pace::quick) : 0.f;
            if (hot > 0) {
                p.rect(rr.inset(0, 2), t.fill(0.85f * hot), t.radius_s());
            }

            const Rect art{rr.x + 6, rr.y + (rr.h - 40) / 2, 40, 40};
            if (row.match) {
                Fade f(p, playable || active ? 1.f : 0.55f);
                cover(ui, art, row.match->cover, t.radius_s());
                if (hot > 0) {
                    p.rect(art, ui::Color{0, 0, 0, 0.36f * hot}, t.radius_s());
                    Rect glyph = ui::center(art, 14, 14);
                    glyph.x += 1;
                    p.icon("play-fill", glyph, white.with_alpha(hot));
                }
            } else {
                p.rect(art, t.fill(0.65f), t.radius_s());
                p.icon("music", ui::center(art, 16, 16), t.faint());
            }

            float right_x = rr.right() - 6;
            if (active) {
                ui.spinner(ui::center({right_x - 28, rr.y, 28, rr.h}, 16, 16), t.text_dim, 2);
                right_x -= 36;
            } else if (playable) {
                const Rect next_r{right_x - ui::control::small, rr.y + (rr.h - ui::control::small) / 2, ui::control::small, ui::control::small};
                if (ui.icon_button(ui::sub_id(rid, 0x2), next_r, "list-start", 15, false, lyren::tr("Play next"))) {
                    play_next_track = *row.match;
                }
                right_x = next_r.x - 10;
            }

            const float tx = art.right() + 12;
            const float tw = std::max(0.f, right_x - tx);
            const auto name_st = t.style(type::body, playable || active ? t.text : t.text_dim, playable ? text::medium : 0);
            const auto sub_st = t.style(type::caption, playable || active ? t.text_dim : t.faint());

            std::string_view tag;
            bool high_quality = false;
            if (!active) {
                if (row.stream) {
                    tag = row.stream->trial ? lyren::tr("Preview") : !row.stream->level.empty() ? quality_name(row.stream->level) : lyren::tr("Playable");
                    high_quality =
                        !row.stream->trial && (row.stream->level == "lossless" || row.stream->level == "hires" || row.stream->level == "jyeffect" || row.stream->level == "sky" ||
                                               row.stream->level == "jymaster" || row.stream->level == "flac" || row.stream->level == "high");
                } else if (row.match) {
                    tag = lyren::tr("Unavailable");
                }
            }
            const float nw = p.text(tx, rr.y + 27, row.name, name_st, tw);
            if (!tag.empty() && nw + 16 < tw) {
                const float bx = tx + nw;
                const auto sep_st = t.style(type::caption, t.faint());
                const auto tag_st = t.style(type::caption, high_quality ? t.accent : row.stream && !row.stream->trial ? t.text_dim : t.faint(), high_quality ? text::medium : 0);
                const float sw = p.text(bx, rr.y + 27, " · ", sep_st, tw - nw);
                p.text(bx + sw, rr.y + 27, tag, tag_st, std::max(0.f, tw - nw - sw));
            }

            std::string detail;
            if (row.searching) {
                detail = std::string(lyren::tr("Searching..."));
            } else if (row.probing && row.match) {
                detail = std::format("{} · {}", row.match->title, lyren::tr("Checking playback..."));
            } else if (row.match) {
                detail = row.match->title;
                if (!row.match->artist.empty()) {
                    detail += " · " + row.match->artist;
                }
                if (row.match->duration > 0) {
                    detail += " · ";
                    detail += std::string_view(mmss(row.match->duration));
                }
            } else {
                detail = std::string(lyren::tr(row.error.empty() ? "No matching song found" : row.error));
            }
            p.text(tx, rr.y + 47, detail, sub_st, tw);

            if (playable) {
                const auto it = ui.interact(rid, rr);
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                if (it.clicked) {
                    play_now_track = *row.match;
                }
            }

            if (i + 1 < state->rows.size()) {
                p.rect({tx, rr.bottom() - 1, std::max(0.f, rr.right() - 6 - tx), 1}, t.line(0.42f));
            }
        }
        ui.pop_id();
        ui.end_scroll();

        if (play_now_track) {
            playback_.play_now(std::move(*play_now_track));
            ui.close_modal();
        } else if (play_next_track) {
            playback_.play_next(std::move(*play_next_track));
            ui.toast(std::string(lyren::tr("Added to play next")), "list-start");
        }
    }

} // namespace lyren
