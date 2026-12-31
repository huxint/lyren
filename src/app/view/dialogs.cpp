#include "app/view/dialogs.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>

#include "app/images.hpp"
#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/local_playlists.hpp"
#include "app/model/matcher.hpp"
#include "app/model/playback.hpp"
#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"
#include "gfx/image.hpp"
#include "local/local.hpp"
#include "sys/paths.hpp"

namespace lyren {

    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;

    namespace {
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

    struct Dialogs::PlaylistEditState {
        Card card;
        std::vector<Track> tracks;
        SourceKey source;
        std::string name;
        std::string about;
        std::string initial_about;
        std::optional<bool> initial_hidden;
        bool hidden = false;
        bool hidden_dirty = false;
        bool make_public = false;
        bool about_known = false;
        bool loading_meta = false;
        bool focus_name = true;
    };

    void Dialogs::edit_playlist(ui::Ui &ui, Card card, std::vector<Track> tracks, std::string about, bool about_known) {
        auto state = std::make_shared<PlaylistEditState>();
        state->source =
            card.id.empty() ? (tracks.empty() ? browser_.active_key() : SourceKey{tracks.front().source, tracks.front().instance}) : SourceKey{card.source, card.instance};
        state->name = card.title;
        state->about = about;
        state->initial_about = std::move(about);
        state->initial_hidden = card.hidden;
        state->hidden = card.hidden.value_or(false);
        state->about_known = about_known || card.id.empty();
        state->card = std::move(card);
        state->tracks = std::move(tracks);

        const auto &caps = provider(state->source).capabilities;
        const bool create = state->card.id.empty();
        if (!create && (caps.playlist_about || caps.playlist_privacy_edit || state->source.source == Source::netease) &&
            (!state->about_known || !state->initial_hidden.has_value())) {
            state->loading_meta = true;
            spawn(load_playlist_meta(state, state->card));
        }
        const bool with_about = !create && caps.playlist_about;
        const bool with_privacy = (create && caps.private_playlists) || (!create && (caps.playlist_privacy_edit || (state->source.source == Source::netease && state->hidden)));
        const float init_h = 226.f + (with_about ? 98.f : 0.f) + (with_privacy ? 64.f : 0.f);
        ui.open_modal(420, init_h, [this, state](ui::Ui &u, Rect r) {
            editor(u, r, state, false);
        });
    }

    Task<void> Dialogs::load_playlist_meta(std::weak_ptr<PlaylistEditState> weak, Card card) {
        const std::weak_ptr<int> alive = life_;
        auto res = co_await env_.provider(card).playlist(card);
        if (alive.expired()) {
            co_return;
        }
        if (auto st = weak.lock()) {
            st->loading_meta = false;
            if (res) {
                if (!st->about_known) {
                    st->initial_about = res->about;
                    st->about = res->about;
                    st->about_known = true;
                }
                if (res->hidden.has_value() && !st->initial_hidden.has_value()) {
                    st->initial_hidden = res->hidden;
                    if (!st->hidden_dirty) {
                        st->hidden = *res->hidden;
                    }
                }
            }
            env_.redraw();
        }
    }

    void Dialogs::edit_local_playlist(ui::Ui &ui, Card card, std::vector<Track> tracks) {
        auto state = std::make_shared<PlaylistEditState>();
        state->name = card.title;
        state->card = std::move(card);
        state->tracks = std::move(tracks);
        ui.open_modal(400, 220, [this, state](ui::Ui &u, Rect r) {
            editor(u, r, state, true);
        });
    }

