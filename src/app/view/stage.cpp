#include "app/view/stage.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <inplace_vector>
#include <numbers>
#include <ranges>
#include <utility>

#include "app/state.hpp"
#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    using ui::TextStyle;
    namespace ease = ui::ease;
    namespace type = ui::type;

    namespace {
        // The size the lyrics are set in, before the theme's text size scales it.
        constexpr float lyric_size = 26, fullscreen_lyric_size = 36;

        // Wide, a large cover with the lyrics beside it; narrow, a small cover above them.
        struct Layout {
            Rect cover, lyrics;
        };

        Layout layout(Rect page, bool wide, float fs_k = 0.f) {
            if (!wide) {
                Rect body = page.inset(24, 16);
                return {{body.x, body.y, 72, 72}, {body.x, body.y + 92, body.w, std::max(80.f, body.h - 92)}};
            }
            Rect body = page.inset(52, 32);
            const float max_w = std::lerp(1320.f, 1480.f, fs_k);
            if (body.w > max_w) {
                body = ui::center(body, max_w, body.h);
            }
            const Rect left = ui::cut_left(body, std::round(body.w * 0.44f));
            ui::cut_left(body, 48);
            const float base = std::lerp(380.f, 440.f, std::clamp((body.h - 700.f) / 160.f, 0.f, 1.f));
            const float max_side = std::lerp(base, 500.f, fs_k);
            const float side = std::max(72.f, std::floor(std::min({left.w - 24, left.h - 136, max_side})));
            // Keep a quiet right gutter for the seek timestamp on hover so long lyric lines never collide with it.
            const float lyrics_w = std::min(std::max(body.w - 48, 200.f), std::lerp(620.f, 860.f, fs_k));
            return {{left.x + (left.w - side) / 2, left.y + (left.h - side - 112) / 2, side, side}, {body.x, body.y, lyrics_w, body.h}};
        }

        // Where the title and the artist stand: the title's baseline origin, the two sizes, the artist's baseline below
        // the title's, and the width the lines may take.
        struct Caption {
            float x, y, title, sub, gap, w;

            Caption mix(const Caption &to, float k) const {
                return {std::lerp(x, to.x, k), std::lerp(y, to.y, k), std::lerp(title, to.title, k), std::lerp(sub, to.sub, k), std::lerp(gap, to.gap, k), std::lerp(w, to.w, k)};
            }
        };

    } // namespace

    Stage::Stage(Shell &shell, const SavedState &saved)
    : Part(shell),
      aux_(saved.lyrics_aux) {}

    Stage::~Stage() {
        if (backdrop_has_tex_) {
            images_.renderer().destroy_texture(backdrop_tex_);
        }
    }

    void Stage::save(SavedStateView &to) const {
        to.lyrics_aux = aux_;
    }

    float Stage::raised(ui::Ui &ui) {
        return ui.spring(ui.id("stage-up"), open_ ? 1.f : 0.f, open_ ? 460.f : 380.f);
    }

    void Stage::show(bool open) {
        if (!open) {
            cancel_selection();
            if (open_) {
                exit_fullscreen();
            }
            if (shell_.panel.kind() == SidePanel::Kind::comments && comments_.thread().follows) {
                shell_.panel.show(SidePanel::Kind::none);
            }
        }
        if (open_ != open) {
            open_ = open;
            env_.redraw();
        }
    }

    void Stage::toggle_fullscreen() {
        if (fullscreen_origin_ == FullscreenOrigin::page) {
            show(false);
        } else if (fullscreen_origin_ == FullscreenOrigin::stage || fullscreen_) {
            exit_fullscreen();
        } else {
            fullscreen_origin_ = open_ ? FullscreenOrigin::stage : FullscreenOrigin::page;
            show(true);
            shell_.window.set_fullscreen(true);
        }
    }

    bool Stage::exit_fullscreen() {
        if (std::exchange(fullscreen_origin_, FullscreenOrigin::none) == FullscreenOrigin::none && !fullscreen_) {
            return false;
        }
        shell_.window.set_fullscreen(false);
        return true;
    }

    void Stage::on_window_configure(bool fullscreen) {
        fullscreen_ = fullscreen;
        if (!fullscreen) {
            fullscreen_origin_ = FullscreenOrigin::none;
        }
    }

    void Stage::start_selection(int initial_index, uint64_t expected_serial) {
        const auto &lines = playback_.lyrics();
        if (lines.empty() || (expected_serial != 0 && expected_serial != playback_.lyrics_serial())) {
            return;
        }
        ++selection_revision_;
        selecting_ = need_scroll_freeze_ = true;
        int seed = initial_index;
        if (seed < 0 || static_cast<size_t>(seed) >= lines.size()) {
            seed = std::max(lyric_at(lines, playback_.lyric_time() + lyric_lead), 0);
        }
        selected_ = {static_cast<size_t>(seed)};
        env_.redraw();
    }

    void Stage::cancel_selection() {
        if (!selecting_) {
            return;
        }
        selecting_ = false;
        need_scroll_freeze_ = false;
        selected_.clear();
        manual_until_ = 0;
        env_.redraw();
    }

    void Stage::set_aux(LyricAux aux) {
        if (aux_ == aux) {
            return;
        }
        aux_ = aux;
        shell_.changed();
        shell_.desktop_changed();
        env_.redraw();
    }

    void Stage::cycle_aux() {
        const bool has_t = playback_.has_translation();
        const bool has_r = playback_.has_romanization();
        LyricAux next = LyricAux::none;
        if (has_t && has_r) {
            constexpr std::array cycle{LyricAux::translation, LyricAux::romanization, LyricAux::both, LyricAux::none};
            next = cycle[std::to_underlying(aux_)];
        } else if (has_t) {
            next = wants_translation(aux_) ? LyricAux::none : LyricAux::translation;
        } else if (has_r) {
            next = wants_romanization(aux_) ? LyricAux::none : LyricAux::romanization;
        }
        set_aux(next);
    }

    void Stage::aux_menu(ui::Ui &ui, Rect anchor) {
        std::vector<ui::MenuItem> menu;
        auto add_mode = [&](LyricAux m, std::string_view lbl) {
            menu.push_back({.label = std::string(lyren::tr(lbl)),
                            .action =
                                [this, m] {
                                    set_aux(m);
                                },
                            .checked = aux_ == m});
        };
        const bool has_t = playback_.has_translation(), has_r = playback_.has_romanization();
        add_mode(LyricAux::none, "Off");
        if (has_t) {
            add_mode(LyricAux::translation, "Translation");
        }
        if (has_r) {
            add_mode(LyricAux::romanization, "Romanization");
        }
        if (has_t && has_r) {
            add_mode(LyricAux::both, "Translation & Romanization");
        }
        if (const Track *cur = playback_.current()) {
            menu.push_back({});
            menu.push_back({"clock", std::string(lyren::tr("Lyric timing -0.5s")), [this, &ui] {
                                playback_.adjust_lyric_offset(-500);
                                ui.replace_toast("lyric-offset", lyren::trf("Lyric timing {:+.1f}s", playback_.lyric_offset_seconds()), "clock");
                            }});
            menu.push_back({"clock", std::string(lyren::tr("Lyric timing +0.5s")), [this, &ui] {
                                playback_.adjust_lyric_offset(500);
                                ui.replace_toast("lyric-offset", lyren::trf("Lyric timing {:+.1f}s", playback_.lyric_offset_seconds()), "clock");
                            }});
            if (playback_.lyric_offset_ms() != 0) {
                menu.push_back({"rotate-ccw", std::string(lyren::tr("Reset lyric timing")), [this, &ui] {
                                    playback_.reset_lyric_offset();
                                    ui.replace_toast("lyric-offset", std::string(lyren::tr("Lyric timing reset")), "clock");
                                }});
            }
            menu.push_back({});
            const Track song = *cur;
            menu.push_back({"captions", std::string(lyren::tr("Switch lyrics")), [this, &ui, song] {
                                shell_.dialogs.lyric_candidates(ui, song);
                            }});
            if (playback_.has_custom_lyric_candidate()) {
                menu.push_back({"rotate-ccw", std::string(lyren::tr("Reset lyrics")), [this, &ui] {
                                    playback_.reset_lyric_candidate();
                                    ui.toast(std::string(lyren::tr("Lyrics reset")), "captions");
                                }});
            }
        }
        ui.open_menu(anchor.x, anchor.y - 6, std::move(menu));
    }

    void Stage::warm_cover(std::string_view url) {
        if (url.empty()) {
            return;
        }
        const uint32_t px = warmed_px_ ? warmed_px_ : static_cast<uint32_t>(Images::tier(420.f * images_.scale()));
        images_.prefetch(url, px, false, true);
        images_.prefetch(url, 128, true, true);
    }

    void Stage::warm_adjacent(bool include_cur) {
        const Track *track = playback_.current();
        if (!track) {
            return;
        }
        const Track *next = playback_.peek_next();
        const Track *prev = playback_.peek_previous();
        if (include_cur) {
            warm_cover(track->cover);
        }
        if (next && next->cover != track->cover) {
            warm_cover(next->cover);
        }
        if (prev && prev->cover != track->cover && (!next || prev->cover != next->cover)) {
            warm_cover(prev->cover);
        }
    }

    float Stage::fit(ui::Ui &ui, Rect &page) {
        // The slack keeps resizing near the breakpoint from flipping the layout back and forth.
        if (page.w >= 912) {
            wide_ = true;
        } else if (page.w < 888) {
            wide_ = false;
        }
        fs_k_ = ui.spring(ui.id("stage-fs"), fullscreen_ ? 1.f : 0.f, 420.f);
        // The window changes size in one step as it enters or leaves fullscreen; the layout instead grows out of the
        // page it left, centred in the new one, at the pace of the immersive transition.
        if (morph_fs_ != fullscreen_) {
            morph_fs_ = fullscreen_;
            morph_from_ = last_page_;
        }
        last_page_ = page;
        if (const float m = fullscreen_ ? fs_k_ : 1 - fs_k_; m < 1) {
            page = mix({page.x + (page.w - morph_from_.w) / 2, page.y + (page.h - morph_from_.h) / 2, morph_from_.w, morph_from_.h}, page, m);
        }
        return ui.spring(ui.id("stage-wide"), wide_ ? 1 : 0, 420);
    }

    void Stage::update_chrome(ui::Ui &ui, Rect strip, float up) {
        const auto &in = ui.input();
        const bool moved = in.inside && (std::abs(in.x - last_px_) > 0.5f || std::abs(in.y - last_py_) > 0.5f);
        const bool active_input = moved || !in.actions.empty() || !in.keys.empty() || in.scroll_x != 0 || in.scroll_y != 0;
        if (in.inside) {
            last_px_ = in.x;
            last_py_ = in.y;
        }
        if (active_input || (fullscreen_ && !was_fullscreen_)) {
            last_activity_ = ui.now;
        }
        was_fullscreen_ = fullscreen_;

        const bool in_controls = in.inside && (in.y <= 56.f || in.y >= strip.y - 36.f);
        const bool hold = !fullscreen_ || !open_ || up < 0.99f || !playback_.playing() || selecting_ || ui.menu_open() || ui.modal_open() || ui.popover_open() ||
                          shell_.panel.kind() != SidePanel::Kind::none || ui.has_active() || in.left_down || in_controls;
        bool want = true;
        if (!hold) {
            constexpr double idle_delay = 2.5;
            if (ui.now - last_activity_ < idle_delay) {
                ui.wake(last_activity_ + idle_delay);
            } else {
                want = false;
            }
        }
        chrome_ = ui.anim(ui.id("stage-chrome"), want ? 1.f : 0.f, want ? 150.f : 600.f, ease::standard);
        if (fullscreen_ && !want && chrome_ <= 0.01f && in.inside) {
            ui.cursor = wl::Cursor::hidden;
        }
    }

    void Stage::art(ui::Ui &ui, Rect strip, Rect page, float np, float wide) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto console = PlayerBar::layout(strip);
        const Rect small = console.cover;
        cover_px_ = small.w * p.scale();
        const Track *track = playback_.current();
        if (!track) {
            if (np < 1) {
                Fade fade(p, 1 - np);
                p.rect(small, t.fill(1.4f), t.radius_s());
                p.icon("music", ui::center(small, 20, 20), t.faint());
                ui.label({console.caption.x, small.y, console.caption.w, small.h}, lyren::tr("Nothing playing"), t.style(type::label, t.text_dim));
            }
            return;
        }

        // On the stage the text sits under a large cover and beside a small one; it goes round the cover's corner
        // while the cover is small.
        Layout large = layout(page, true, fs_k_);
        const float large_cover_w = large.cover.w;
        const Layout stacked = layout(page, false, fs_k_);
        const Rect narrow_body = page.inset(24, 16);
        const float presence = t.motion > 0 ? ui.spring(ui.id("cover-presence"), playback_.playing() ? 1.f : 0.f, 520) : 1.f;
        const float resting = 0.97f + 0.03f * presence;
        large.cover = ui::center(large.cover, large.cover.w * resting, large.cover.h * resting);
        const Rect staged = mix(stacked.cover, large.cover, wide);
        const float span = std::min(160.f, large.cover.w) - stacked.cover.w;
        const float under = span > 0.5f ? smooth01((staged.w - stacked.cover.w) / span) : 0.f;
        const auto &player = playback_.player();
        const auto &stream_spec = playback_.stream_spec();
        const bool has_audio_info = !player.codec().empty() || !stream_spec.format.empty() || !playback_.level().empty() || playback_.fallback_source().has_value() ||
                                    std::abs(playback_.speed() - 1.f) > 1e-3f;
        const float beside_title_sz = t.fs(type::title), beside_sub_sz = t.fs(type::label), beside_fmt_sz = t.fs(type::micro);
        const float ba1 = p.ascent(beside_title_sz), bd1 = p.descent(beside_title_sz);
        const float ba2 = p.ascent(beside_sub_sz), bd2 = p.descent(beside_sub_sz);
        const float ba3 = p.ascent(beside_fmt_sz), bd3 = p.descent(beside_fmt_sz);
        const float bg1 = has_audio_info ? 4.f : 5.f, bg2 = 4.f;
        const float beside_block_h = ba1 + bd1 + bg1 + ba2 + bd2 + (has_audio_info ? bg2 + ba3 + bd3 : 0.f);
        const float beside_b1 = (stacked.cover.h - beside_block_h) * 0.5f + ba1;
        const float beside_gap = bd1 + bg1 + ba2;
        const float beside_fgap = bd2 + bg2 + ba3;
        const Caption beside{staged.right() + 18, staged.y + beside_b1, beside_title_sz, beside_sub_sz, beside_gap, std::max(0.f, narrow_body.right() - staged.right() - 18)};
        const Caption below{staged.x, staged.bottom() + 44, t.fs(type::display), t.fs(type::lead), 28, staged.w};
        Caption on_stage = beside.mix(below, under);
        on_stage.x = std::lerp(beside.x, below.x, smooth01((under - 0.4f) / 0.6f));
        on_stage.y = std::lerp(beside.y, below.y, smooth01(under / 0.6f));

        // From the console to a small cover the text stays beside it. To a large one the cover lifts and grows with the
        // rising sheet, and the text sets off once the cover clears its space.
        const auto [console_b1, console_b2] = two_line_baselines(p, small, t.fs(type::body), t.fs(type::caption), 4.f);
        const Caption in_console{console.caption.x, console_b1, t.fs(type::body), t.fs(type::caption), console_b2 - console_b1, console.caption.w};
        const float rise = std::lerp(np, 1 - (1 - np) * (1 - np), 0.35f * under), grow = std::lerp(np, np * np, 0.45f * under);
        const float size = std::lerp(small.w, staged.w, grow);
        const Rect cover{std::lerp(small.x, staged.x, rise), std::lerp(small.bottom(), staged.bottom(), rise) - size, size, size};
        const float late = smooth01((np - 0.35f) / 0.65f), f = std::lerp(np, late, under);
        Caption cap = in_console.mix(on_stage, f);
        cap.x = std::lerp(cover.right() + std::lerp(12.f, 18.f, np) + (on_stage.x - beside.x) * np, std::lerp(in_console.x, on_stage.x, late), under);
        cap.y = std::lerp(cover.y + std::lerp(console_b1 - small.y, beside_b1, np) + (on_stage.y - beside.y) * np, std::lerp(in_console.y, on_stage.y, late), under);

        // The larger the cover, the higher it floats over the stage.
        const float depth = smooth01((size - 64) / 136);
        const float radius = std::lerp(t.radius_s(), t.radius_l(), depth);

        // The thumbnail stays through the move; the stage's larger picture fades in over it once it has loaded.
        const float change = ui.progress(playback_.changed_at(), 520);
        const int preview_px = Images::tier(small.w * p.scale()), sharp_px = Images::tier((wide_ ? std::max(420.f, large_cover_w) : stacked.cover.w) * p.scale());
        struct Artwork {
            const Images::Entry *sharp, *preview;
            float sharp_alpha, preview_alpha;
        };
        auto artwork = [&](std::string_view url) {
            const auto *sharp = np > 0 && sharp_px > preview_px ? &images_.get(url, static_cast<uint32_t>(sharp_px)) : nullptr;
            const float alpha = sharp && sharp->ready ? ui.progress(sharp->ready_at, 240, ease::standard) : 0.f;
            const auto *preview = alpha < 1 ? &images_.get(url, static_cast<uint32_t>(preview_px)) : nullptr;
            return Artwork{sharp, preview, alpha, preview && preview->ready ? ui.progress(preview->ready_at, 320, ease::standard) : 0.f};
        };
        const auto current_art = artwork(track->cover);
        const bool cover_opaque = change >= 1.f && (current_art.sharp_alpha >= 1.f || current_art.preview_alpha >= 1.f);
        const std::optional<Rect> shadow_hole = cover_opaque ? std::optional<Rect>(cover.inset(radius + 1.f)) : std::nullopt;
        if (depth > 0) {
            p.shadow({cover.x, cover.y + 12, cover.w, cover.h}, radius, 64, t.accent.with_alpha(0.08f * depth * presence), false, shadow_hole);
        }
        p.shadow({cover.x, cover.y + std::lerp(2.f, 18.f, depth), cover.w, cover.h}, radius, std::lerp(8.f, 48.f, depth), t.shadow.with_alpha(std::lerp(0.4f, 0.9f, depth)), false,
                 shadow_hole);
        auto paint_art = [&](const Artwork &art) {
            if (art.sharp_alpha < 1 && art.preview_alpha < 1) {
                p.rect(cover, t.fill(1.4f), radius);
                p.set_zoom(cover.w * 0.36f / 24, cover.x + cover.w / 2, cover.y + cover.h / 2);
                p.icon("music", ui::center(cover, 24, 24), t.text_dim.with_alpha(0.5f * (1 - art.preview_alpha)));
                p.set_zoom(1);
            }
            if (art.preview_alpha > 0) {
                Fade fade(p, art.preview_alpha);
                p.image(cover, art.preview->tex, radius);
            }
            if (art.sharp_alpha > 0) {
                Fade fade(p, art.sharp_alpha);
                p.image(cover, art.sharp->tex, radius);
            }
        };
        const Track &before = playback_.previous();
        if (change < 1 && !before.cover.empty()) {
            paint_art(artwork(before.cover));
        }
        {
            Fade fade(p, change);
            paint_art(current_art);
        }
        p.rect(cover, {}, radius, t.surface_edge(0.9f).mix(white.with_alpha(0.10f), depth), 1);

        // Pre-cache current (for opening the stage) plus next/previous large covers and blurred backdrops, and keep
        // them hot on active frames so browsing other pages does not evict the upcoming track before it plays.
        warmed_px_ = static_cast<uint32_t>(std::max(sharp_px, preview_px));
        warm_adjacent(np == 0);

        // While it moves, the text is scaled from glyphs at the stage's sizes instead of being rasterized at a new
        // size every frame. A line that does not fit fades out softly inside its clipped bounds so nothing ever
        // collides with the heart button or adjacent columns.
        const bool settled = np == 0 || (np == 1 && (under == 0 || under == 1));
        auto line = [&](float x, float y, std::string_view s, float size, float raster, ui::Color color, float w, uint8_t features = 0, bool overflow_tip = true) {
            if (w <= 0) {
                return 0.f;
            }
            if (settled) {
                raster = size;
            }
            const float zoom = size / raster, limit = w / zoom;
            const TextStyle style{.size = raster, .color = color, .features = features};
            const auto &shaped = p.shape(s, style);
            const float width = shaped.width * raster;
            const float asc = p.ascent(size), desc = p.descent(size);
            const Rect line_box{x - 1, y - asc - 2, w + 1, asc + desc + 4};
            if (overflow_tip && settled && width > limit && change >= 1 && ui.hovering(line_box)) {
                ui.tooltip(ui.id(s), line_box, s);
            }
            p.push_clip(line_box);
            p.set_zoom(zoom, x, y);
            if (width > limit) {
                const float soft = std::min(24.f, w * 0.35f) / zoom;
                p.set_wipe(x + limit - soft * 0.5f, soft, color.with_alpha(0));
            }
            p.text_shaped(x, y, s, shaped, style);
            p.clear_wipe();
            p.set_zoom(1);
            p.pop_clip();
            return std::min(width, limit) * zoom;
        };
        // The album and the stream's format belong to the stage and come in as the text arrives there.
        const float detail = smooth01((f - 0.6f) / 0.4f);
        // Immersive fullscreen keeps the title and the artist; the heart and the stream's format leave with the controls.
        const float extras = std::lerp(1.f, chrome_, fs_k_);
        float text_w = 0;
        auto caption = [&](const Track &song, float alpha, float dx, float dy, bool live) {
            Fade fade(p, alpha);
            const float x = cap.x + dx, y = cap.y + dy, k = cap.sub / t.fs(type::lead);
            const bool likes = provider(song).capabilities.likes;
            const bool stage_more = under > 0.5f && playback_.index() >= 0;
            const float right_reserve = (likes ? 36.f : 0.f) + (stage_more ? 34.f * f : 0.f);
            const float title_w = line(x, y, song.title, cap.title, t.fs(type::display), t.text, std::max(0.f, cap.w - right_reserve), f > 0.5f ? text::semibold : text::medium);
            const float artist_w = line(x, y + cap.gap, song.artist, cap.sub, t.fs(type::lead), t.text_dim, cap.w - (likes ? 36.f * (1.f - f) : 0.f));
            if (live) {
                text_w = std::max(title_w, artist_w);
            }
            if (detail > 0 && under > 0 && !song.album.empty()) {
                Fade more(p, detail * under);
                line(x + artist_w, y + cap.gap, small_format<128>(" · {}", song.album), cap.sub, t.fs(type::lead), t.text_dim, cap.w - artist_w);
            }
            if (detail > 0 && live && has_audio_info && extras > 0.01f) {
                Fade more(p, detail * extras);
                const bool interactive = settled && np >= 1 && (!fullscreen_ || chrome_ > 0.01f);
                const bool switchable = shell_.can_switch_quality(&song) && !playback_.level().empty();
                auto &format = audio_label_;
                format.clear();
                auto append = [&](std::string_view part) {
                    if (part.empty()) {
                        return;
                    }
                    if (!format.empty()) {
                        format += ", ";
                    }
                    format += part;
                };
                if (!switchable) {
                    append(quality_name(playback_.level()));
                }
                const std::string_view codec_sv = !player.codec().empty() ? player.codec() : std::string_view(stream_spec.format);
                const uint32_t rate_hz = player.format().rate > 0 ? player.format().rate : static_cast<uint32_t>(std::max(0, stream_spec.sample_rate));
                const int kbps = player.bitrate_kbps() > 0 ? player.bitrate_kbps() : stream_spec.bitrate;
                if (!codec_sv.empty() || stream_spec.bit_depth > 0 || rate_hz > 0) {
                    append(audio_spec_label(codec_sv, stream_spec.bit_depth, rate_hz, rate_hz == 0 ? kbps : 0));
                }
                if (playback_.trial()) {
                    append(lyren::tr("Preview"));
                }
                if (const auto &fb = playback_.fallback_source()) {
                    const auto *entry = env_.providers.entry(fb->source, fb->instance);
                    append(small_trf<48>("via {}", lyren::tr(entry ? entry->short_name : platform(fb->source).short_name)));
                }
                const float spd = playback_.speed();
                const bool custom_speed = std::abs(spd - 1.f) > 1e-3f;
                const float format_y = y + cap.gap + std::lerp(beside_fgap, 24.f * k, under);
                const float fs = std::lerp(beside_fmt_sz, t.fs(type::caption) * k, under);
                float cur_x = x, rem_w = cap.w;
                auto caption_link = [&](ui::Id id, std::string_view text, std::string_view tip, bool chevron, auto on_click, auto on_rclick) {
                    if (text.empty() || rem_w <= 0) {
                        return;
                    }
                    const float chev = chevron ? std::max(9.f, std::round(fs * 0.85f)) : 0.f;
                    const float extra = chevron ? 2.f + chev : 0.f;
                    const float text_lim = std::max(0.f, rem_w - extra);
                    float hot = 0.f;
                    if (interactive) {
                        const float hit_w = std::min(p.measure(text, {.size = fs}), text_lim) + (text_lim > 0 ? extra : 0.f);
                        if (hit_w > 0) {
                            const Rect hit{cur_x, std::round(format_y - p.ascent(fs) - 2), hit_w, std::round(fs + 6)};
                            const auto it = ui.interact(id, hit);
                            hot = ui.anim(id, it.hovered ? 1.f : 0.f, ui::pace::quick);
                            if (it.hovered) {
                                ui.cursor = wl::Cursor::pointer;
                                if (!it.held) {
                                    ui.tooltip(id, hit, tip);
                                }
                            }
                            if (it.clicked) {
                                on_click(hit);
                            }
                            if (it.right_clicked) {
                                on_rclick(hit, it.px, it.py);
                            }
                        }
                    }
                    const ui::Color ink = t.faint().mix(t.text.with_alpha(0.86f), hot);
                    const float drawn = line(cur_x, format_y, text, fs, t.fs(type::caption), ink, text_lim, 0, false);
                    const float total = drawn + (text_lim > 0 ? extra : 0.f);
                    if (chevron && text_lim > 0) {
                        p.icon("chevron-down", {cur_x + drawn + 2.f, std::round(cap_center_y(format_y, fs) - chev * 0.5f), chev, chev}, ink);
                    }
                    if (hot > 0.01f && total > 0) {
                        p.rect({cur_x, std::round(format_y + 3), total, 1}, ink.with_alpha(0.6f * hot));
                    }
                    cur_x += total + 12.f;
                    rem_w = std::max(0.f, cap.w - (cur_x - x));
                };
                if (switchable) {
                    caption_link(
                        ui.id("stage-audio-quality"), quality_name(playback_.level()), lyren::tr("Audio quality"), true,
                        [&](Rect r) {
                            shell_.open_quality_menu(ui, r.x, r.bottom() + 6.f);
                        },
                        [&](Rect r, float, float) {
                            shell_.open_quality_menu(ui, r.x, r.bottom() + 6.f);
                        });
                }
                if (custom_speed) {
                    const auto spd_txt = small_format<16>("{:g}x", spd);
                    caption_link(
                        ui.id("stage-speed"), spd_txt, lyren::tr("Playback speed"), true,
                        [&](Rect r) {
                            shell_.open_speed_menu(ui, r.x, r.bottom() + 6.f);
                        },
                        [&](Rect r, float, float) {
                            shell_.open_speed_menu(ui, r.x, r.bottom() + 6.f);
                        });
                }
                caption_link(
                    ui.id("stage-audio-info"), format, lyren::tr("Audio info"), false,
                    [&](Rect) {
                        show_audio_info(ui);
                    },
                    [&](Rect, float px, float py) {
                        if (shell_.can_switch_quality(&song)) {
                            shell_.open_quality_menu(ui, px, py);
                        }
                    });
            }
            if (extras <= 0.01f) {
                return;
            }
            Fade calm(p, extras);
            const float hy = std::lerp(small.y + (small.h - 32) * 0.5f, cap_center_y(y, cap.title) - 16, f);
            const float stage_actions_w = (likes ? 32.f : 0.f) + (stage_more ? (likes ? 34.f : 32.f) : 0.f);
            float stage_next_x = x + std::min(title_w + 6.f, std::max(0.f, cap.w - stage_actions_w));
            if (likes) {
                const float heart_px = std::lerp(16.f, 20.f, f);
                const float max_hx_console = std::max(0.f, cap.w - 32.f);
                const float hx_console = cap.x + std::min(std::max(title_w, artist_w) + 10.f, max_hx_console);
                const float hx = std::lerp(hx_console, stage_next_x, f);
                const Rect at{hx, hy, 32, 32};
                if (live && settled && (!fullscreen_ || chrome_ > 0.01f)) {
                    heart(ui, ui.id("np-like"), at, song, heart_px);
                } else {
                    const bool liked = library_.liked(song);
                    p.set_zoom(heart_size(ui, song, heart_px) / 20, at.x + 16, at.y + 16);
                    p.icon(liked ? "heart-fill" : "heart", ui::center(at, 20, 20), liked ? t.accent : t.text_dim);
                    p.set_zoom(1);
                }
                stage_next_x = at.right() + 2.f;
            }
            if (live && settled && np >= 1 && stage_more && (!fullscreen_ || chrome_ > 0.01f)) {
                const Rect more_r{std::min(stage_next_x, x + cap.w - 32.f), hy, 32, 32};
                if (ui.icon_button(ui.id("stage-more"), more_r, "ellipsis", 18, false, lyren::tr("More"))) {
                    shell_.tracks.menu(ui, more_r.x, more_r.bottom() + 6.f, playback_.queue(), playback_.index());
                }
            }
        };
        // A new song's text glides in along the skip direction as the old one leaves.
        const float dir = static_cast<float>(playback_.switch_dir());
        const float out = smooth01(change / 0.45f), in = smooth01((change - 0.25f) / 0.75f);
        if (out < 1 && !before.title.empty()) {
            caption(before, 1 - out, -8.f * dir * out, -3.f * out, false);
        }
        caption(*track, in, 8.f * dir * (1 - in), 3.f * (1 - in), true);

        // On the settled stage, right-clicking the cover opens the song's actions, and clicking artist/album jumps there.
        if (settled && np >= 1) {
            if (fullscreen_ && chrome_ <= 0.01f) {
                return;
            }
            if (const auto cov_it = ui.interact(ui.id("stage-cover"), cover); cov_it.right_clicked && playback_.index() >= 0) {
                shell_.tracks.menu(ui, cov_it.px, cov_it.py, playback_.queue(), playback_.index());
            }
            {
                std::inplace_vector<std::pair<std::string_view, std::string_view>, 8> linked;
                for_each_track_artist(*track, [&](std::string_view id, std::string_view name) {
                    if (!id.empty() && linked.size() < linked.capacity()) {
                        linked.emplace_back(id, name);
                    }
                });
                if (!linked.empty()) {
                    const float aw = std::min(p.measure(track->artist, {.size = cap.sub}), cap.w);
                    const Rect ar{cap.x, cap.y + cap.gap - p.ascent(cap.sub) - 2, aw, cap.sub + 6};
                    const ui::Id aid = ui.id("stage-artist");
                    const auto ait = ui.interact(aid, ar);
                    if (ait.hovered) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    if (const float ahot = ui.anim_zero(aid, ait.hovered ? 1.f : 0.f, ui::pace::quick); ahot > 0.01f) {
                        p.rect({ar.x, cap.y + cap.gap + 3, aw, 1}, t.text_dim.with_alpha(0.6f * ahot));
                    }
                    if (ait.clicked) {
                        std::inplace_vector<ArtistRef, 8> refs;
                        for (const auto &[id, name] : linked) {
                            refs.push_back({std::string(id), std::string(name)});
                        }
                        open_artist_menu(ui, ait.px, ait.py, track->source, track->instance, refs);
                    }
                }
            }
            if (under > 0.5f && !track->album.empty() && !track->album_id.empty()) {
                const float aw = p.measure(track->artist, {.size = cap.sub});
                const float sep_w = p.measure(" · ", {.size = cap.sub});
                const float alb_x = cap.x + aw + sep_w;
                if (const float rem = cap.x + cap.w - alb_x; rem > 16) {
                    const float alb_w = std::min(p.measure(track->album, {.size = cap.sub}), rem);
                    const Rect alr{alb_x, cap.y + cap.gap - p.ascent(cap.sub) - 2, alb_w, cap.sub + 6};
                    const ui::Id bid = ui.id("stage-album");
                    const auto bit = ui.interact(bid, alr);
                    if (bit.hovered) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    if (const float bhot = ui.anim_zero(bid, bit.hovered ? 1.f : 0.f, ui::pace::quick); bhot > 0.01f) {
                        p.rect({alr.x, cap.y + cap.gap + 3, alb_w, 1}, t.text_dim.with_alpha(0.6f * bhot));
                    }
                    if (bit.clicked) {
                        browser_.open(Page::album, {.kind = CardKind::album,
                                                    .source = track->source,
                                                    .instance = track->instance,
                                                    .id = track->album_id,
                                                    .title = track->album,
                                                    .subtitle = track->artist,
                                                    .cover = track->cover});
                    }
                }
            }
            return;
        }
        // In the console, what plays is the way up to the stage, and right-clicking opens the song's actions.
        if (np > 0) {
            return;
        }
        const ui::Id id = ui.id("bar-cover");
        const auto it = ui.interact(id, {cover.x, cover.y, console.caption.x - cover.x + std::min(text_w, console.caption.w), cover.h});
        if (const float hot = ui.anim(id, it.hovered ? 1 : 0, 150); hot > 0) {
            p.rect(cover, ui::Color{0, 0, 0, 0.42f * hot}, radius);
            p.icon("chevron-up", ui::center(cover, 20, 20), white.with_alpha(hot));
            ui.cursor = wl::Cursor::pointer;
        }
        if (it.clicked) {
            show(true);
        } else if (it.right_clicked && playback_.index() >= 0) {
            shell_.tracks.menu(ui, it.px, it.py, playback_.queue(), playback_.index());
        }
    }

    void Stage::draw(ui::Ui &ui, Rect window, Rect strip, Rect page, float k, float wide) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Track *track = playback_.current();
        update_chrome(ui, strip, k);

        // Container transform: the player's card grows into the window along the stage's own spring, so the sheet, the
        // cover travelling on it and the page dimming under it all move as one; what the stage holds is revealed by it.
        const Rect origin = PlayerBar::layout(strip).card;
        const float expand = std::clamp(k, 0.f, 1.f);
        const float container_a = smooth01(k / 0.3f);
        const Rect frame = expand >= 0.999f ? window : mix(origin, window, expand);
        const float rad = std::lerp(t.radius_sheet(), ui.window_radius, expand);
        if (expand < 0.999f) {
            p.rect(window, ui::Color{0, 0, 0, 0.32f * expand}, ui.window_radius);
        }

        // Cover-derived palette backdrop with OKLab lightness clamped so white lyrics stay legible on any artwork.
        struct BackdropColors {
            ui::Color base, cloud1, cloud2, deep;
            float gain = 0.72f;  // how far the blurred cover is dimmed, by its brightness
            float image = 0.42f; // how much of it shows: a white field with a spot of colour says little as a picture
        };
        const BackdropColors neutral{
            .base = t.bg.mix(t.accent, 0.08f),
            .cloud1 = t.accent.mix(t.bg, 0.72f),
            .cloud2 = t.bg.mix(t.accent, 0.14f),
            .deep = t.bg,
        };
        auto tone_of = [&](const gfx::Palette &pal) -> BackdropColors {
            if (!pal.valid) {
                return neutral;
            }
            auto to_c = [](gfx::Rgb c) {
                return ui::Color{c.r, c.g, c.b, 1.f};
            };
            // A pale, sparse cover keeps the hue of its few colours, only more quietly than a colourful one; its
            // lights never fade into the flat grey of its white field.
            const float vivid = smooth01(pal.colourful / 0.5f);
            return {
                .base = ui::backdrop_tone(to_c(pal.colors[0]), 0.18f, 0.30f, std::lerp(0.06f, 0.10f, vivid)),
                .cloud1 = ui::backdrop_tone(to_c(pal.colors[1]), 0.32f, 0.46f, 0.15f),
                .cloud2 = ui::backdrop_tone(to_c(pal.colors[2]), 0.26f, 0.40f, 0.13f),
                .deep = ui::backdrop_tone(to_c(pal.colors[0]), 0.08f, 0.14f, 0.05f),
                .gain = std::clamp(0.32f / std::max(pal.luma, 0.2f), 0.3f, 0.92f),
                .image = std::lerp(0.2f, 0.42f, vivid),
            };
        };
        auto mix_bd = [](const BackdropColors &a, const BackdropColors &b, float u) -> BackdropColors {
            return {
                .base = a.base.mix_oklab(b.base, u),
                .cloud1 = a.cloud1.mix_oklab(b.cloud1, u),
                .cloud2 = a.cloud2.mix_oklab(b.cloud2, u),
                .deep = a.deep.mix_oklab(b.deep, u),
                .gain = std::lerp(a.gain, b.gain, u),
                .image = std::lerp(a.image, b.image, u),
            };
        };

        const float change = ui.progress(playback_.changed_at(), 620, ease::standard);
        const Images::Entry *cur_e = track ? &images_.get(track->cover, 128, true) : nullptr;
        const Images::Entry *prev_e = (change < 1 && !playback_.previous().cover.empty()) ? &images_.get(playback_.previous().cover, 128, true) : nullptr;
        const BackdropColors cur_bd = (cur_e && cur_e->ready) ? mix_bd(neutral, tone_of(cur_e->palette), ui.progress(cur_e->ready_at, 480, ease::standard)) : neutral;
        const BackdropColors prev_bd = (prev_e && prev_e->ready) ? tone_of(prev_e->palette) : neutral;
        const BackdropColors bd = change < 1 ? mix_bd(prev_bd, cur_bd, change) : cur_bd;

        // Immersive fullscreen lets the light drift and breathe while the music plays, at a pace the eye never follows.
        const bool drifting = fullscreen_ && playback_.playing() && t.motion > 0;
        if (drifting) {
            drift_ += std::min(ui.now - std::exchange(drift_at_, ui.now), 0.1);
            ui.wake(ui.now + 1.0 / 30);
        } else {
            drift_at_ = ui.now;
        }
        const float sway = t.motion > 0 ? fs_k_ : 0.f;
        const auto phase = [&](double period) {
            return static_cast<float>(std::fmod(drift_ / period, 1.0)) * 2 * std::numbers::pi_v<float>;
        };
        // Compose all backdrop layers (base, soft colour clouds, blurred cover, immersive bloom and vignettes) into one
        // aspect-matched low-res float texture and blit it through a single rounded-rect image pass. That keeps every
        // cloud strictly inside the window's rounded corners and collapses ~7 full-screen passes into one.
        const float max_dim = std::max({window.w, window.h, 1.f});
        const float bd_scale = 192.f / max_dim;
        const uint32_t bw = static_cast<uint32_t>(std::clamp(std::lround(window.w * bd_scale), 32l, 192l));
        const uint32_t bh = static_cast<uint32_t>(std::clamp(std::lround(window.h * bd_scale), 32l, 192l));
        if (!backdrop_has_tex_ || bw != backdrop_w_ || bh != backdrop_h_) {
            if (backdrop_has_tex_) {
                images_.renderer().destroy_texture(backdrop_tex_);
            }
            backdrop_tex_ = images_.renderer().create_render_texture(bw, bh);
            backdrop_has_tex_ = true;
            backdrop_valid_ = false;
            backdrop_w_ = bw, backdrop_h_ = bh;
        }
        const float img_weight = std::lerp(cur_bd.image, 0.7f, fs_k_);
        const float prev_weight = std::lerp(prev_bd.image, 0.7f, fs_k_);
        const float cur_a = (cur_e && cur_e->ready) ? change * ui.progress(cur_e->ready_at, 480, ease::standard) * img_weight : 0.f;
        const float prev_a = (change < 1 && prev_e && prev_e->ready) ? (1.f - change) * ui.progress(prev_e->ready_at, 480, ease::standard) * prev_weight : 0.f;
        const float depth = track ? fs_k_ * smooth01((k - 0.5f) / 0.5f) : 0.f;
        Rect bloom{};
        if (depth > 0.01f) {
            const Rect cov = mix(layout(page, false, fs_k_).cover, layout(page, true, fs_k_).cover, wide);
            const float breath = 1 + 0.04f * sway * std::sin(phase(9));
            const Rect b = ui::center(cov, cov.w * 1.1f * breath, cov.h * 1.1f * breath);
            const float sx = static_cast<float>(bw) / std::max(window.w, 1.f), sy = static_cast<float>(bh) / std::max(window.h, 1.f);
            bloom = {(b.x - window.x) * sx, (b.y + cov.h * 0.06f - window.y) * sy, b.w * sx, b.h * sy};
        }
        const BackdropKey key{
            .w = bw,
            .h = bh,
            .base = bd.base,
            .cloud1 = bd.cloud1,
            .cloud2 = bd.cloud2,
            .deep = bd.deep,
            .cur_tex = cur_a > 0 ? cur_e->tex : UINT32_MAX,
            .prev_tex = prev_a > 0 ? prev_e->tex : UINT32_MAX,
            .cur_ready = cur_a > 0 ? cur_e->ready_at : 0.0,
            .prev_ready = prev_a > 0 ? prev_e->ready_at : 0.0,
            .cur_a = cur_a,
            .prev_a = prev_a,
            .cur_gain = cur_bd.gain,
            .prev_gain = prev_bd.gain,
            .fs_k = fs_k_,
            .sway = sway,
            .depth = depth,
            .drift = sway > 0 ? drift_ : 0.0,
            .bloom = {bloom.x, bloom.y, bloom.w, bloom.h},
        };
        if (!backdrop_valid_ || key != backdrop_key_) {
            const Rect canvas{0, 0, static_cast<float>(bw), static_cast<float>(bh)};
            p.capture(images_.renderer().render_texture(backdrop_tex_), 1.f, [&](ui::Painter &bp) {
                bp.rect(canvas, bd.base);
                const float cw = canvas.w * 0.46f, ch = canvas.h * 0.46f;
                const float blur = std::max(canvas.w, canvas.h) * 0.34f;
                auto cloud = [&](float fx, float fy, float s, ui::Color c, float alpha) {
                    const float w = cw * s, h = ch * s;
                    bp.shadow({canvas.w * fx - w / 2, canvas.h * fy - h / 2, w, h}, std::min(w, h) * 0.5f, blur, c.with_alpha(alpha));
                };
                const float a = phase(23), b = phase(31), c = phase(37);
                cloud(0.147f + 0.06f * sway * std::sin(a), 0.147f + 0.05f * sway * std::cos(a * 1.3f), 1 + 0.08f * sway * std::sin(b), bd.cloud1, 0.42f);
                cloud(0.853f + 0.05f * sway * std::cos(b), 0.853f + 0.06f * sway * std::sin(b * 0.8f), 1 + 0.08f * sway * std::cos(a), bd.cloud2, 0.32f);
                if (fs_k_ > 0.01f) {
                    cloud(0.64f + 0.07f * sway * std::sin(c), 0.42f + 0.06f * sway * std::cos(c * 1.2f), 0.9f + 0.1f * sway * std::sin(c * 0.7f),
                          bd.cloud1.mix_oklab(bd.cloud2, 0.5f), 0.24f * fs_k_);
                }
                // Immersive fullscreen lets the blurred cover itself fill the room: drawn in close and slowly wandering.
                Rect full_uv = cover_uv(1, canvas.w / std::max(canvas.h, 1.f));
                if (fs_k_ > 0) {
                    const float z = 1 + 0.2f * fs_k_, w = full_uv.w / z, h = full_uv.h / z;
                    full_uv = {full_uv.x + (full_uv.w - w) * (0.5f + 0.4f * std::sin(phase(53))), full_uv.y + (full_uv.h - h) * (0.5f + 0.4f * std::cos(phase(41))), w, h};
                }
                if (prev_a > 0.005f) {
                    Fade art(bp, prev_a);
                    bp.image(canvas, prev_e->tex, 0, {prev_bd.gain, prev_bd.gain, prev_bd.gain, 1.f}, full_uv);
                }
                if (cur_a > 0.005f) {
                    Fade art(bp, cur_a);
                    bp.image(canvas, cur_e->tex, 0, {cur_bd.gain, cur_bd.gain, cur_bd.gain, 1.f}, full_uv);
                }
                if (depth > 0.01f) {
                    bp.shadow(bloom, bloom.w * 0.5f, bloom.w * 0.72f, bd.cloud1.with_alpha(0.3f * depth));
                    bp.gradient({0, 0, canvas.w, canvas.h * 0.22f}, bd.deep.with_alpha(0.42f * depth), bd.deep.with_alpha(0));
                    bp.gradient({0, canvas.h * 0.7f, canvas.w, canvas.h * 0.3f}, bd.deep.with_alpha(0), bd.deep.with_alpha(0.55f * depth));
                }
                bp.hgradient(canvas, bd.deep.with_alpha(0.08f), bd.deep.with_alpha(0.46f));
                bp.gradient(canvas, bd.deep.with_alpha(0.f), bd.deep.with_alpha(0.38f));
            });
            backdrop_key_ = key;
            backdrop_valid_ = true;
        }
        const Rect sub_uv{
            (frame.x - window.x) / std::max(window.w, 1.f),
            (frame.y - window.y) / std::max(window.h, 1.f),
            frame.w / std::max(window.w, 1.f),
            frame.h / std::max(window.h, 1.f),
        };
        p.image(frame, backdrop_tex_, rad, {1.f, 1.f, 1.f, container_a}, sub_uv, true);

        // Quiet icon-only controls at the top-left; hover reveals a soft pill, and fullscreen idle fades them out.
        const bool fs = fullscreen_;
        auto top_btn = [&](ui::Id id, Rect at, std::string_view icon, float icon_sz, std::string_view tip) {
            const auto it = ui.interact(id, at);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [hot, down] = ui.feel(id, it);
            if (hot > 0.005f) {
                const Rect disc = at.inset(down * 1.5f);
                p.rect(disc, white.with_alpha((0.12f + 0.06f * down) * hot), disc.h / 2);
            }
            p.set_zoom((icon_sz - down * 1.2f) / icon_sz, at.x + at.w / 2, at.y + at.h / 2);
            p.icon(icon, ui::center(at, icon_sz, icon_sz), t.text_dim.mix(t.text, hot));
            p.set_zoom(1);
            if (it.hovered && !it.held) {
                ui.tooltip(id, at, tip);
            }
            return it.clicked;
        };
        ui.push_clip(frame);
        if (const float head_k = smooth01((k - 0.6f) / 0.4f) * chrome_; head_k > 0.005f) {
            Fade head_fade(p, head_k);
            ui::Enabled head_live(ui, head_k >= 0.5f, 1.f);
            // Immersive fullscreen keeps only the way out of it, sliding into the close button's place.
            const float top_y = window.y + (metrics::titlebar_h - 30.f) * 0.5f;
            if (const float close_k = smooth01((0.5f - fs_k_) / 0.5f); close_k > 0.01f) {
                Fade close_fade(p, close_k);
                ui::Enabled close_live(ui, close_k >= 0.5f, 1.f);
                if (top_btn(ui.id("stage-close"), {window.x + 25, top_y, 30, 30}, "chevron-down", 16, lyren::tr("Close"))) {
                    show(false);
                }
            }
            if (top_btn(ui.id("stage-fullscreen"), {window.x + 59 - 34 * fs_k_, top_y, 30, 30}, fs ? "minimize" : "maximize", 16,
                        lyren::tr(fs ? "Exit fullscreen" : "Fullscreen"))) {
                if (fs) {
                    exit_fullscreen();
                } else {
                    toggle_fullscreen();
                }
            }
        }

        const float lyrics_k = smooth01((k - 0.45f) / 0.55f);
        if (lyrics_k > 0.005f && !track) {
            Fade empty_fade(p, lyrics_k);
            page.y += (1 - lyrics_k) * 18;
            empty(ui, page, "music", lyren::tr("Nothing playing"), lyren::tr("Play a song to see its lyrics here"));
        } else if (lyrics_k > 0.005f) {
            // The lyrics move between the column beside the cover and the space under it; the lines wrap once at the
            // width they settle at, whatever the page passes through on its way there.
            const float settled_wrap_w = layout(last_page_, wide_, fs ? 1.f : 0.f).lyrics.w;
            lyrics(ui, mix(layout(page, false, fs_k_).lyrics, layout(page, true, fs_k_).lyrics, wide), 1 - wide, settled_wrap_w, lyrics_k);
        }
        ui.pop_clip();
    }

    void Stage::lyrics(ui::Ui &ui, Rect r, float centered, float wrap_w, float stage_k) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &lines = playback_.lyrics();
        const float base_size = fullscreen_ ? fullscreen_lyric_size : lyric_size;
        // While the window turns immersive, the lines are set at the size they settle at and scaled from the one they
        // left about the line in focus, so the text grows with the page instead of jumping or re-wrapping every frame.
        const float zoom = std::lerp(fullscreen_ ? lyric_size : fullscreen_lyric_size, base_size, fullscreen_ ? fs_k_ : 1 - fs_k_) / base_size;
        // The secondary tracks keep their proportion to the lines they follow.
        const float grow = base_size / lyric_size;
        const TextStyle main{.size = t.fs(base_size), .features = text::semibold | text::lyrics}, roma{.size = std::round(t.fs(type::label) * grow), .features = text::lyrics},
            sub{.size = std::round(t.fs(type::lead) * grow), .features = text::lyrics};
        const float main_lh = std::round(main.size * 1.45f), roma_lh = std::round(roma.size * 1.45f), sub_lh = std::round(sub.size * 1.5f), gap = std::round(20 * grow),
                    soft = main.size * 0.8f;
        const uint64_t serial = playback_.lyrics_serial();
        if (layout_serial_ != serial) {
            layout_ = std::vector<Block>{};
            wrapped_ = std::vector<std::string_view>{};
            scrolls_.clear();
            settled_.reset();
            last_target_ = {};
            layout_dirty_ = false;
            manual_until_ = 0;
            ripple_ = false;
            switched_ = -10;
            cancel_selection();
            layout_serial_ = serial;
        }
        if (playback_.lyrics_loading()) {
            Fade load_fade(p, stage_k);
            return ui.spinner(ui::center(r, 22, 22), t.text_dim, 2);
        }
        if (lines.empty()) {
            Fade empty_fade(p, stage_k);
            const auto style = t.style(type::heading, t.text_dim);
            const float w = p.measure(lyren::tr("No lyrics available"), style);
            const Track *cur = playback_.current();
            const float cy = r.y + r.h * 0.5f - (cur ? 18.f : 0.f);
            ui.label({r.x + (r.w - w) / 2 * centered, cy - 16.f, w + 1, 32.f}, lyren::tr("No lyrics available"), style);
            if (cur && (!fullscreen_ || chrome_ > 0.01f) && stage_k >= 0.7f) {
                const auto sw_lbl = lyren::tr("Switch lyrics");
                const float bw = ui.button_width(sw_lbl, true);
                const Rect btn{r.x + (r.w - bw) / 2 * centered, cy + 24.f, bw, ui::control::medium};
                if (ui.button(ui.id("empty-switch-lyrics"), btn, sw_lbl, ui::ButtonKind::secondary, "captions")) {
                    shell_.dialogs.lyric_candidates(ui, *cur);
                }
            }
            return;
        }
        bool cancel_sel = false;
        const float sel_k = ui.spring(ui.id("lyric-sel-bar"), selecting_ && r.h > 88 ? 1.f : 0.f, 240);
        const float sel_clamped = std::clamp(sel_k, 0.f, 1.f);
        if (sel_clamped > 0.01f && r.h > 88) {
            const float bar_slot = std::round(54.f * sel_clamped);
            const Rect slot = ui::cut_top(r, bar_slot);
            const Rect bar{slot.x, slot.y - (54.f - bar_slot) * 0.5f, slot.w, 46.f};
            Fade fade(p, sel_clamped);
            ui::Enabled live(ui, selecting_ && sel_clamped >= 0.5f, 1.f);
            ui.push_clip({slot.x - 4, slot.y, slot.w + 8, slot.h});
            const auto make_lbl = lyren::tr("Create card"), cancel_lbl = lyren::tr("Cancel");
            const float make_w = ui.button_width(make_lbl, true), cancel_w = ui.button_width(cancel_lbl);
            const float by = bar.y + (bar.h - ui::control::medium) / 2;
            const Rect make_r{bar.right() - make_w, by, make_w, ui::control::medium};
            const Rect cancel_r{make_r.x - cancel_w - 8, by, cancel_w, ui::control::medium};
            const auto status =
                selected_.empty() ? small_format<48>("{}", lyren::tr("Select lyric lines")) : small_trf<48>("{} / {} selected", selected_.size(), selected_.capacity());
            ui.label({bar.x, bar.y, std::max(0.f, cancel_r.x - bar.x - 12), bar.h}, status, t.style(type::label, t.text_dim, text::medium | text::tabular_nums));
            cancel_sel = ui.button(ui.id("lyric-sel-cancel"), cancel_r, cancel_lbl, ui::ButtonKind::ghost);
            {
                ui::Enabled can_make(ui, !selected_.empty());
                if (ui.button(ui.id("lyric-sel-create"), make_r, make_lbl, ui::ButtonKind::primary, "image")) {
                    show_lyric_card(ui);
                }
            }
            p.rect({bar.x, bar.bottom() - 1, bar.w, 1}, t.line(0.55f));
            ui.pop_clip();
        }
        const double now = playback_.lyric_time();
        const int current = lyric_at(lines, now + lyric_lead);
        // A long pause before a line, at the start or after a word-timed line (the others do not say where they end):
        // three dots take the stage and fill up until the line comes.
        int pause = -1;
        double pause_from = 0, pause_to = 0;
        if (const auto next = static_cast<size_t>(current + 1); !selecting_ && next < lines.size()) {
            const LyricLine *before = current >= 0 ? &lines[static_cast<size_t>(current)] : nullptr;
            const double from = !before ? 0 : before->words.empty() ? -1 : before->words.back().time() + before->words.back().duration() + 0.3;
            const double to = lines[next].time - lyric_lead;
            if (from >= 0 && to - from >= 5 && now >= from) {
                pause = static_cast<int>(next), pause_from = from, pause_to = to;
            }
        }
        // What the view centres on: 2i is line i, 2i - 1 the dots before it, which push it and the lines after it down.
        const float dots_h = main_lh, room = dots_h + gap;
        const int focus = pause >= 0 ? 2 * pause - 1 : 2 * std::max(current, 0);
        const float anchor = r.h * 0.4f;
        const bool has_dots = focus % 2 != 0;
        const int dots_idx = (focus + 1) / 2;

        const float roma_k = std::clamp(ui.spring(ui.id("stage-lyric-roma"), wants_romanization(aux_) ? 1.f : 0.f, 360.f), 0.f, 1.f);
        const float trans_k = std::clamp(ui.spring(ui.id("stage-lyric-trans"), wants_translation(aux_) ? 1.f : 0.f, 360.f), 0.f, 1.f);
        const float text_w = selecting_ && centered >= 0.5f ? std::max(120.f, wrap_w - 32.f) : wrap_w;
        const bool new_lines = layout_.size() != lines.size();
        const bool rewrap = new_lines || layout_dirty_ || layout_w_ != text_w || layout_size_ != main.size;
        const bool reflow = rewrap || layout_roma_k_ != roma_k || layout_trans_k_ != trans_k;
        const bool relayout = !new_lines && reflow;
        const bool was_manual = (selecting_ && !need_scroll_freeze_) || ui.now < manual_until_;
        const bool was_settled = new_lines || settled_.has_value();
        auto run_at = [&](size_t i) {
            return std::prev(std::ranges::upper_bound(scrolls_, i, {}, &ScrollRun::first));
        };
        auto scroll_at = [&](size_t i) {
            return run_at(i)->scroll.value;
        };

        // Keep the line pinned at the anchor across layout rebuilds (toggling translation/romanization, fullscreen
        // size changes, resizing, or font updates) so springs shift cleanly into the new coordinate space.
        enum class PinKind : uint8_t {
            block,
            gap,
            pause_gap,
            pause_dots
        };
        PinKind pin_kind = PinKind::block;
        size_t pin_i = 0;
        float pin_val = 0, old_pos = 0;
        bool pin_after_gap = false;
        if (relayout) {
            const size_t old_idx = static_cast<size_t>(std::clamp((focus_ + 1) / 2, 0, static_cast<int>(layout_.size()) - 1));
            const float old_gap = last_target_.gap;
            const size_t old_gap_at = last_target_.gap_at;
            old_pos = was_manual ? manual_ : static_cast<float>(scroll_at(old_idx)) + (old_gap > 0 && old_idx >= old_gap_at ? old_gap : 0.f);
            const float old_dots_center = old_gap > 0 ? layout_[old_gap_at].y + std::round(layout_size_ * 1.45f) * 0.5f : 0.f;
            if (!was_manual && old_gap > 0 && old_idx == old_gap_at && std::abs(old_pos - old_dots_center) < old_gap) {
                pin_kind = PinKind::pause_dots;
                pin_i = old_gap_at;
                pin_val = old_pos - old_dots_center;
            } else if (old_gap > 0 && old_pos >= layout_[old_gap_at].y && old_pos < layout_[old_gap_at].y + old_gap) {
                pin_kind = PinKind::pause_gap;
                pin_i = old_gap_at;
                pin_val = (old_pos - layout_[old_gap_at].y) / old_gap;
            } else {
                pin_after_gap = old_gap > 0 && old_pos >= layout_[old_gap_at].y + old_gap;
                const float pos = pin_after_gap ? old_pos - old_gap : old_pos;
                const auto it = std::ranges::upper_bound(layout_, pos, {}, &Block::y);
                pin_i = it == layout_.begin() ? 0 : static_cast<size_t>(it - layout_.begin() - 1);
                const Block &ab = layout_[pin_i];
                if (pos <= ab.y + ab.h || pin_i + 1 >= layout_.size()) {
                    pin_kind = PinKind::block;
                    pin_val = ab.h > 0 ? std::clamp((pos - ab.y) / ab.h, 0.f, 1.f) : 0.f;
                } else {
                    pin_kind = PinKind::gap;
                    const float g = layout_[pin_i + 1].y - (ab.y + ab.h);
                    pin_val = g > 0 ? std::clamp((pos - ab.y - ab.h) / g, 0.f, 1.f) : 0.f;
                }
            }
        }
        if (rewrap) {
            layout_.resize(lines.size());
            wrapped_.clear();
            wrapped_.reserve(lines.size());
            for (auto &&[block, l] : std::views::zip(layout_, lines)) {
                p.wrap_into(wrapped_, l.text, main.size, text_w, main.features, true);
                block.main_end = static_cast<uint32_t>(wrapped_.size());
                if (!l.romanization.empty()) {
                    p.wrap_into(wrapped_, l.romanization, roma.size, text_w, roma.features, true);
                }
                block.roma_end = static_cast<uint32_t>(wrapped_.size());
                if (!l.translation.empty()) {
                    p.wrap_into(wrapped_, l.translation, sub.size, text_w, sub.features, true);
                }
                block.end = static_cast<uint32_t>(wrapped_.size());
            }
            layout_w_ = text_w, layout_size_ = main.size, layout_dirty_ = false;
        }
        if (reflow) {
            float y = 0;
            size_t start = 0;
            for (auto &block : layout_) {
                block.y = y;
                block.h = static_cast<float>(block.main_end - start) * main_lh + static_cast<float>(block.roma_end - block.main_end) * roma_lh * roma_k +
                          static_cast<float>(block.end - block.roma_end) * sub_lh * trans_k;
                y += block.h + gap;
                start = block.end;
            }
            layout_roma_k_ = roma_k, layout_trans_k_ = trans_k;
        }
        const auto &blocks = layout_;
        const float total = blocks.back().y + blocks.back().h;
        const Block &focused = blocks[static_cast<size_t>(dots_idx)];
        ScrollTarget target{focused.y + (has_dots ? dots_h : focused.h) / 2, has_dots ? room : 0.f, has_dots ? static_cast<size_t>(dots_idx) : 0};
        if (relayout) {
            const Block &nb = blocks[pin_i];
            float new_pos = pin_kind == PinKind::pause_dots  ? nb.y + dots_h * 0.5f + pin_val
                            : pin_kind == PinKind::pause_gap ? nb.y + pin_val * room
                            : pin_kind == PinKind::gap       ? nb.y + nb.h + pin_val * (blocks[pin_i + 1].y - nb.y - nb.h)
                                                             : nb.y + pin_val * nb.h;
            if (pin_after_gap) {
                new_pos += room;
            }
            const float delta = new_pos - old_pos;
            if (was_manual) {
                manual_ = new_pos;
            }
            const float gap_diff = last_target_.gap > 0 ? room - last_target_.gap : 0.f;
            for (auto &[first, spring, held] : scrolls_) {
                const float d = delta - (first >= last_target_.gap_at ? gap_diff : 0.f);
                spring.value += d;
                held += d;
            }
            settled_.reset();
        }
        auto settle = [&] {
            scrolls_.clear();
            scrolls_.push_back({0, {target.at(0)}, target.at(0)});
            if (target.gap_at > 0) {
                const float after = target.at(target.gap_at);
                scrolls_.push_back({target.gap_at, {after}, after});
            }
            settled_ = target;
            ripple_ = false;
        };
        constexpr int ripple_steps = 5;
        if (new_lines) {
            settle();
        } else if (focus != focus_) {
            // A seek moves the lines as one. On a normal advance only the next few lines have distinct delays.
            ripple_ = !selecting_ && focus > focus_ && focus - focus_ <= 2 && ui.now >= manual_until_;
            switched_ = ui.now;
            for (int step = has_dots ? 0 : 1; step <= (ripple_ ? ripple_steps : 0); ++step) {
                const size_t first = static_cast<size_t>(dots_idx + step);
                if (first >= blocks.size()) {
                    break;
                }
                auto it = run_at(first);
                if (it->first != first) {
                    scrolls_.insert(std::next(it), {first, it->scroll, it->held});
                }
            }
        }
        focus_ = focus;

        if (selecting_ && std::exchange(need_scroll_freeze_, false)) {
            if (ui.now >= manual_until_) {
                manual_ = scroll_at(static_cast<size_t>(dots_idx)) + target.gap;
            }
            ripple_ = false;
        }

        // The wheel browses freely for a few seconds, then the view glides back to the current line.
        if (ui.hovering(r) && ui.input().scroll_y != 0) {
            if (!selecting_ && ui.now >= manual_until_) {
                manual_ = scroll_at(static_cast<size_t>(dots_idx)) + target.gap;
            }
            manual_ = std::clamp(manual_ + ui.input().scroll_y * ui.scroll_speed(), 0.f, total + (has_dots ? room : 0.f));
            ui.input().scroll_y = 0;
            if (!selecting_) {
                manual_until_ = ui.now + 3;
            }
            ripple_ = false;
            ui.redraw();
        }
        const bool manual = selecting_ || ui.now < manual_until_;
        if (manual) {
            target.offset = std::clamp(manual_, 0.f, total + (has_dots ? room : 0.f));
            if (!selecting_) {
                ui.wake(manual_until_);
            }
        }
        last_target_ = target;
        // With a ripple each line below the current one sets off a little later, until then still heading where it
        // was; frames can be far apart, so the time before and after that moment is stepped separately.
        const double prev_frame = std::exchange(last_frame_, ui.now);
        const double last = was_settled ? ui.now : prev_frame;
        if (settled_ != target) {
            bool moving = false;
            const float response = (ripple_ ? 0.5f : 0.6f) * t.motion;
            for (auto &[i, spring, held] : scrolls_) {
                const float offset = target.at(i);
                if (t.motion == 0) {
                    spring = {offset}, held = offset;
                    continue;
                }
                if (manual) {
                    spring.advance(offset, static_cast<float>(ui.now - last), 0.18f * t.motion);
                    held = offset;
                } else {
                    const double at = switched_ + (ripple_ ? 0.028 * std::clamp(static_cast<int>(i) - dots_idx, 0, ripple_steps) * t.motion : 0);
                    if (at > last) {
                        spring.advance(held, static_cast<float>(std::min(ui.now, at) - last), response);
                    }
                    if (at < ui.now) {
                        spring.advance(offset, static_cast<float>(ui.now - std::max(last, at)), response);
                        held = offset;
                    }
                }
                if (std::abs(spring.value - held) < 0.25f && std::abs(spring.velocity) < 4) {
                    spring = {held};
                }
                if (spring.value != offset || spring.velocity != 0 || held != offset) {
                    moving = true;
                }
            }
            if (moving) {
                settled_.reset();
                ui.keep_animating();
            } else {
                settle();
            }
        }

        const bool has_t = playback_.has_translation();
        const bool has_r = playback_.has_romanization();
        const float time_gutter = centered < 0.5f ? 52.f : 0.f;
        const bool idle_hidden = fullscreen_ && chrome_ <= 0.01f;

        // Per-pixel GPU shader clip feathering dissolves lyrics smoothly across top and bottom edges without block popping;
        // selection mode narrows the feather band so edge lines remain readable while picking lines.
        const float sel_mode = ui.anim(ui.id("lyric-sel-mode"), selecting_ ? 1.f : 0.f, ui::pace::steady);
        const float fade_band = std::lerp(std::clamp(r.h * 0.16f, 24.f, 76.f), 20.f, sel_mode);
        ui.push_clip({r.x - 12, r.y, r.w + 24 + time_gutter, r.h}, fade_band, fade_band);
        ui.push_id(ui::sub_id(ui.id("lyrics"), layout_serial_));

        int shown = 0;
        // Bound the visible range even while the runs move independently.
        const auto [lo, hi] = std::ranges::minmax_element(scrolls_, {}, [](const ScrollRun &run) {
            return run.scroll.value;
        });
        const auto first = std::ranges::partition_point(blocks, [&](const Block &b) {
            return anchor + (b.y + b.h - lo->scroll.value) * zoom < 0;
        });
        for (size_t i = static_cast<size_t>(first - blocks.begin()); i < blocks.size(); ++i) {
            const Block &block = blocks[i];
            const double offset = scroll_at(i);
            float top = r.y + anchor + block.y - offset;
            if (static_cast<int>(i) == pause) {
                // The dots grow in, breathe, light up one by one over the pause and shrink away just before the line.
                // Anchor them to the actual opening between the preceding and upcoming lines so they never collide with text.
                const float prev_bottom = i > 0 ? r.y + anchor + blocks[i - 1].y + blocks[i - 1].h - scroll_at(i - 1) : top - gap - dots_h;
                const float open = i > 0 ? smooth01((top - prev_bottom - gap) / dots_h) : 1.f;
                const auto dt = static_cast<float>(now - pause_from), done = static_cast<float>((now - pause_from) / (pause_to - pause_from));
                const float show = std::min(smooth01(dt / 0.4f), smooth01(static_cast<float>(pause_to - now) / 0.45f)) * open * stage_k;
                if (show > 0.001f) {
                    const float d = std::round(main.size * 0.5f), step = d * 1.75f, w = d + 2 * step;
                    const float cy = i > 0 ? (prev_bottom + top) * 0.5f : top - gap - dots_h / 2;
                    const float s = (0.6f + 0.4f * show) * (1 + (t.motion > 0 ? 0.06f : 0) * std::sin(dt * std::numbers::pi_v<float> * 1.25f));
                    const float x0 = r.x + (r.w - w) / 2 * centered + d / 2;
                    for (int dot = 0; dot < 3; ++dot) {
                        const float fill = smooth01(done * 3 - static_cast<float>(dot)), size = d * s;
                        const float cx = x0 + (static_cast<float>(dot) * step) * s + (1 - s) * (w / 2 - d / 2) * centered;
                        p.rect({cx - size / 2, cy - size / 2, size, size}, t.text.with_alpha((0.3f + 0.65f * fill) * show), size / 2);
                    }
                }
            }
            const float vis_top = r.y + anchor + (block.y - offset) * zoom;
            const float vis_h = block.h * zoom;
            if (anchor + (block.y - hi->scroll.value) * zoom > r.h) {
                break;
            }
            if (vis_top + vis_h < r.y || vis_top > r.bottom()) {
                continue;
            }
            // Stagger lyric lines outward from the active line during the stage entrance/exit.
            const auto distance = static_cast<float>(std::abs(static_cast<int>(i) - (focus + 1) / 2));
            const float stage_in = stage_k >= 0.999f ? 1.f : smooth01((stage_k - std::min(distance * 0.055f, 0.32f)) / 0.68f);
            if (stage_in <= 0.005f) {
                continue;
            }
            // When the lyrics arrive, the lines come in one after another.
            const float in = ui.cascade(playback_.lyrics_since(), shown++, 420) * stage_in;
            top += (1 - in) * 14 + (1 - stage_in) * 6;
            if (zoom != 1) {
                top = r.y + anchor + (top + block.h / 2 - r.y - anchor) * zoom - block.h / 2;
            }
            const ui::Id id = ui.id(static_cast<uint64_t>(i));
            const Rect hit{r.x - 12, top - gap / 2, r.w + 24 + time_gutter, block.h + gap};
            const auto it = (idle_hidden || stage_k < 0.7f) ? ui::Interaction{} : ui.interact(id, hit);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const float hot = ui.anim(id, it.hovered ? 1 : 0, 150);
            const bool picked = selecting_ && std::ranges::binary_search(selected_, i);
            const float picked_k = ui.anim_zero(ui::sub_id(id, 3), picked ? 1.f : 0.f, ui::pace::quick);
            const bool sung = !selecting_ && static_cast<int>(i) == current && pause < 0;
            const float on = ui.anim(ui::sub_id(id, 1), sung ? 1 : 0, 420, ease::standard);
            // The current line stands a little larger than the rest.
            const float scale = ui.spring(ui::sub_id(id, 2), selecting_ || sung ? 1 : 0.94f, 480);
            // Lines fade with their distance from the current one; immersive fullscreen narrows the light onto it.
            const float base = std::max(0.2f - 0.06f * fs_k_, 0.5f - 0.1f * fs_k_ - 0.06f * (distance - 1));
            const float normal_a = base + (1 - base) * on;
            const float select_a = std::lerp(0.46f + 0.24f * hot, 1.f, picked_k);
            const float alpha = std::lerp(normal_a, select_a, sel_mode) * in;
            // A word-timed current line lights up as it is sung, and each word rises a little as it starts.
            const LyricLine &l = lines[i];
            const bool wipe = on > 0.01f && !l.words.empty();
            const ui::Color unsung = t.text.with_alpha((base + (1 - base) * 0.25f * on) * in);
            if (sel_mode > 0.01f) {
                if (const float fill_k = std::max(picked_k * (1.35f + 0.35f * hot), hot); fill_k > 0.01f) {
                    // Join contiguous selected lyric lines seamlessly without pinched inner corners or seam hairlines.
                    const bool prev_touch = picked && i > 0 && std::ranges::binary_search(selected_, i - 1) &&
                                            std::abs((block.y - offset) - (blocks[i - 1].y + blocks[i - 1].h + gap - scroll_at(i - 1))) < 1.f;
                    const bool next_touch = picked && i + 1 < blocks.size() && std::ranges::binary_search(selected_, i + 1) &&
                                            std::abs((blocks[i + 1].y - scroll_at(i + 1)) - (block.y + block.h + gap - offset)) < 1.f;
                    const float sc = p.scale();
                    const auto snap = [sc](float v) {
                        return std::round(v * sc) / sc;
                    };
                    const float y0 = snap(hit.y + (prev_touch ? 0.f : 2.f));
                    const float y1 = snap(hit.bottom() - (next_touch ? 0.f : 2.f));
                    const float r_top = prev_touch ? 0.f : t.radius_s();
                    const float r_bot = next_touch ? 0.f : t.radius_s();
                    p.rect({hit.x, y0, hit.w, std::max(0.f, y1 - y0)}, t.fill(fill_k * sel_mode), {r_top, r_top, r_bot, r_bot});
                }
                const float indicator_x = hit.right() - 28;
                const float indicator_y = top + (main_lh - 16) / 2;
                if (picked_k > 0.01f) {
                    p.icon("check", {indicator_x, indicator_y, 16, 16}, t.accent.with_alpha(picked_k * sel_mode * in));
                }
                if (picked_k < 0.99f && hot > 0.01f) {
                    p.rect({indicator_x + 1, indicator_y + 1, 14, 14}, {}, 4, t.text.with_alpha(0.32f * hot * (1.f - picked_k) * sel_mode * in), 1.2f);
                }
            }
            if (sel_mode < 0.99f && hot > 0.01f) {
                const float norm_hot = hot * (1.f - sel_mode);
                p.rect(hit, t.fill(norm_hot), t.radius_s());
                if (time_gutter > 0) {
                    ui.label({hit.right() - 52, top + (main_lh - 18) / 2, 40, 18}, mmss(std::max(0.0, l.time - playback_.lyric_offset_seconds())),
                             t.style(type::micro, t.faint().with_alpha(norm_hot * (1 - centered)), text::tabular_nums), Align::right);
                }
            }
            const float blk_zoom = scale * zoom, py = top + block.h / 2;
            p.set_zoom(blk_zoom, r.x + text_w / 2 * centered, py);
            const text::Shaped *shaped_main = (on > 0 && t.motion > 0 && lyric_moving(l, now)) ? &p.shape(l.text, main) : nullptr;
            float y = top;
            auto row = [&](std::string_view s, const TextStyle &style, float lh, ui::Color color, bool wiped, float dy = 0.f) {
                const float x = centered == 0 ? r.x : r.x + (text_w - std::min(p.measure(s, style), text_w)) / 2 * centered;
                lyric_lifts_.clear();
                if (wiped) {
                    p.set_wipe(x + lyric_sung_x(p, l, s, style.size, soft, now, style.features), soft, unsung);
                }
                if (&style == &main && shaped_main) {
                    fill_lyric_wave(lyric_lifts_, *shaped_main, l, s, style.size, now, on);
                }
                p.set_lifts(lyric_lifts_);
                p.text(x, y + dy + lh * 0.72f, s, {.size = style.size, .color = color, .features = style.features}, text_w);
                p.set_lifts({});
                p.clear_wipe();
                y += lh;
            };
            auto aux_rows = [&](size_t from, size_t to, const TextStyle &style, float lh, float weight, float k, float pad) {
                if (from == to) {
                    return;
                }
                const float slot = static_cast<float>(to - from) * lh * k;
                const float sec_y = y;
                const float fade = smooth01((k - 0.18f) / 0.82f);
                if (fade > 0.005f) {
                    const bool clip = k < 0.999f;
                    if (clip) {
                        const float cy0 = py + (sec_y - 4.f - py) * blk_zoom;
                        const float cy1 = py + (sec_y + slot + pad - py) * blk_zoom;
                        p.push_clip({r.x - 12, cy0, r.w + 24 + time_gutter, std::max(0.f, cy1 - cy0)});
                    }
                    const float dy = -(1.f - fade) * 5.f;
                    const ui::Color color = t.text.with_alpha(alpha * weight * fade);
                    for (size_t k_i = from; k_i < to; ++k_i) {
                        row(wrapped_[k_i], style, lh, color, false, dy);
                    }
                    if (clip) {
                        p.pop_clip();
                    }
                }
                y = sec_y + slot;
            };
            const size_t start = i ? blocks[i - 1].end : 0;
            for (size_t j = start; j < block.main_end; ++j) {
                row(wrapped_[j], main, main_lh, t.text.with_alpha(alpha), wipe);
            }
            const float roma_pad = (block.end > block.roma_end && trans_k > 0.01f) ? 0.f : gap - 4.f;
            aux_rows(block.main_end, block.roma_end, roma, roma_lh, std::lerp(0.58f, 0.68f, on), roma_k, roma_pad);
            aux_rows(block.roma_end, block.end, sub, sub_lh, std::lerp(0.72f, 0.84f, on), trans_k, gap - 4.f);
            p.set_zoom(1);
            if (it.clicked && !cancel_sel) {
                if (selecting_) {
                    auto pos = std::ranges::lower_bound(selected_, i);
                    if (pos != selected_.end() && *pos == i) {
                        selected_.erase(pos);
                        ++selection_revision_;
                    } else if (selected_.size() >= selected_.capacity()) {
                        ui.toast(lyren::trf("Select up to {} lines", selected_.capacity()), "image");
                    } else {
                        selected_.insert(pos, i);
                        ++selection_revision_;
                    }
                } else {
                    // A preview clip ends long before the song does; a line beyond it must not end the song.
                    const double seek_to = std::max(0.0, l.time - playback_.lyric_offset_seconds());
                    const auto clock = playback_.timeline();
                    if (clock.file_duration() <= 0 || seek_to < clock.to_song(clock.file_duration())) {
                        playback_.seek(seek_to);
                    }
                    manual_until_ = 0;
                }
            } else if (it.right_clicked && !cancel_sel) {
                std::vector<ui::MenuItem> items;
                auto add = [&](std::string_view icon, std::string_view label, std::move_only_function<void()> action) {
                    items.push_back({std::string(icon), std::string(lyren::tr(label)), std::move(action)});
                };
                std::string text = l.text;
                std::string trans = l.translation;
                add("copy", "Copy line", [&ui, text] {
                    ui.copy = text;
                    ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
                });
                if (!trans.empty()) {
                    add("languages", "Copy line with translation", [&ui, both = text + "\n" + trans] {
                        ui.copy = both;
                        ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
                    });
                }
                items.push_back({});
                add("file-text", "Copy all lyrics", [this, &ui] {
                    ui.copy = format_lyrics_text(playback_.lyrics(), aux_);
                    ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
                });
                add("captions", "Copy LRC", [this, &ui] {
                    ui.copy = format_lrc(playback_.lyrics(), aux_);
                    ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
                });
                if (selecting_) {
                    if (!selected_.empty()) {
                        items.push_back({});
                        add("image", "Create card", [this, &ui, serial] {
                            if (serial == playback_.lyrics_serial()) {
                                show_lyric_card(ui);
                            }
                        });
                    }
                } else {
                    items.push_back({});
                    add("image", "Share lyric card", [this, i, serial] {
                        start_selection(static_cast<int>(i), serial);
                    });
                }
                const Track *track = playback_.current();
                const bool can_comment = track && provider(*track).capabilities.comments[0] && provider(*track).capabilities.comment_post;
                const bool can_post = track && provider(*track).capabilities.post_write;
                if (can_comment || can_post) {
                    items.push_back({});
                    const Track song = *track;
                    const std::string quoted = "\"" + text + "\"";
                    if (can_comment) {
                        add("message-square", "Quote in comment", [this, song, quoted] {
                            shell_.open_comments(song.source, Subject::song, song.id, song.title + " · " + song.artist, song.cover, true);
                            if (env_.signed_in(song.source, song.instance)) {
                                auto draft = comments_.thread().draft;
                                draft->expanded = true;
                                draft->focus = true;
                                draft->insert = quoted;
                            }
                        });
                    }
                    if (can_post) {
                        add("square-pen", "Quote in post", [this, &ui, song, quoted] {
                            shell_.feed.compose(ui, song.source, song, {}, quoted);
                        });
                    }
                }
                if (has_t || has_r) {
                    items.push_back({});
                    if (has_t) {
                        const bool on = wants_translation(aux_);
                        items.push_back({.label = std::string(lyren::tr("Translation")),
                                         .action =
                                             [this, on] {
                                                 const bool r_on = wants_romanization(aux_);
                                                 set_aux(!on && r_on ? LyricAux::both : !on ? LyricAux::translation : r_on ? LyricAux::romanization : LyricAux::none);
                                             },
                                         .checked = on});
                    }
                    if (has_r) {
                        const bool on = wants_romanization(aux_);
                        items.push_back({.label = std::string(lyren::tr("Romanization")),
                                         .action =
                                             [this, on] {
                                                 const bool t_on = wants_translation(aux_);
                                                 set_aux(t_on && !on ? LyricAux::both : !on ? LyricAux::romanization : t_on ? LyricAux::translation : LyricAux::none);
                                             },
                                         .checked = on});
                    }
                }
                if (track) {
                    items.push_back({});
                    add("clock", "Lyric timing -0.5s", [this, &ui] {
                        playback_.adjust_lyric_offset(-500);
                        ui.replace_toast("lyric-offset", lyren::trf("Lyric timing {:+.1f}s", playback_.lyric_offset_seconds()), "clock");
                    });
                    add("clock", "Lyric timing +0.5s", [this, &ui] {
                        playback_.adjust_lyric_offset(500);
                        ui.replace_toast("lyric-offset", lyren::trf("Lyric timing {:+.1f}s", playback_.lyric_offset_seconds()), "clock");
                    });
                    if (playback_.lyric_offset_ms() != 0) {
                        add("rotate-ccw", "Reset lyric timing", [this, &ui] {
                            playback_.reset_lyric_offset();
                            ui.replace_toast("lyric-offset", std::string(lyren::tr("Lyric timing reset")), "clock");
                        });
                    }
                    items.push_back({});
                    const Track song = *track;
                    add("captions", "Switch lyrics", [this, &ui, song] {
                        shell_.dialogs.lyric_candidates(ui, song);
                    });
                    if (playback_.has_custom_lyric_candidate()) {
                        add("rotate-ccw", "Reset lyrics", [this, &ui] {
                            playback_.reset_lyric_candidate();
                            ui.toast(std::string(lyren::tr("Lyrics reset")), "captions");
                        });
                    }
                }
                ui.open_menu(it.px, it.py, std::move(items));
            }
        }
        ui.pop_id();
        ui.pop_clip();
        if (cancel_sel) {
            cancel_selection();
        }

        // A wipe or the dots move with the music; otherwise nothing changes before the next line.
        if (!playback_.playing() || selecting_) {
            return;
        }
        if (pause >= 0 || (current >= 0 && lyric_moving(lines[static_cast<size_t>(current)], now))) {
            ui.keep_animating();
        } else if (const auto next = static_cast<size_t>(current + 1); next < lines.size()) {
            ui.wake(ui.now + playback_.wall_seconds(lines[next].time - lyric_lead - now));
        }
    }

    void Stage::show_audio_info(ui::Ui &ui) {
        ui.open_modal(440, 438, [this](ui::Ui &u, Rect r) {
            auto &p = u.painter();
            const auto &t = u.theme();
            const Track *track = playback_.current();
            const std::string sub = track ? track->title + " · " + track->artist : std::string(lyren::tr("Nothing playing"));
            dialog_title(u, r, lyren::tr("Audio info"), sub);
            p.rect({r.x, r.y + 58, r.w, 1}, t.line(0.8f));

            const auto &player = playback_.player();
            const auto &spec = playback_.stream_spec();
            const auto fmt = player.format();
            const bool can_switch_quality = shell_.can_switch_quality(track) && !playback_.level().empty();
            std::string quality = playback_.level().empty() ? "—" : std::string(quality_name(playback_.level()));
            if (playback_.trial()) {
                quality += std::format(" ({})", lyren::tr("Preview"));
            }
            const std::string_view raw_codec = !player.codec().empty() ? player.codec() : std::string_view(spec.format);
            std::string codec = raw_codec.empty() ? "—" : ascii_upper(raw_codec);
            if (spec.bit_depth > 0) {
                codec = raw_codec.empty() ? std::format("{}-bit", spec.bit_depth) : std::format("{} {}-bit", codec, spec.bit_depth);
            }
            const int kbps = player.bitrate_kbps() > 0 ? player.bitrate_kbps() : spec.bitrate;
            const std::string bitrate = kbps > 0 ? std::format("{} kbps", kbps) : "—";
            std::string sample_rate = "—";
            const uint32_t rate_hz = fmt.rate > 0 ? fmt.rate : static_cast<uint32_t>(std::max(0, spec.sample_rate));
            if (rate_hz > 0) {
                const uint32_t gr = playback_.graph_rate();
                const uint32_t ch = fmt.channels > 0 ? fmt.channels : 2;
                if (fmt.rate > 0 && gr > 0 && gr != fmt.rate) {
                    sample_rate = std::format("{:.1f} -> {:.1f} kHz, {} ch", fmt.rate / 1000.0, gr / 1000.0, ch);
                } else if (fmt.rate > 0 && gr > 0 && gr == fmt.rate && (env_.config.playback.rate_passthrough || env_.config.playback.exclusive)) {
                    sample_rate = std::format("{:.1f} kHz, {} ch ({})", fmt.rate / 1000.0, ch, lyren::tr("Direct"));
                } else {
                    sample_rate = std::format("{:.1f} kHz, {} ch", rate_hz / 1000.0, ch);
                }
            }
            std::string_view output_mode = "—";
            if (const auto st = player.state(); st == audio::Player::State::playing || st == audio::Player::State::paused) {
                switch (playback_.exclusive_state()) {
                    case audio::ExclusiveState::off:
                        output_mode = lyren::tr("Shared");
                        break;
                    case audio::ExclusiveState::standby:
                        output_mode = lyren::tr("Exclusive (released)");
                        break;
                    case audio::ExclusiveState::active:
                        output_mode = lyren::tr("Exclusive");
                        break;
                    case audio::ExclusiveState::fallback:
                        output_mode = lyren::tr("Shared (device busy)");
                        break;
                }
            }
            const double lat = playback_.latency_ms();
            const std::string latency = lat >= 0 ? std::format("{:.1f} ms", lat) : "—";
            std::string loudness = "—";
            if (playback_.track_gain() != 0 || playback_.track_peak() > 0) {
                loudness = std::format("{:+.2f} dB", playback_.track_gain());
                if (playback_.track_peak() > 0) {
                    loudness += std::format(", peak {:.3f}", playback_.track_peak());
                }
                const float applied_db = playback_.applied_gain() > 0 ? 20.f * std::log10(playback_.applied_gain()) : 0.f;
                if (!env_.config.playback.normalize) {
                    loudness += ", ";
                    loudness += lyren::tr("Off");
                } else if (std::abs(applied_db - playback_.track_gain()) > 0.05f) {
                    loudness += std::format(" ({:+.2f} dB)", applied_db);
                }
            }
            std::string cache = "—";
            if (const audio::Spool *spool = player.spool()) {
                const auto [done, total] = spool->progress();
                const bool complete = total > 0 && done >= total;
                if (spool->cache_hit()) {
                    cache = std::string(lyren::tr("Cache hit"));
                } else if (complete && spool->cacheable()) {
                    cache = std::string(lyren::tr("Cached"));
                } else if (complete) {
                    cache = std::string(lyren::tr("Buffered"));
                } else if (total > 0) {
                    cache = lyren::trf("Streaming ({}%)", static_cast<int>(done * 100 / total));
                } else {
                    cache = std::string(lyren::tr("Streaming"));
                }
                if (total > 0) {
                    cache += std::format(" ({})", std::string_view(format_bytes(total)));
                } else if (done > 0) {
                    cache += std::format(" ({})", std::string_view(format_bytes(done)));
                }
            }

            std::string audio_source = "—";
            if (const auto &fb = playback_.fallback_source()) {
                const auto *entry = env_.providers.entry(fb->source, fb->instance);
                const std::string_view name = entry ? lyren::tr(entry->name) : lyren::tr(platform(fb->source).name);
                audio_source = lyren::trf("{} (fallback)", name);
            } else if (track) {
                const auto *entry = env_.providers.entry(track->source, track->instance);
                audio_source = std::string(entry ? lyren::tr(entry->name) : lyren::tr(platform(track->source).name));
            }

            const std::array<std::pair<std::string_view, std::string_view>, 9> rows{{
                {lyren::tr("Audio source"), audio_source},
                {lyren::tr("Audio quality"), quality},
                {lyren::tr("Codec"), codec},
                {lyren::tr("Bitrate"), bitrate},
                {lyren::tr("Sample rate"), sample_rate},
                {lyren::tr("Output mode"), output_mode},
                {lyren::tr("Output latency"), latency},
                {lyren::tr("Loudness"), loudness},
                {lyren::tr("Cache"), cache},
            }};
            constexpr float row_h = 36, top = 66;
            u.resize_modal(std::min(440.f, u.width - 40), top + static_cast<float>(rows.size()) * row_h + 48);
            const auto key_st = t.style(type::label, t.text_dim);
            const auto val_st = t.style(type::label, t.text, text::medium | text::tabular_nums);
            const auto empty_st = t.style(type::label, t.faint());
            float y = r.y + top;
            for (size_t i = 0; i < rows.size(); ++i) {
                const float kw = std::min(r.w * 0.44f, std::ceil(p.measure(rows[i].first, key_st)) + 8);
                u.label({r.x, y, kw, row_h}, rows[i].first, key_st);
                if (i == 1 && can_switch_quality) {
                    const float max_vw = std::max(0.f, r.w - kw - 8.f);
                    const float tw = std::min(std::ceil(p.measure(rows[i].second, val_st)), std::max(0.f, max_vw - 30.f));
                    const float bw = std::min(max_vw, tw + 30.f);
                    const Rect btn{r.right() - bw, y + 4.f, bw, row_h - 8.f};
                    const ui::Id qid = u.id("audio-info-quality");
                    const auto it = u.interact(qid, btn);
                    if (it.hovered) {
                        u.cursor = wl::Cursor::pointer;
                    }
                    const auto [hot, down] = u.feel(qid, it, ui::pace::quick);
                    const Rect box = btn.inset(down * 0.8f);
                    if (hot > 0.005f) {
                        p.rect(box, t.fill((1.15f + 0.55f * down) * hot), t.round(box.h));
                    }
                    u.label({box.x + 8.f, box.y, std::max(0.f, box.w - 28.f), box.h}, rows[i].second, val_st, Align::right);
                    p.icon("chevron-down", {box.right() - 18.f, box.y + (box.h - 12.f) / 2.f, 12.f, 12.f}, t.text_dim.mix(t.text, hot));
                    if (it.clicked) {
                        shell_.open_quality_menu(u, btn.x, btn.bottom() + 6.f);
                    }
                } else {
                    u.label({r.x + kw + 8, y, std::max(0.f, r.w - kw - 8), row_h}, rows[i].second, rows[i].second == "—" ? empty_st : val_st, Align::right);
                }
                if (i + 1 < rows.size()) {
                    p.rect({r.x, y + row_h - 1, r.w, 1}, t.line(0.5f));
                }
                y += row_h;
            }
        });
    }

} // namespace lyren