    void Dialogs::editor(ui::Ui &ui, Rect r, const std::shared_ptr<PlaylistEditState> &state, bool local) {
        const auto &t = ui.theme();
        const Card &card = state->card;
        const bool create = card.id.empty();
        const auto &caps = local ? Capabilities{} : provider(state->source).capabilities;
        const std::string_view title = create ? lyren::tr(local ? "New local playlist" : "New playlist") : local ? lyren::tr("Rename playlist") : lyren::tr("Edit playlist");
        const std::string_view sub = local ? lyren::tr("Local playlists") : lyren::tr(env_.source_name(state->source));
        dialog_title(ui, r, title, sub, state->loading_meta ? 24.f : 0.f);
        if (state->loading_meta) {
            ui.spinner({r.right() - 56, r.y + 7, 16, 16}, t.text_dim, 2);
        }

        const bool with_about = !local && !create && caps.playlist_about;
        const bool ncm_make_public = !local && !create && !caps.playlist_privacy_edit && state->source.source == Source::netease && state->initial_hidden.value_or(false);
        const bool with_privacy = !local && ((create && caps.private_playlists) || (!create && (caps.playlist_privacy_edit || ncm_make_public)));
        const float want_h = (local ? 220.f : 226.f) + (with_about ? 98.f : 0.f) + (with_privacy ? 64.f : 0.f);
        ui.resize_modal(local ? 400.f : 420.f, want_h);

        const ui::Id field = ui.id(local ? "local-playlist-name" : "playlist-name");
        if (std::exchange(state->focus_name, false)) {
            ui.focus = field;
        }
        float y = r.y + 66;
        bool submit = ui.text_box(field, {r.x, y, r.w, 38}, state->name, lyren::tr("Playlist name"));
        y += 50;

        if (with_about) {
            ui::Enabled about_live(ui, state->about_known);
            ui.text_area(ui.id("playlist-about"), {r.x, y, r.w, 84}, state->about, state->loading_meta ? lyren::tr("Loading...") : lyren::tr("Description (optional)"));
            y += 98;
        }
        if (with_privacy) {
            if (ncm_make_public) {
                ui.label({r.x, y + 6, r.w - 60, 20}, lyren::tr("Make playlist public"), t.style(type::body, t.text));
                ui.label({r.x, y + 28, r.w - 60, 18}, lyren::tr("Anyone can view this playlist"), t.style(type::caption, t.text_dim));
                ui.toggle(ui.id("playlist-make-public"), {r.right() - 40, y + 15, 40, 22}, state->make_public);
            } else {
                ui.label({r.x, y + 6, r.w - 60, 20}, lyren::tr("Private playlist"), t.style(type::body, t.text));
                ui.label({r.x, y + 28, r.w - 60, 18}, lyren::tr("Only you can see it"), t.style(type::caption, t.text_dim));
                if (ui.toggle(ui.id("playlist-hidden"), {r.right() - 40, y + 15, 40, 22}, state->hidden)) {
                    state->hidden_dirty = true;
                }
            }
        }
        const auto name = trim(state->name);
        const bool busy = !local && library_.writing(state->source, card.id);
        submit |= dialog_actions(ui, r, create ? lyren::tr("Create") : lyren::tr("Save changes"), !busy && !name.empty());
        if (!submit || name.empty() || busy || !ui.modal_open()) {
            return;
        }
        ui.close_modal();
        if (local) {
            if (create) {
                if (const std::string id = local_playlists_.create(name, state->tracks); !id.empty()) {
                    if (state->tracks.empty()) {
                        if (auto created = local_playlists_.card(id)) {
                            browser_.open(*created);
                        }
                    } else {
                        env_.notify(lyren::trf("Added {} songs to {}", state->tracks.size(), name), "folder-plus");
                    }
                } else {
                    env_.notify(std::string(lyren::tr("Could not create playlist")), "triangle-alert", true);
                }
            } else if (name != card.title) {
                local_playlists_.rename(card.id, name);
            }
        } else if (create) {
            spawn(library_.create_playlist(state->source, std::string(name), state->hidden, std::move(state->tracks)));
        } else {
            PlaylistUpdate update{.name = std::string(name)};
            if (with_about && state->about_known && state->about != state->initial_about) {
                update.about = state->about;
            }
            if (!create && caps.playlist_privacy_edit && (state->initial_hidden ? state->hidden != *state->initial_hidden : state->hidden_dirty)) {
                update.hidden = state->hidden;
            } else if (ncm_make_public && state->make_public) {
                update.hidden = false;
            }
            if (update.name != card.title || update.about.has_value() || update.hidden.has_value()) {
                spawn(library_.update_playlist(card, std::move(update)));
            }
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
        std::optional<SourceKey> online_source;
        const SourceKey first_src{tracks.front().source, tracks.front().instance};
        if (provider(first_src).capabilities.playlist_edit && env_.signed_in(first_src) && std::ranges::all_of(tracks, [&first_src](const Track &tr) {
                return tr.source == first_src.source && tr.instance == first_src.instance;
            })) {
            online_source = first_src;
        }
        std::string sub = tracks.size() == 1 ? tracks.front().title + " · " + tracks.front().artist : lyren::trf("{} songs", tracks.size());
        ui.open_modal(420, 480, [this, online_source = std::move(online_source), selection_tag, sub = std::move(sub), tracks = std::move(tracks)](ui::Ui &u, Rect r) mutable {
            picker(u, r, online_source, sub, tracks, selection_tag);
        });
    }

    void Dialogs::picker(ui::Ui &ui, Rect r, std::optional<SourceKey> online_source, std::string_view sub, std::vector<Track> &tracks, uint64_t selection_tag) {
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
            const auto [hot, down] = ui.feel(id, it, pace::quick);
            if (hot > 0) {
                p.rect(row.inset(2 + down * 0.5f), t.fill(hot), t.radius_s());
            }
            const Rect art_box{row.x + 8, row.y + 8, 40, 40};
            if (art) {
                cover(ui, art_box, *art, t.radius_s(), "list-music");
            } else {
                p.rect(art_box, t.fill(1.4f), t.radius_s());
                p.icon("plus", ui::center(art_box, 18, 18), t.text_dim);
            }
            if (detail.empty()) {
                p.text(art_box.right() + 14, text_baseline_in(p, row, t.fs(type::body)), title, t.style(type::body, t.text), row.w - 78);
            } else {
                const auto [b1, b2] = two_line_baselines(p, row, t.fs(type::body), t.fs(type::caption), 4.f);
                p.text(art_box.right() + 14, b1, title, t.style(type::body, t.text), row.w - 78);
                p.text(art_box.right() + 14, b2, detail, t.style(type::caption, t.text_dim), row.w - 78);
            }
            return it.clicked;
        };

        bool create_local = false, create_online = false;
        std::optional<Card> picked_local, picked_online;
        float y = view.y - off;
        ui.label({r.x, y, r.w, head_h}, lyren::tr("Local playlists"), t.style(type::micro, t.faint(), text::semibold));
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
            ui.label({r.x, y, r.w, head_h}, lyren::tr(env_.source_name(*online_source)), t.style(type::micro, t.faint(), text::semibold));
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
        const float init_row2_w = ui.chip_width(lyren::tr("After current song"), true) +
                                  (playback_.sleep_mode() != Playback::SleepMode::off ? 8.f + ui.chip_width(lyren::tr("Cancel timer"), true) : 0.f);
        const float init_w = std::clamp(std::max(360.f, init_row2_w + 56.f), 360.f, std::max(360.f, ui.width - 40.f));
        ui.open_modal(init_w, 272, [this](ui::Ui &u, Rect r) {
            const auto smode = playback_.sleep_mode();
            const bool active = smode != Playback::SleepMode::off;
            const std::string_view after_lbl = lyren::tr("After current song");
            const std::string_view cancel_lbl = lyren::tr("Cancel timer");
            const float after_w = u.chip_width(after_lbl, true);
            const float cancel_w = active ? u.chip_width(cancel_lbl, true) : 0.f;
            const float want_w = std::clamp(std::max(360.f, after_w + (active ? 8.f + cancel_w : 0.f) + 56.f), 360.f, std::max(360.f, u.width - 40.f));
            const bool wrap_cancel = active && after_w + 8.f + cancel_w > r.w + 0.5f;
            u.resize_modal(want_w, wrap_cancel ? 308.f : 272.f);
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
                    u.replace_toast("sleep", lyren::trf("Sleep timer set for {} min", m), "clock");
                    u.close_modal();
                    return;
                }
                cx += cw + 8;
            }
            const float row2_y = r.y + 150;
            if (u.chip(u.id("sleep-after-track"), {r.x, row2_y, after_w, 28}, after_lbl, smode == Playback::SleepMode::after_track, "skip-forward")) {
                playback_.set_sleep_after_track();
                u.replace_toast("sleep", std::string(lyren::tr("Will pause after current song")), "clock");
                u.close_modal();
                return;
            }
            if (active) {
                const Rect cancel_r = wrap_cancel ? Rect{r.x, row2_y + 36, cancel_w, 28} : Rect{r.x + after_w + 8, row2_y, cancel_w, 28};
                if (u.chip(u.id("sleep-cancel"), cancel_r, cancel_lbl, false, "x")) {
                    playback_.cancel_sleep_timer();
                    u.replace_toast("sleep", std::string(lyren::tr("Sleep timer cancelled")), "clock");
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
                u.replace_toast("sleep", lyren::trf("Sleep timer set for {} min", mins), "clock");
                u.close_modal();
            }
        });
    }

    std::vector<ui::MenuItem> Dialogs::export_playlist_items(ui::Ui &ui, std::string name, std::move_only_function<std::vector<Track>()> load_tracks) {
        auto loader = std::make_shared<std::move_only_function<std::vector<Track>()>>(std::move(load_tracks));
        auto fetch = [&ui, loader]() -> std::vector<Track> {
            auto tracks = loader && *loader ? (*loader)() : std::vector<Track>{};
            if (tracks.empty()) {
                ui.toast(std::string(lyren::tr("No songs here yet")), "download");
            }
            return tracks;
        };
        auto write_file = [&ui, fetch, name](std::string_view ext, auto format_fn) {
            auto tracks = fetch();
            if (tracks.empty()) {
                return;
            }
            const std::string content = format_fn(name, tracks);
            const auto dir = paths::music_dir();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (ec) {
                ui.toast(std::string(lyren::tr("Could not export playlist")), "triangle-alert", true);
                return;
            }
            const std::string stem = sanitize_filename(name);
            for (int n = 0; n < 1000; ++n) {
                const auto target = dir / (n == 0 ? std::format("{}.{}", stem, ext) : std::format("{}-{}.{}", stem, n, ext));
                std::ofstream out(target, std::ios::binary | std::ios::noreplace);
                if (!out) {
                    if (errno == EEXIST) {
                        continue;
                    }
                    ui.toast(std::string(lyren::tr("Could not export playlist")), "triangle-alert", true);
                    return;
                }
                out.write(content.data(), static_cast<std::streamsize>(content.size()));
                out.close();
                if (out.good()) {
                    ui.toast(lyren::trf("Exported: {}", target.filename().string()), "download");
                    return;
                }
                std::filesystem::remove(target, ec);
                ui.toast(std::string(lyren::tr("Could not export playlist")), "triangle-alert", true);
                return;
            }
            ui.toast(std::string(lyren::tr("Could not export playlist")), "triangle-alert", true);
        };
        std::vector<ui::MenuItem> items;
        items.reserve(5);
        items.push_back({"download", std::string(lyren::tr("Export M3U8")), [write_file] {
                             write_file("m3u8", [](const std::string &n, const std::vector<Track> &tr) {
                                 return export_playlist_m3u8(n, tr);
                             });
                         }});
        items.push_back({"download", std::string(lyren::tr("Export JSON")), [write_file] {
                             write_file("json", [](const std::string &n, const std::vector<Track> &tr) {
                                 return export_playlist_json(n, tr);
                             });
                         }});
        items.push_back({"download", std::string(lyren::tr("Export plain text")), [write_file] {
                             write_file("txt", [](const std::string &, const std::vector<Track> &tr) {
                                 return export_playlist_text(tr);
                             });
                         }});
        items.push_back({});
        items.push_back({"copy", std::string(lyren::tr("Copy as text")), [&ui, fetch] {
                             auto tracks = fetch();
                             if (tracks.empty()) {
                                 return;
                             }
                             ui.copy = export_playlist_text(tracks);
                             ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
                         }});
        return items;
    }

    struct Dialogs::TransferJob {
        bool migrate = false;
        std::string name;
        std::string source_input;
        std::string initial_content;
        std::filesystem::path base_dir;
        std::optional<ParsedImport> initial_parsed;
        std::vector<Track> tracks;
        int target_idx = 0; // import: 0 = Auto, 1..N = platform; migrate: 0..N-1 = platform
        bool create_online = false;
        std::vector<std::pair<SourceKey, std::string>> targets;
        MigrationProgress progress;
        std::string error;
        bool focus_name = true;
        bool done_close = false;
        bool cancelled = false;
    };

    void Dialogs::import_playlist(ui::Ui &ui, std::string initial_content, std::string initial_name, std::filesystem::path base_dir) {
        auto job = std::make_shared<TransferJob>();
        job->name = std::move(initial_name);
        job->initial_content = std::move(initial_content);
        job->base_dir = std::move(base_dir);
        if (!job->initial_content.empty()) {
            job->initial_parsed = parse_playlist_import(job->initial_content, PlaylistFormat::auto_detect, job->base_dir);
        }
        for (const auto &entry : env_.providers.entries()) {
            if (entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                job->targets.push_back({{entry.source, entry.instance}, std::string(lyren::tr(entry.short_name))});
            }
        }
        ui.open_modal(500, 360, [this, job](ui::Ui &u, Rect r) {
            transfer_modal(u, r, job);
        });
        ui.on_modal_close([job] {
            if (!job->done_close) {
                job->cancelled = true;
            }
        });
    }

    void Dialogs::migrate_playlist(ui::Ui &ui, std::string name, std::vector<Track> tracks) {
        if (tracks.empty()) {
            ui.toast(std::string(lyren::tr("No songs here yet")), "arrow-left-right");
            return;
        }
        auto job = std::make_shared<TransferJob>();
        job->migrate = true;
        job->name = std::move(name);
        job->tracks = std::move(tracks);
        for (const auto &entry : env_.providers.entries()) {
            if (entry.provider->capabilities.supports_search(SearchKind::tracks)) {
                job->targets.push_back({{entry.source, entry.instance}, std::string(lyren::tr(entry.name))});
            }
        }
        if (job->targets.empty()) {
            ui.toast(std::string(lyren::tr("No other platforms available")), "arrow-left-right");
            return;
        }
        ui.open_modal(480, 320, [this, job](ui::Ui &u, Rect r) {
            transfer_modal(u, r, job);
        });
        ui.on_modal_close([job] {
            if (!job->done_close) {
                job->cancelled = true;
            }
        });
    }

    void Dialogs::transfer_modal(ui::Ui &ui, Rect r, const std::shared_ptr<TransferJob> &job) {
        if (job->done_close) {
            ui.close_modal();
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const bool mig = job->migrate;
        dialog_title(ui, r, lyren::tr(mig ? "Migrate to platform" : "Import playlist"),
                     mig ? lyren::trf("{} ({} songs)", job->name, job->tracks.size()) : std::string(lyren::tr("M3U8, JSON, or plain text (Artist - Title)")));

        float y = r.y + 66;
        const bool busy = job->progress.running;
        const auto *chosen = mig ? &job->targets[static_cast<size_t>(std::clamp(job->target_idx, 0, static_cast<int>(job->targets.size()) - 1))] : nullptr;
        const bool can_online =
            chosen && env_.provider(chosen->first.source, chosen->first.instance).capabilities.playlist_edit && env_.signed_in(chosen->first.source, chosen->first.instance);
        if (!can_online) {
            job->create_online = false;
        }
        {
            ui::Enabled editable(ui, !busy);
            if (!mig) {
                const ui::Id name_id = ui.id("import-name");
                if (std::exchange(job->focus_name, false)) {
                    ui.focus = name_id;
                }
                ui.text_box(name_id, {r.x, y, r.w, 38}, job->name, lyren::tr("Playlist name"));
                y += 48;
                if (job->initial_parsed) {
                    const Rect info{r.x, y, r.w, 38};
                    p.rect(info, t.fill(0.9f), t.radius_s(), t.surface_edge(), 1);
                    ui.label(info.inset(12, 0), lyren::trf("Loaded {} entries", job->initial_parsed->entries.size()), t.style(type::label, t.text));
                } else {
                    ui.text_box(ui.id("import-source"), {r.x, y, r.w, 38}, job->source_input, lyren::tr("File path (.m3u8 / .json / .txt) or Artist - Title"));
                }
                y += 48;
            }
            if (!job->targets.empty()) {
                ui.label({r.x, y, r.w, 20}, lyren::tr(mig ? "Target platform" : "Match platform"), t.style(type::caption, t.text_dim));
                y += 24;
                float cx = r.x;
                if (!mig) {
                    const auto auto_lbl = lyren::tr("Auto");
                    const float aw = ui.chip_width(auto_lbl);
                    if (ui.chip(ui.id("import-auto"), {cx, y, aw, 28}, auto_lbl, job->target_idx == 0)) {
                        job->target_idx = 0;
                    }
                    cx += aw + 8;
                }
                const int offset = mig ? 0 : 1;
                const uint64_t chip_base = mig ? 0x80 : 0x40;
                for (size_t i = 0; i < job->targets.size(); ++i) {
                    const float cw = ui.chip_width(job->targets[i].second);
                    if (cx + cw > r.right()) {
                        cx = r.x;
                        y += 34;
                    }
                    if (ui.chip(ui.id(chip_base + i), {cx, y, cw, 28}, job->targets[i].second, job->target_idx == static_cast<int>(i) + offset)) {
                        job->target_idx = static_cast<int>(i) + offset;
                    }
                    cx += cw + 8;
                }
                y += mig ? 42 : 38;
            }
            if (mig) {
                ui::Enabled allow(ui, can_online);
                ui.label({r.x, y, r.w - 56, 20}, lyren::tr("Create playlist on target platform"), t.style(type::body, can_online ? t.text : t.text_dim));
                ui.label({r.x, y + 21, r.w - 56, 18},
                         can_online ? lyren::tr("Otherwise saves as a new local playlist") : lyren::tr("Sign in on the target platform to create online"),
                         t.style(type::caption, t.text_dim));
                ui.toggle(ui.id("migrate-online"), {r.right() - 40, y + 8, 40, 22}, job->create_online);
                y += 50;
            }
        }

        if (busy) {
            const float ratio = job->progress.total > 0 ? static_cast<float>(job->progress.done) / static_cast<float>(job->progress.total) : 0.f;
            const float shown_ratio = std::clamp(ui.spring_zero(ui.id(mig ? "migrate-progress" : "import-progress"), ratio, 220.f), 0.f, 1.f);
            const Rect track_r{r.x, y + 4, r.w, 4};
            p.rect(track_r, t.fill(1.4f), 2);
            if (shown_ratio > 0.002f) {
                p.rect({track_r.x, track_r.y, track_r.w * shown_ratio, 4}, t.accent, 2);
            }
            ui.label({r.x, y + 14, r.w, 18}, lyren::trf("Matching {}/{} ({} matched)", job->progress.done, job->progress.total, job->progress.matched),
                     t.style(type::caption, t.text_dim, text::tabular_nums));
            if (!job->progress.current.empty()) {
                ui.label({r.x, y + 34, r.w, 18}, job->progress.current, t.style(type::caption, t.faint()));
            }
            y += 60;
        } else if (!job->error.empty()) {
            ui.label({r.x, y, r.w, 22}, lyren::tr(job->error), t.style(type::caption, t.danger));
            y += 28;
        }

        ui.resize_modal(mig ? 480.f : 500.f, std::clamp(y - r.y + (mig ? 80.f : 84.f), mig ? 270.f : 290.f, ui.height - 96));

        if (busy) {
            const auto cancel_lbl = lyren::tr("Cancel");
            const float cw = ui.button_width(cancel_lbl);
            if (ui.button(ui.id(mig ? "migrate-cancel" : "import-cancel"), {r.right() - cw, r.bottom() - ui::control::large, cw, ui::control::large}, cancel_lbl,
                          ui::ButtonKind::secondary)) {
                job->cancelled = true;
                ui.close_modal();
            }
            return;
        }
        const bool ready = mig || !job->initial_content.empty() || !trim(job->source_input).empty();
        if (!dialog_actions(ui, r, lyren::tr(mig ? "Start migration" : "Import"), ready)) {
            return;
        }
        std::vector<ImportEntry> entries;
        std::string target_name;
        std::optional<SourceKey> target;
        if (mig) {
            entries.reserve(job->tracks.size());
            for (const auto &tr : job->tracks) {
                entries.push_back({.title = tr.title, .artist = tr.artist, .duration = static_cast<int>(tr.duration)});
            }
            target_name = std::format("{} ({})", job->name, chosen->second);
            target = chosen->first;
        } else {
            target_name = std::string(trim(job->name));
            ParsedImport parsed;
            if (job->initial_parsed) {
                parsed = *job->initial_parsed;
            } else {
                std::string content;
                std::filesystem::path base = job->base_dir;
                const std::string_view raw = trim(job->source_input);
                if (raw.find('\n') == std::string_view::npos) {
                    const auto path = paths::expand_user_path(raw);
                    std::error_code ec;
                    if (std::filesystem::is_regular_file(path, ec)) {
                        std::ifstream in(path, std::ios::binary | std::ios::ate);
                        if (in) {
                            const auto sz = in.tellg();
                            if (sz > 0) {
                                content.resize(static_cast<size_t>(sz));
                                in.seekg(0);
                                in.read(content.data(), sz);
                            }
                            base = path.parent_path();
                            if (target_name.empty()) {
                                target_name = path.stem().string();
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
            if (target_name.empty()) {
                target_name = parsed.name.empty() ? std::string(lyren::tr("Imported playlist")) : parsed.name;
            }
            entries = std::move(parsed.entries);
            if (job->target_idx > 0 && static_cast<size_t>(job->target_idx - 1) < job->targets.size()) {
                target = job->targets[static_cast<size_t>(job->target_idx - 1)].first;
            }
        }
        job->error.clear();
        job->cancelled = false;
        job->progress = {.done = 0, .total = entries.size(), .matched = 0, .skipped = 0, .running = true};
        spawn(run_transfer(job, std::move(target_name), std::move(entries), std::move(target), mig && job->create_online && can_online));
    }

    Task<void> Dialogs::run_transfer(std::weak_ptr<TransferJob> weak, std::string name, std::vector<ImportEntry> entries, std::optional<SourceKey> target, bool create_online) {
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
            if (create_online && target) {
                spawn(library_.create_playlist(*target, name, false, std::move(resolved)));
            } else {
                const std::string id = local_playlists_.create(name, resolved);
                if (id.empty()) {
                    st->error = "Could not create playlist";
                    env_.redraw();
                    co_return;
                }
                if (auto created = local_playlists_.card(id)) {
                    browser_.open(*created);
                }
                env_.notify(st->migrate ? lyren::trf("Migrated {} songs", resolved.size()) : lyren::trf("Imported {} songs", resolved.size()),
                            st->migrate ? "arrow-left-right" : "upload");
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
        dialog_title(ui, r, lyren::tr("Local music folders"), lyren::tr("Scanned for MP3, FLAC, OGG, Opus, M4A, and WAV files"));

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
                const auto expanded = paths::expand_user_path(raw);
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
        if (auto *local = env_.local) {
            const auto rescan_lbl = lyren::tr("Rescan");
            const float rw = ui.button_width(rescan_lbl, true);
            ui::Enabled idle(ui, !local->scanning());
            if (ui.button(ui.id("folders-rescan"), {left_right - rw, by, rw, ui::control::large}, rescan_lbl, ui::ButtonKind::secondary, "refresh-cw")) {
                local->rescan();
            }
            left_right -= rw + 12;
            const auto counts = !local->scanning() ? small_trf<48>("{} songs", local->all_tracks().size()) : SmallText<48>{};
            const std::string_view status = local->scanning() ? lyren::tr("Scanning folders...") : std::string_view(counts);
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
        auto fit_size = [](float vw, float vh, float ratio) {
            float w = vw * 0.84f, h = w / ratio;
            if (h > vh * 0.84f) {
                h = vh * 0.84f;
                w = h * ratio;
            }
            return std::pair{std::round(w), std::round(h)};
        };
        const auto [init_w, init_h] = fit_size(ui.width, ui.height, safe_aspect);
        ui.open_modal(
            init_w, init_h,
            [this, url = std::move(url), safe_aspect, fit_size](ui::Ui &u, Rect r) {
                auto &p = u.painter();
                const auto &t = u.theme();
                const auto &e = images_.picture(url, 1024);
                const float ratio = e.ready && e.h > 0 ? std::clamp(static_cast<float>(e.w) / static_cast<float>(e.h), 0.25f, 4.f) : safe_aspect;
                const auto [mw, mh] = fit_size(u.width, u.height, ratio);
                u.resize_modal(mw, mh);
                if (e.ready) {
                    const float a = u.progress(e.ready_at, 260, ui::ease::standard);
                    if (a < 1.f) {
                        p.rect(r, t.elevated, t.radius_l());
                    }
                    Fade fade(p, a);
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

    void Dialogs::fetch_image(std::string url, std::move_only_function<std::string(std::string)> process, std::move_only_function<void(std::string)> done) {
        if (url.empty()) {
            return;
        }
        Loop *loop = &env_.loop;
        std::weak_ptr<int> alive = life_;
        env_.http.request({.url = std::move(url)}, [loop, alive = std::move(alive), process = std::move(process), done = std::move(done)](net::Response r) mutable {
            std::string result;
            if (r.error.empty() && r.status >= 200 && r.status < 300 && !r.body.empty()) {
                result = process(std::move(r.body));
            }
            loop->post([alive, done = std::move(done), result = std::move(result)]() mutable {
                if (!alive.expired()) {
                    done(std::move(result));
                }
            });
        });
    }

    void Dialogs::copy_image(std::string url) {
        const uint32_t serial = shell_.window.input_serial();
        fetch_image(
            std::move(url),
            [](std::string body) {
                return gfx::clipboard_png(std::move(body), 4096);
            },
            [this, serial](std::string png) {
                if (png.empty() || !shell_.window.copy_png(std::move(png), serial)) {
                    env_.notify(std::string(lyren::tr("Could not copy image")), "triangle-alert", true);
                    return;
                }
                env_.notify(std::string(lyren::tr("Image copied")), "copy");
            });
    }

    void Dialogs::save_image(std::string url) {
        fetch_image(
            std::move(url),
            [](std::string body) {
                const auto raw = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(body.data()), body.size());
                return paths::save_unique_file(paths::pictures_dir(), "lyren", gfx::image_extension(raw), body);
            },
            [this](std::string saved_name) {
                if (saved_name.empty()) {
                    env_.notify(std::string(lyren::tr("Could not save image")), "triangle-alert", true);
                    return;
                }
                env_.notify(lyren::trf("Image saved: {}", saved_name), "download");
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
        if (state->target.source != Source::local && has_local_tracks()) {
            state->rows.push_back({.key = {Source::local}, .name = std::string(lyren::tr(platform(Source::local).name))});
        }
        if (state->rows.empty()) {
            ui.toast(std::string(lyren::tr("No other platforms available")), "arrow-left-right");
            return;
        }
        for (size_t i = 0; i < state->rows.size(); ++i) {
            spawn(probe_alternative(state, i, state->target, state->rows[i].key, env_.config.playback.quality));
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
        Result<Batch> res;
        if (source.source == Source::local) {
            res = env_.local ? Result<Batch>{env_.local->search(q, SearchKind::tracks, 0, 10)} : Result<Batch>{std::unexpected("Currently unavailable")};
        } else {
            res = co_await env_.provider(source.source, source.instance).search(q, SearchKind::tracks, 0, 10);
        }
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
        Result<Stream> stream;
        if (source.source == Source::local) {
            stream = env_.local ? co_await env_.local->stream(*best) : Result<Stream>{std::unexpected("Currently unavailable")};
        } else {
            stream = co_await env_.provider(source.source, source.instance).stream(*best, quality);
        }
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
                    p.icon("play-fill", ui::center(art, 14, 14), white.with_alpha(hot));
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
                    high_quality = !row.stream->trial &&
                                   (row.stream->level == "lossless" || row.stream->level == "hires" || row.stream->level == "master" || row.stream->level == "jyeffect" ||
                                    row.stream->level == "sky" || row.stream->level == "jymaster" || row.stream->level == "viper_clear" || row.stream->level == "viper_tape" ||
                                    row.stream->level == "flac" || row.stream->level == "high");
                } else if (row.match) {
                    tag = lyren::tr("Unavailable");
                }
            }
            const float nw = p.text(tx, rr.y + 27, row.name, name_st, tw);
            if (!tag.empty() && nw + 16 < tw) {
                const auto tag_st = t.style(type::caption, high_quality ? t.accent : row.stream && !row.stream->trial ? t.text_dim : t.faint(), high_quality ? text::medium : 0);
                p.text(tx + nw + 10, rr.y + 27, tag, tag_st, std::max(0.f, tw - nw - 10));
            }

            std::string detail;
            if (row.searching) {
                detail = std::string(lyren::tr("Searching..."));
            } else if (row.probing && row.match) {
                detail = std::format("{} ({})", row.match->title, lyren::tr("Checking playback..."));
            } else if (row.match) {
                detail = row.match->title;
                if (!row.match->artist.empty()) {
                    detail += " · " + row.match->artist;
                }
                if (row.match->duration > 0) {
                    detail += std::format(" ({})", std::string_view(mmss(row.match->duration)));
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

    struct Dialogs::SongInfoState {
        Track track;
        bool loading = false;
        SongCredits credits;
    };

    void Dialogs::song_info(ui::Ui &ui, Track track) {
        auto state = std::make_shared<SongInfoState>();
        state->loading = provider(track).capabilities.song_credits;
        state->track = std::move(track);
        if (state->loading) {
            spawn(load_song_info(state, state->track));
        }
        ui.open_modal(480, 360, [this, state](ui::Ui &u, Rect r) {
            song_info_modal(u, r, state);
        });
    }

    Task<void> Dialogs::load_song_info(std::weak_ptr<SongInfoState> weak, Track track) {
        const std::weak_ptr<int> alive = life_;
        auto res = co_await env_.provider(track).song_credits(track);
        if (alive.expired()) {
            co_return;
        }
        if (auto st = weak.lock()) {
            st->loading = false;
            if (res) {
                st->credits = std::move(*res);
            }
            env_.redraw();
        }
    }

    void Dialogs::song_info_modal(ui::Ui &ui, Rect r, const std::shared_ptr<SongInfoState> &state) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Track &tr = state->track;
        const std::string sub = tr.title + (tr.artist.empty() ? "" : " · " + tr.artist);
        dialog_title(ui, r, lyren::tr("Song info"), sub, state->loading ? 24.f : 0.f);
        if (state->loading) {
            ui.spinner({r.right() - 56, r.y + 7, 16, 16}, t.text_dim, 2);
        }
        constexpr float top = 64.f, row_h = 36.f;
        p.rect({r.x, r.y + top - 6, r.w, 1}, t.line(0.8f));

        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(6 + state->credits.entries.size());
        const std::string full_title = tr.alias.empty() ? tr.title : std::format("{} ({})", tr.title, tr.alias);
        if (!full_title.empty()) {
            rows.emplace_back(std::string(lyren::tr("Title")), full_title);
        }
        if (!tr.artist.empty()) {
            rows.emplace_back(std::string(lyren::tr("Artist")), tr.artist);
        }
        if (!tr.album.empty()) {
            rows.emplace_back(std::string(lyren::tr("Album")), tr.album);
        }
        if (tr.duration > 0) {
            rows.emplace_back(std::string(lyren::tr("Time")), std::string(std::string_view(mmss(tr.duration))));
        }
        rows.emplace_back(std::string(lyren::tr("Audio source")), std::string(lyren::tr(env_.source_name(tr.source, tr.instance))));
        if (!tr.id.empty()) {
            rows.emplace_back("ID", tr.id);
        }
        for (const auto &[role, val] : state->credits.entries) {
            if (!role.empty() && !val.empty() && !(role == "Album" && !tr.album.empty())) {
                rows.emplace_back(std::string(lyren::tr(role)), val);
            }
        }

        const auto about_st = t.style(type::caption, t.text_dim);
        const float about_lh = std::round(about_st.size * 1.6f);
        std::vector<std::string_view> about_lines;
        if (!state->credits.about.empty()) {
            about_lines = p.wrap_lines(state->credits.about, about_st.size, std::max(120.f, r.w - 16.f));
        }
        const float about_h = about_lines.empty() ? 0.f : 38.f + static_cast<float>(about_lines.size()) * about_lh;
        const float content_h = static_cast<float>(rows.size()) * row_h + about_h;
        ui.resize_modal(std::min(480.f, ui.width - 40), std::min(ui.height - 80, top + content_h + 44));

        const Rect view{r.x - 4, r.y + top, r.w + 8, std::max(0.f, r.h - top)};
        const bool scrolls = content_h > view.h + 1.f;
        const float cw = view.w - (scrolls ? 10.f : 0.f);
        const float off = ui.begin_scroll(ui.id("song-info-scroll"), view, content_h);
        const auto key_st = t.style(type::label, t.text_dim);
        const auto val_st = t.style(type::label, t.text, text::medium | text::tabular_nums);

        float y = view.y - off;
        ui.push_id(ui.id("song-info-rows"));
        for (size_t i = 0; i < rows.size(); ++i) {
            const Rect rr{view.x, y, cw, row_h};
            const ui::Id rid = ui.id(static_cast<uint64_t>(i));
            const auto it = ui.interact(rid, rr);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const float hot = ui.anim_zero(rid, it.hovered ? 1.f : 0.f, pace::quick);
            if (hot > 0.01f) {
                p.rect(rr.inset(0, 1), t.fill(0.75f * hot), t.radius_s());
            }
            const float kw = std::min(cw * 0.38f, std::ceil(p.measure(rows[i].first, key_st)) + 12.f);
            ui.label({rr.x + 4, rr.y, kw, row_h}, rows[i].first, key_st);
            ui.label({rr.x + 4 + kw, rr.y, std::max(0.f, rr.w - 8 - kw), row_h}, rows[i].second, val_st, ui::Align::right);
            if (it.clicked) {
                ui.copy = rows[i].second;
                ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
            }
            if (i + 1 < rows.size()) {
                p.rect({rr.x + 4, rr.bottom() - 1, std::max(0.f, rr.w - 8), 1}, t.line(0.45f));
            }
            y += row_h;
        }
        ui.pop_id();
        if (!about_lines.empty()) {
            p.rect({view.x + 4, y + 6, std::max(0.f, cw - 8), 1}, t.line(0.6f));
            ui.label({view.x + 4, y + 12, cw - 8, 20}, lyren::tr("About"), t.style(type::caption, t.faint(), text::semibold));
            float ay = y + 34;
            for (const auto line : about_lines) {
                ui.label({view.x + 4, ay, cw - 8, about_lh}, line, about_st);
                ay += about_lh;
            }
        }
        ui.end_scroll();
    }

    struct Dialogs::LyricCandidatesState {
        Track target;
        bool loading = true;
        std::vector<LyricCandidate> items;
    };

    void Dialogs::lyric_candidates(ui::Ui &ui, Track track) {
        auto state = std::make_shared<LyricCandidatesState>();
        state->target = std::move(track);
        spawn(load_lyric_candidates(state, state->target));
        ui.open_modal(520, 380, [this, state](ui::Ui &u, Rect r) {
            lyric_candidates_modal(u, r, state);
        });
    }

    Task<void> Dialogs::load_lyric_candidates(std::weak_ptr<LyricCandidatesState> weak, Track track) {
        const std::weak_ptr<int> alive = life_;
        auto items = co_await find_lyric_candidates(env_, track);
        if (alive.expired()) {
            co_return;
        }
        if (auto st = weak.lock()) {
            st->loading = false;
            st->items = std::move(items);
            env_.redraw();
        }
    }

    void Dialogs::lyric_candidates_modal(ui::Ui &ui, Rect r, const std::shared_ptr<LyricCandidatesState> &state) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const std::string sub = state->target.title + (state->target.artist.empty() ? "" : " · " + state->target.artist);
        const bool can_reset = playback_.is_current(state->target) && playback_.has_custom_lyric_candidate();
        if (dialog_title(ui, r, lyren::tr("Switch lyrics"), sub, ui.id("lyric-cand-reset"), can_reset ? lyren::tr("Reset") : std::string_view{}, ui::ButtonKind::ghost,
                         "rotate-ccw")) {
            playback_.reset_lyric_candidate();
            ui.toast(std::string(lyren::tr("Lyrics reset")), "captions");
            ui.close_modal();
            return;
        }
        constexpr float top = 66.f, row_h = 68.f;
        p.rect({r.x, r.y + top - 6, r.w, 1}, t.line(0.8f));

        if (state->loading) {
            ui.resize_modal(std::min(520.f, ui.width - 40), 220.f);
            ui.spinner(ui::center({r.x, r.y + top, r.w, r.h - top}, 22, 22), t.text_dim, 2);
            return;
        }
        if (state->items.empty()) {
            ui.resize_modal(std::min(520.f, ui.width - 40), 240.f);
            empty(ui, {r.x, r.y + top, r.w, r.h - top}, "captions", lyren::tr("No lyrics available"));
            return;
        }

        const float list_h = static_cast<float>(state->items.size()) * row_h;
        ui.resize_modal(std::min(520.f, ui.width - 40), std::min(ui.height - 96, top + list_h + 44));
        const Rect view{r.x - 6, r.y + top, r.w + 12, std::max(0.f, r.h - top)};
        const bool scrolls = list_h > view.h + 1;
        const float content_w = view.w - (scrolls ? 10.f : 0.f);
        const float off = ui.begin_scroll(ui.id("lyric-cands-scroll"), view, list_h);

        std::optional<size_t> picked;
        ui.push_id(ui.id("lyric-cands-rows"));
        for (size_t i = 0; i < state->items.size(); ++i) {
            const auto &cand = state->items[i];
            const Rect rr{view.x, view.y + static_cast<float>(i) * row_h - off, content_w, row_h};
            const ui::Id rid = ui.id(static_cast<uint64_t>(i));
            const auto it = ui.interact(rid, rr);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const float hot = ui.anim(rid, it.hovered ? 1.f : 0.f, pace::quick);
            const bool active = playback_.is_current(state->target) &&
                                (playback_.has_custom_lyric_candidate() ? (playback_.lyric_candidate_source() == source_id(cand.track.source, cand.track.instance) &&
                                                                           playback_.lyric_candidate_track() == cand.track.id)
                                                                        : same(cand.track, state->target));
            if (hot > 0 || active) {
                p.rect(rr.inset(0, 2), active ? t.accent.with_alpha(0.08f + 0.04f * hot) : t.fill(0.85f * hot), t.radius_s());
            }

            const Rect art{rr.x + 6, rr.y + (rr.h - 40) / 2, 40, 40};
            cover(ui, art, cand.track.cover, t.radius_s(), "captions");

            const float tx = art.right() + 12;
            const float tw = std::max(0.f, rr.right() - 10 - tx);
            const std::string_view src_name = lyren::tr(env_.source_name(cand.track.source, cand.track.instance));
            const auto name_st = t.style(type::body, t.text, text::medium);
            float x = tx + p.text(tx, rr.y + 24, src_name, name_st, tw) + 8;

            auto note = [&](std::string_view label, bool lit) {
                const auto st = t.style(type::micro, lit ? t.accent : t.text_dim, text::medium);
                if (x + p.measure(label, st) <= tx + tw) {
                    x += p.text(x, rr.y + 24, label, st) + 8;
                }
            };
            if (active) {
                note(lyren::tr("Active"), true);
            }
            if (cand.word_timed) {
                note(lyren::tr("Word-timed"), !active);
            }
            if (cand.has_translation) {
                note(lyren::tr("Translation"), false);
            }
            if (cand.has_romanization) {
                note(lyren::tr("Romanization"), false);
            }

            std::string meta = cand.track.title;
            if (!cand.track.artist.empty()) {
                meta += " · " + cand.track.artist;
            }
            if (cand.track.duration > 0) {
                meta += std::format(" ({})", std::string_view(mmss(cand.track.duration)));
            }
            for (const auto &line : cand.lines) {
                const std::string_view preview = trim(line.text);
                if (!preview.empty()) {
                    meta += " — ";
                    meta += preview;
                    break;
                }
            }
            p.text(tx, rr.y + 46, meta, t.style(type::caption, t.text_dim), tw);

            if (it.clicked) {
                picked = i;
            }
            if (i + 1 < state->items.size()) {
                p.rect({tx, rr.bottom() - 1, std::max(0.f, rr.right() - 6 - tx), 1}, t.line(0.42f));
            }
        }
        ui.pop_id();
        ui.end_scroll();

        if (picked) {
            const auto &cand = state->items[*picked];
            if (playback_.is_current(state->target)) {
                playback_.apply_lyric_candidate(cand.track, cand.lines);
                ui.toast(lyren::trf("Lyrics switched to {}", lyren::tr(env_.source_name(cand.track.source, cand.track.instance))), "captions");
            }
            ui.close_modal();
        }
    }

} // namespace lyren
