#include "app/view/pages.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <inplace_vector>
#include <numbers>
#include <ranges>

#include "app/view/pages_internal.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using namespace pages_detail;

    namespace {
        // Shared borderless tonal Bento card surface using Theme::card_bg — zero box outlines or drop shadows.
        void draw_bento_surface(ui::Painter &p, const ui::Theme &t, Rect card, float radius, float hot) {
            p.rect(card, t.card_bg(hot), radius);
        }

        // Tactile pressed vinyl disc with fine concentric grooves, opposing lacquer specular arcs, and center label.
        // No outer fuzzy drop shadow: crisp rim separation reads sharply on both dark and light tonal cards.
        void draw_vinyl_disc(ui::Painter &p, const ui::Theme &t, float cx, float cy, float d, ui::Color label_col, float spin = 0.f) {
            const float r = d * 0.5f;
            const Rect disc{cx - r, cy - r, d, d};
            const ui::Color rim = t.dark ? white.with_alpha(0.22f) : ui::Color{0.16f, 0.15f, 0.14f, 0.85f};
            p.rect(disc, ink, r, rim, 1.f);
            for (const float k : {0.13f, 0.23f, 0.33f}) {
                const Rect g = disc.inset(d * k);
                p.rect(g, {}, g.w * 0.5f, white.with_alpha(t.dark ? 0.095f : 0.085f), 1.f);
            }
            const float sheen_r = r * 0.72f, sheen_th = std::max(3.f, r * 0.28f);
            const Rect sheen{cx - sheen_r, cy - sheen_r, sheen_r * 2.f, sheen_r * 2.f};
            p.arc(sheen, sheen_th, 0.55f + spin, 0.72f, white.with_alpha(t.dark ? 0.095f : 0.075f));
            p.arc(sheen, sheen_th, 3.69f + spin, 0.72f, white.with_alpha(t.dark ? 0.065f : 0.050f));
            const float lbl_d = std::max(14.f, d * 0.34f);
            p.rect({cx - lbl_d * 0.5f, cy - lbl_d * 0.5f, lbl_d, lbl_d}, label_col, lbl_d * 0.5f, white.with_alpha(0.18f), 1.f);
            const float hole_d = std::max(4.f, d * 0.085f);
            p.rect({cx - hole_d * 0.5f, cy - hole_d * 0.5f, hole_d, hole_d}, t.elevated.mix(ink, 0.25f), hole_d * 0.5f);
        }

        void draw_waveform_bars(ui::Painter &p, Rect area, std::span<const float> heights, float bar_w, float gap, ui::Color color) {
            if (heights.empty()) {
                return;
            }
            const float total_w = static_cast<float>(heights.size()) * bar_w + static_cast<float>(heights.size() - 1) * gap;
            const float x0 = area.x + (area.w - total_w) * 0.5f;
            const float cy = area.y + area.h * 0.5f;
            for (size_t i = 0; i < heights.size(); ++i) {
                const float h = std::max(bar_w, area.h * heights[i]);
                p.rect({x0 + static_cast<float>(i) * (bar_w + gap), cy - h * 0.5f, bar_w, h}, color, bar_w * 0.5f);
            }
        }

        // Minimalist turntable tonearm pivoted above the upper-right of the vinyl disc.
        void draw_tonearm(ui::Painter &p, const ui::Theme &t, float vx, float vy, float vr, float engaged) {
            const float px = vx + vr * 0.88f, py = vy - vr * 0.70f;
            const float arm_len = vr * 1.18f;
            const float angle = 0.18f + 0.18f * engaged;
            const float sa = std::sin(angle), ca = std::cos(angle);
            const ui::Color metal = t.dark ? ui::Color{0.82f, 0.80f, 0.78f, 0.88f} : ui::Color{0.72f, 0.69f, 0.65f, 0.96f};
            const ui::Color head = t.dark ? ui::Color{0.92f, 0.90f, 0.88f, 0.94f} : ui::Color{0.58f, 0.54f, 0.50f, 0.98f};
            const ui::Color pivot_outer = t.dark ? ui::Color{0.68f, 0.66f, 0.64f, 0.92f} : ui::Color{0.64f, 0.60f, 0.56f, 0.95f};
            const ui::Color pivot_inner = t.dark ? ink : ui::Color{0.28f, 0.25f, 0.23f, 0.92f};
            const float ax = px - sa * arm_len * 0.5f, ay = py + ca * arm_len * 0.5f;
            p.rect({ax - 1.35f, ay - arm_len * 0.5f, 2.7f, arm_len}, metal, 1.35f, {}, 0, angle);
            const float tx = px - sa * arm_len, ty = py + ca * arm_len;
            p.rect({tx - 2.9f, ty - 4.8f, 5.8f, 9.6f}, head, 1.8f, white.with_alpha(0.24f), 0.75f, angle + 0.18f);
            p.rect({px - 6.f, py - 6.f, 12.f, 12.f}, pivot_outer, 6.f, white.with_alpha(0.22f), 1.f);
            p.rect({px - 2.6f, py - 2.6f, 5.2f, 5.2f}, pivot_inner, 2.6f);
        }

        // Circular Play/Pause button for Bento cards (solid accent for featured Daily mix, crisp outline for secondary cards).
        void draw_hero_play_button(ui::Ui &ui, ui::Id id, Rect r, const ui::Interaction &it, bool playing, bool loading, bool solid_accent, float icon_size) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const auto [bhot, bdown] = ui.feel(id, it);
            const Rect disc = r.inset(-1.2f * bhot + 1.8f * bdown);
            const float lit = solid_accent ? 1.f : std::max(bhot, playing ? 1.f : 0.f);
            if (solid_accent) {
                p.rect(disc, t.accent.mix(white, 0.08f * bhot), disc.w * 0.5f);
            } else {
                const ui::Color rest_bg = t.control_bg();
                const ui::Color rest_edge = t.surface_edge(t.dark ? 2.6f : 2.8f);
                p.rect(disc, rest_bg.mix(t.accent, lit), disc.w * 0.5f, rest_edge.with_alpha(1.f - lit), 1.f);
            }
            const ui::Color fg = (t.dark ? t.text.with_alpha(0.85f) : t.text.with_alpha(0.78f)).mix(t.on_accent(), lit);
            if (loading) {
                const float sp = std::round(icon_size * 0.95f);
                ui.spinner(ui::center(disc, sp, sp), fg, 2.f);
            } else {
                const float morph = ui.anim(ui::sub_id(id, 1), playing ? 1.f : 0.f, 220, ease::emphasized);
                const float cx = disc.x + disc.w * 0.5f, cy = disc.y + disc.h * 0.5f;
                if (morph < 0.99f) {
                    Fade fade(p, 1.f - morph);
                    p.set_zoom((icon_size - 4.f * morph) / icon_size, cx, cy);
                    p.icon("play-fill", ui::center(disc, icon_size, icon_size), fg);
                    p.set_zoom(1);
                }
                if (morph > 0.01f) {
                    Fade fade(p, morph);
                    p.set_zoom((icon_size - 4.f + 4.f * morph) / icon_size, cx, cy);
                    p.icon("pause-fill", ui::center(disc, icon_size, icon_size), fg);
                    p.set_zoom(1);
                }
            }
            if (it.hovered && !it.held) {
                ui.tooltip(id, disc, lyren::tr(playing ? "Pause" : "Play"));
            }
        }
    } // namespace

    bool Pages::is_hero_active(Page page) const {
        const auto &key = browser_.active_key();
        if (page == Page::fm) {
            return playback_.radio(key);
        }
        if (page != Page::daily && page != Page::radar) {
            return false;
        }
        const auto *list = browser_.peek_built_in(page, key);
        const auto &q = playback_.queue();
        return list && !list->tracks.empty() && !playback_.radio() && playback_.current() != nullptr && q.size() == list->tracks.size() && same(q.front(), list->tracks.front()) &&
               same(q.back(), list->tracks.back());
    }

    bool Pages::is_hero_loading(Page page) const {
        return rec_.hero_loading && rec_.hero_loading->page == page && rec_.hero_loading->source == browser_.active_key();
    }

    void Pages::resolve_hero_play() {
        if (!rec_.hero_loading) {
            return;
        }
        const auto pending = *rec_.hero_loading;
        if (pending.source != browser_.active_key() || pending.queue_version != playback_.queue_version() || pending.account_gen != library_.shelf(pending.source).account_gen) {
            rec_.hero_loading.reset();
            return;
        }
        if (pending.page == Page::fm) {
            auto &lib = library_.shelf(pending.source);
            if (lib.radio_loading) {
                return;
            }
            rec_.hero_loading.reset();
            if (!lib.radio.empty()) {
                lib.radio_pending = false;
                lib.radio_pos = std::clamp(lib.radio_pos, 0, static_cast<int>(lib.radio.size()) - 1);
                playback_.play_radio(pending.source, lib.radio, lib.radio_pos);
            } else if (!lib.radio_error.empty()) {
                env_.notify(lyren::trf("Playback failed: {}", lyren::tr(lib.radio_error)), "triangle-alert", true);
            }
            return;
        }
        const auto *list = browser_.peek_built_in(pending.page, pending.source);
        if (!list || list->busy()) {
            return;
        }
        rec_.hero_loading.reset();
        if (!list->tracks.empty()) {
            playback_.play_all(list->tracks, false);
        } else if (!list->error.empty()) {
            env_.notify(lyren::trf("Playback failed: {}", lyren::tr(list->error)), "triangle-alert", true);
        }
    }

    void Pages::play_hero(Page page) {
        const SourceKey key = browser_.active_key();
        if ((page == Page::daily || page == Page::fm) && !signed_in()) {
            browser_.open(page);
            return;
        }
        if (is_hero_active(page)) {
            playback_.toggle();
            return;
        }
        auto &lib = shelf();
        if (page == Page::fm) {
            if (!lib.radio.empty()) {
                lib.radio_pending = false;
                lib.radio_pos = std::clamp(lib.radio_pos, 0, static_cast<int>(lib.radio.size()) - 1);
                playback_.play_radio(key, lib.radio, lib.radio_pos);
                return;
            }
            const uint64_t gen = ++rec_.hero_play_gen;
            rec_.hero_loading = HeroPending{key, Page::fm, playback_.queue_version(), lib.account_gen};
            env_.redraw();
            if (!lib.radio_loading) {
                spawn([](Pages *self, std::weak_ptr<LoopGate> gate, SourceKey sk, uint64_t gen) -> Task<void> {
                    co_await self->library_.load_radio(sk);
                    if (!gate.expired() && gen == self->rec_.hero_play_gen) {
                        self->resolve_hero_play();
                    }
                }(this, cache_gate_, key, gen));
            }
            return;
        }
        if (page != Page::daily && page != Page::radar) {
            browser_.open(page);
            return;
        }
        if (const auto *existing = browser_.peek_built_in(page, key); existing && !existing->tracks.empty()) {
            playback_.play_all(existing->tracks, false);
            return;
        }
        auto list = browser_.built_in(page, key, true);
        if (!list) {
            return;
        }
        const uint64_t gen = ++rec_.hero_play_gen;
        rec_.hero_loading = HeroPending{key, page, playback_.queue_version(), lib.account_gen};
        env_.redraw();
        if (!list->busy()) {
            spawn([](Pages *self, std::weak_ptr<LoopGate> gate, std::shared_ptr<Browser::TrackList> list, Page page, SourceKey sk, uint64_t gen) -> Task<void> {
                co_await self->browser_.load_list(std::move(list), page, {.source = sk.source, .instance = sk.instance}, false, false);
                if (!gate.expired() && gen == self->rec_.hero_play_gen) {
                    self->resolve_hero_play();
                }
            }(this, cache_gate_, std::move(list), page, key, gen));
        }
    }

    std::string_view Pages::daily_artists_preview(const Browser::TrackList *daily) {
        if (!daily || daily->tracks.empty()) {
            return {};
        }
        if (daily == rec_.daily_preview_ptr && daily->tracks.size() == rec_.daily_preview_n && daily->tracks.front().id == rec_.daily_preview_first) {
            return rec_.daily_preview;
        }
        rec_.daily_preview_ptr = daily;
        rec_.daily_preview_n = daily->tracks.size();
        rec_.daily_preview_first = daily->tracks.front().id;
        rec_.daily_preview.clear();
        std::inplace_vector<std::string_view, 3> names;
        for (const auto &track : daily->tracks) {
            if (track.artist.empty()) {
                continue;
            }
            const std::string_view primary =
                track.artists.empty() || track.artists.front().name.empty() ? std::string_view(track.artist) : std::string_view(track.artists.front().name);
            if (!primary.empty() && !std::ranges::contains(names, primary)) {
                names.push_back(primary);
                if (names.size() == names.capacity()) {
                    break;
                }
            }
        }
        for (size_t i = 0; i < names.size(); ++i) {
            if (i > 0) {
                rec_.daily_preview += " / ";
            }
            rec_.daily_preview += names[i];
        }
        return rec_.daily_preview;
    }

    // Rotated album sleeve without a drop shadow; keeps the opaque tonal sleeve underneath while art loads or fades in.
    void Pages::draw_bento_sleeve(ui::Ui &ui, std::pair<float, float> center, float size, float angle, std::string_view url, ui::Color top_c, ui::Color bot_c, bool ring) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect sr{center.first - size * 0.5f, center.second - size * 0.5f, size, size};
        const float rad = std::min(ring ? t.radius : t.radius_s(), size * 0.10f);
        const Images::Entry *img = nullptr;
        float shown = 0.f;
        if (!url.empty()) {
            img = &images_.get(url, static_cast<uint32_t>(Images::tier(sr.w * p.scale())));
            if (img->ready) {
                shown = ui.progress(img->ready_at, 320, ease::standard);
            }
        }
        if (shown < 1.f) {
            p.gradient(sr, top_c, bot_c, rad, angle);
            p.rect(sr, {}, rad, t.surface_edge(t.dark ? 1.8f : 1.5f), 1.f, angle);
            if (ring) {
                const Rect inner = sr.inset(size * 0.22f);
                p.rect(inner, {}, inner.w * 0.5f, white.with_alpha(t.dark ? 0.08f : 0.22f), 1.f, angle);
            }
        }
        if (img && img->ready) {
            Fade fade(p, shown);
            p.image(sr, img->tex, rad, white, {0, 0, 1, 1}, false, angle);
            p.rect(sr, {}, rad, t.surface_edge(0.85f), 1.f, angle);
        }
    }

    void Pages::draw_bento_daily(ui::Ui &ui, Rect r, std::string_view day, std::string_view month, std::string_view title, const Browser::TrackList *daily,
                                 std::span<const std::string_view> covers, bool stacked) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const ui::Id card_id = ui.id("hero-daily"), play_id = ui.id("hero-daily-play");
        const float fs_k = std::clamp(t.font_size / 14.f, 1.f, 1.45f);
        const float tall_k = smooth01((r.h / fs_k - 156.f) / 96.f);
        const float compact_pad = stacked ? 18.f : 20.f;
        const float pad_x = std::lerp(compact_pad, 24.f, tall_k);
        const Rect btn_compact{r.x + compact_pad + 5.f, r.bottom() - 18.f - 36.f, 36.f, 36.f};
        const Rect btn_tall{r.x + 24.f, r.bottom() - 20.f - 40.f, 40.f, 40.f};
        const Rect btn_base = mix(btn_compact, btn_tall, tall_k);

        const auto btn_it = ui.interact(play_id, btn_base);
        const auto card_it = ui.interact(card_id, r);
        if (card_it.hovered || btn_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        ui::Interaction visual_it = card_it;
        visual_it.hovered |= btn_it.hovered;
        const auto [hot, down] = ui.feel(card_id, visual_it, pace::steady);
        const Rect card = Rect{r.x, r.y - 1.5f * hot, r.w, r.h}.inset(down * 0.9f);
        const float radius = t.radius_l();
        draw_bento_surface(p, t, card, radius, hot);

        const bool playing = is_hero_active(Page::daily) && playback_.playing();
        const bool loading = is_hero_loading(Page::daily);

        // Architectural double-framed calendar leaf morphs smoothly between compact and featured sizes.
        const Rect cal_compact{card.x + compact_pad, card.y + 18.f, 46.f, 50.f};
        const Rect cal_tall{card.x + 24.f, card.y + 22.f, 54.f, 58.f};
        const Rect cal = mix(cal_compact, cal_tall, tall_k);

        // Right-side fanned album covers + peeking vinyl record scale smoothly down to narrow cards without popping.
        const float art_a = smooth01((card.w - 235.f) / 38.f);
        float art_left = card.right() - pad_x;
        if (art_a > 0.01f) {
            const float fan_k = smooth01((card.w - 350.f) / 40.f);
            const float left_reserve = std::lerp(182.f, 196.f, tall_k);
            const float right_inset = std::lerp(16.f, std::clamp(card.w * 0.06f, 20.f, 46.f), tall_k);
            const float span = std::lerp(1.42f, 1.72f, fan_k);
            const float art_s = std::clamp(std::min(card.h * 0.50f, (card.w - left_reserve - right_inset) / span), 56.f, 134.f);
            const float ax = card.right() - right_inset - std::lerp(0.76f, 0.96f, fan_k) * art_s;
            const float ay = card.y + card.h * 0.51f;
            art_left = std::lerp(card.right() - pad_x, ax - std::lerp(0.58f, 0.72f, fan_k) * art_s - 10.f, art_a);

            float spin = 0.f;
            if (playing && t.motion > 0.f) {
                spin = static_cast<float>(std::fmod(ui.now * 0.55, 2.0 * std::numbers::pi));
                ui.wake(ui.now + 0.033);
            }

            ui.push_clip(card);
            Fade art_fade(p, art_a);
            const ui::Color fb0_t = t.dark ? t.surface.mix(t.accent, 0.28f) : t.bg.mix(t.accent, 0.22f);
            const ui::Color fb0_b = t.dark ? t.surface.mix(t.accent, 0.13f) : t.bg.mix(t.accent, 0.08f);
            const ui::Color fb1_t = t.dark ? t.surface.mix(t.text, 0.18f) : t.bg.mix(t.text_dim, 0.20f);
            const ui::Color fb1_b = t.dark ? t.surface.mix(t.text, 0.09f) : t.bg.mix(t.text_dim, 0.08f);
            const ui::Color fb2_t = t.dark ? t.surface.mix(t.accent, 0.20f) : t.bg.mix(t.accent, 0.14f);
            const ui::Color fb2_b = t.dark ? t.surface.mix(t.text, 0.11f) : t.bg.mix(t.border, 0.40f);
            const std::string_view c0 = covers.size() > 0 ? covers[0] : std::string_view{};
            const std::string_view c1 = covers.size() > 1 ? covers[1] : std::string_view{};
            const std::string_view c2 = covers.size() > 2 ? covers[2] : std::string_view{};

            if (fan_k > 0.01f) {
                Fade back_fade(p, fan_k);
                draw_vinyl_disc(p, t, ax + art_s * 0.58f + 6.f * hot, ay + art_s * 0.04f, art_s * 0.78f, t.accent.mix(ink, 0.42f), spin * 0.8f);
                draw_bento_sleeve(ui, {ax + art_s * 0.30f + 4.f * hot, ay - art_s * 0.02f}, art_s * 0.84f, 0.10f + 0.045f * hot, c2, fb2_t, fb2_b, true);
            }
            draw_bento_sleeve(ui, {ax - art_s * 0.04f - 2.5f * hot, ay - art_s * 0.13f - 3.5f * hot}, art_s * 0.88f, -0.04f - 0.025f * hot, c1, fb1_t, fb1_b, true);
            draw_vinyl_disc(p, t, ax + art_s * std::lerp(0.32f, 0.22f, fan_k) + 6.5f * hot, ay + art_s * 0.10f, art_s * 0.86f, t.accent.mix(white, 0.08f), spin);
            draw_bento_sleeve(ui, {ax - art_s * std::lerp(0.10f, 0.18f, fan_k) - 2.5f * hot, ay + art_s * 0.11f}, art_s, -0.10f - 0.035f * hot, c0, fb0_t, fb0_b, true);
            ui.pop_clip();
        }

        const float cal_r = std::min(t.radius, 10.f);
        const ui::Color cal_fill = t.dark ? t.accent.with_alpha(0.13f + 0.04f * hot) : t.surface.mix(t.accent, 0.06f + 0.04f * hot);
        p.rect(cal, cal_fill, cal_r, t.accent.with_alpha(t.dark ? 0.34f : 0.26f), 1.f);
        p.rect(cal.inset(3.5f), {}, std::max(2.f, cal_r - 3.f), t.accent.with_alpha(0.16f), 1.f);
        const float month_h = std::lerp(16.f, 19.f, tall_k);
        ui.label({cal.x, cal.y + 2.f, cal.w, month_h}, month, {.size = std::min(t.fs(type::micro), 11.f), .color = t.accent.with_alpha(0.92f), .features = text::semibold},
                 Align::center);
        p.rect({cal.x + 8.f, cal.y + month_h + 1.f, cal.w - 16.f, 1.f}, t.accent.with_alpha(0.16f));
        const Rect day_r{cal.x, cal.y + month_h + 2.f, cal.w, cal.h - month_h - 4.f};
        const float day_compact_fs = std::min(t.fs(19.f), 21.f), day_tall_fs = std::min(t.fs(23.f), 25.f);
        if (tall_k <= 0.01f || tall_k >= 0.99f) {
            ui.label(day_r, day, {.size = tall_k >= 0.99f ? day_tall_fs : day_compact_fs, .color = t.accent, .features = text::semibold | text::tabular_nums}, Align::center);
        } else {
            const float s = std::lerp(day_compact_fs / day_tall_fs, 1.f, tall_k);
            p.set_zoom(s, day_r.x + day_r.w * 0.5f, day_r.y + day_r.h * 0.5f);
            ui.label(day_r, day, {.size = day_tall_fs, .color = t.accent, .features = text::semibold | text::tabular_nums}, Align::center);
            p.set_zoom(1);
        }

        // Two-phase L-curve glides the text stack around the calendar leaf without ever crossing through it.
        const std::string_view preview = daily_artists_preview(daily);
        const bool has_count = daily && !daily->tracks.empty();
        const auto sub_count = has_count ? small_trf<64>("{} songs, updated daily", daily->tracks.size()) : SmallText<64>{};
        const std::string_view sub = has_count ? std::string_view(sub_count) : lyren::tr("Fresh picks, every day");
        const float title_compact_fs = type::title, title_tall_fs = 22.f;
        const float title_h = std::max(24.f, std::ceil(t.fs(std::lerp(title_compact_fs, title_tall_fs, tall_k)) * 1.35f));
        const float sub_h = std::max(18.f, std::ceil(t.fs(type::label) * 1.4f));
        const float prev_h = preview.empty() ? 0.f : std::max(16.f, std::ceil(t.fs(type::caption) * 1.4f));
        const float stack_h = title_h + 4.f + sub_h + (preview.empty() ? 0.f : 3.f + prev_h);
        const float y_k = smooth01(tall_k / 0.55f);
        const float x_k = smooth01((tall_k - 0.35f) / 0.65f);
        const float tx = std::round(std::lerp(cal_compact.right() + 14.f, card.x + 24.f, x_k));
        const float title_y = std::round(std::lerp(card.y + std::floor((card.h - stack_h) * 0.5f), cal_tall.bottom() + 16.f, y_k));
        const float tw = std::max(64.f, art_left - tx);
        if (tall_k <= 0.01f || tall_k >= 0.99f) {
            ui.label({tx, title_y, tw, title_h}, title, t.style(tall_k >= 0.99f ? title_tall_fs : title_compact_fs, t.text, text::semibold));
        } else {
            const float s = std::lerp(title_compact_fs / title_tall_fs, 1.f, tall_k);
            p.set_zoom(s, tx, title_y + title_h * 0.5f);
            ui.label({tx, title_y, tw / s, title_h}, title, t.style(title_tall_fs, t.text, text::semibold));
            p.set_zoom(1);
        }
        ui.label({tx, title_y + title_h + 4.f, tw, sub_h}, sub, t.style(type::label, t.text_dim));
        if (!preview.empty()) {
            ui.label({tx, title_y + title_h + 4.f + sub_h + 3.f, tw, prev_h}, preview, t.style(type::caption, t.faint()));
        }

        const Rect btn_r{btn_base.x, btn_base.y - 1.5f * hot, btn_base.w, btn_base.h};
        if (playing) {
            p.rect(btn_r.inset(-3.f), {}, (btn_r.w + 6.f) * 0.5f, t.accent.with_alpha(0.32f), 1.25f);
        }
        draw_hero_play_button(ui, play_id, btn_r, btn_it, playing, loading, true, std::lerp(15.f, 16.f, tall_k));

        if (btn_it.clicked) {
            play_hero(Page::daily);
        } else if (card_it.clicked) {
            browser_.open(Page::daily);
        }
    }

    void Pages::draw_bento_fm(ui::Ui &ui, Rect r, std::string_view title, bool stacked) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &lib = shelf();
        const ui::Id card_id = ui.id("hero-fm"), play_id = ui.id("hero-fm-play");
        // Shared optical action rail across FM, Radar, and Releases: 36px circle, 18px right inset.
        constexpr float btn_d = 36.f, right_pad = 18.f;
        const Rect btn_base{r.right() - right_pad - btn_d, r.y + (r.h - btn_d) * 0.5f, btn_d, btn_d};

        const auto btn_it = ui.interact(play_id, btn_base);
        const auto card_it = ui.interact(card_id, r);
        if (card_it.hovered || btn_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        ui::Interaction visual_it = card_it;
        visual_it.hovered |= btn_it.hovered;
        const auto [hot, down] = ui.feel(card_id, visual_it, pace::steady);
        const Rect card = Rect{r.x, r.y - 1.5f * hot, r.w, r.h}.inset(down * 0.9f);
        const float radius = t.radius_l();
        draw_bento_surface(p, t, card, radius, hot);

        const bool on_air = is_hero_active(Page::fm);
        const bool playing = on_air && playback_.playing();
        const bool loading = is_hero_loading(Page::fm);
        const Track *fm_track = on_air && playback_.current() ? playback_.current()
                                : !lib.radio.empty()          ? &lib.radio[static_cast<size_t>(std::clamp(lib.radio_pos, 0, static_cast<int>(lib.radio.size()) - 1))]
                                                              : nullptr;

        const Rect btn_r{btn_base.x, btn_base.y - 1.5f * hot, btn_base.w, btn_base.h};
        const float art_a = smooth01((card.w - 235.f) / 38.f);
        float text_right = btn_r.x - 14.f;
        if (art_a > 0.01f) {
            const float max_sleeve = std::min(card.h * 0.72f, std::max(52.f, (card.w - 172.f) * 0.46f));
            const float sleeve_s = std::clamp(max_sleeve, 52.f, 92.f);
            const float vd = sleeve_s * 0.90f;
            const float total_art_w = sleeve_s + vd * 0.68f + 12.f;
            const float art_gap = std::clamp(card.w * 0.045f, 16.f, 38.f);
            const float sleeve_x = btn_r.x - art_gap - total_art_w;
            const float sleeve_y = card.y + (card.h - sleeve_s) * 0.5f;
            text_right = std::lerp(btn_r.x - 14.f, sleeve_x - 14.f, art_a);

            const float arm_k = ui.spring(ui.id("hero-fm-arm"), (playing || visual_it.hovered) ? 1.f : 0.f, 320.f);
            float spin = 0.f;
            if (playing && t.motion > 0.f) {
                spin = static_cast<float>(std::fmod(ui.now * 0.65, 2.0 * std::numbers::pi));
                ui.wake(ui.now + 0.033);
            }
            ui.push_clip(card);
            Fade art_fade(p, art_a);
            const float vx = sleeve_x + sleeve_s + vd * 0.14f + 5.f * arm_k;
            const float vy = sleeve_y + sleeve_s * 0.5f;
            draw_vinyl_disc(p, t, vx, vy, vd, t.accent, spin);
            draw_tonearm(p, t, vx, vy, vd * 0.5f, arm_k);

            const Rect sleeve{sleeve_x, sleeve_y, sleeve_s, sleeve_s};
            const float srad = std::min(t.radius_s() + 2.f, 8.f);
            const float live_art = ui.anim(ui.id("hero-fm-live-art"), on_air && fm_track && !fm_track->cover.empty() ? 1.f : 0.f, 300.f);
            if (live_art < 0.99f) {
                Fade f(p, 1.f - live_art);
                const ui::Color paper = t.dark ? t.surface.mix(t.text, 0.11f) : t.surface;
                p.rect(sleeve, paper, srad, t.surface_edge(1.1f), 1.f);
                static constexpr std::array<float, 11> base_bars{0.18f, 0.30f, 0.46f, 0.28f, 0.66f, 0.90f, 0.54f, 0.70f, 0.34f, 0.44f, 0.20f};
                std::array<float, 11> bars = base_bars;
                if (playing && t.motion > 0.f) {
                    const auto &lv = playback_.levels(ui.now);
                    for (size_t i = 0; i < bars.size(); ++i) {
                        const float band = lv.band(i * 3 / bars.size());
                        bars[i] = std::clamp(base_bars[i] * (0.55f + 0.75f * band), 0.14f, 0.96f);
                    }
                }
                const float bar_w = sleeve_s < 56.f ? 1.8f : 2.2f;
                draw_waveform_bars(p, sleeve.inset(sleeve_s * 0.17f, sleeve_s * 0.22f), bars, bar_w, bar_w, t.text_dim.with_alpha(0.62f).mix(t.accent, hot * 0.65f));
            }
            if (live_art > 0.01f && fm_track && !fm_track->cover.empty()) {
                Fade f(p, live_art);
                p.rect(sleeve, t.elevated, srad);
                cover(ui, sleeve, fm_track->cover, srad, "radio");
            }
            ui.pop_clip();
        }

        const float pad_x = stacked ? 18.f : 20.f;
        const float tx = card.x + pad_x;
        const float tw = std::max(72.f, text_right - tx);
        const float title_fs = stacked ? type::heading + 1.f : type::title - 1.f;
        const auto title_st = t.style(title_fs, t.text, text::semibold);
        const float title_h = std::max(24.f, std::ceil(title_st.size * 1.35f));
        const float sub_h = std::max(18.f, std::ceil(t.fs(type::caption) * 1.4f));
        const auto live_st = t.style(type::micro, playing ? t.accent : t.text_dim, text::semibold);
        const float live_tw = std::ceil(p.measure("LIVE", live_st));
        const float badge_w = live_tw + 30.f;
        const float title_w = std::ceil(p.measure(title, title_st));
        const bool inline_badge = title_w + 10.f + badge_w <= tw;

        const float stack_h = title_h + 4.f + sub_h + (inline_badge ? 0.f : 28.f);
        const float top_y = std::round(card.y + (card.h - stack_h) * 0.5f);
        ui.label({tx, top_y, inline_badge ? title_w + 1.f : tw, title_h}, title, title_st);
        if (on_air && fm_track && !fm_track->title.empty()) {
            const auto track_line = fm_track->artist.empty() ? small_format<96>("{}", fm_track->title) : small_format<96>("{} · {}", fm_track->title, fm_track->artist);
            ui.label({tx, top_y + title_h + 4.f, tw, sub_h}, track_line, t.style(type::caption, t.text_dim));
        } else {
            ui.label({tx, top_y + title_h + 4.f, tw, sub_h}, lyren::tr("A station that learns your taste"), t.style(type::caption, t.text_dim));
        }

        // LIVE pill sits neatly inline beside the title when wide, and tucks beneath the subtitle when narrow.
        const Rect badge =
            inline_badge ? Rect{tx + title_w + 10.f, std::round(top_y + (title_h - 20.f) * 0.5f), badge_w, 20.f} : Rect{tx, top_y + title_h + 4.f + sub_h + 8.f, badge_w, 20.f};
        const ui::Color badge_bg = playing ? t.accent.with_alpha(t.dark ? 0.22f : 0.14f) : t.fill(1.25f);
        p.rect(badge, badge_bg, 6.f);
        if (playing) {
            live_equalizer(ui, ui.id("hero-fm-eq"), {badge.x + 8.f, badge.y + 5.f, 10.f, 10.f}, t.accent);
        } else {
            p.icon("radio", {badge.x + 7.f, badge.y + 4.f, 12.f, 12.f}, t.text_dim.mix(t.accent, hot * 0.5f));
        }
        ui.label({badge.x + 22.f, badge.y, live_tw + 2.f, badge.h}, "LIVE", live_st);

        draw_hero_play_button(ui, play_id, btn_r, btn_it, playing, loading, false, 15.f);

        if (btn_it.clicked) {
            play_hero(Page::fm);
        } else if (card_it.clicked) {
            browser_.open(Page::fm);
        }
    }

    void Pages::draw_bento_radar(ui::Ui &ui, Rect r, std::string_view title, bool stacked) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const ui::Id card_id = ui.id("hero-radar"), play_id = ui.id("hero-radar-play");
        const float row_k = ui.spring(ui.id("hero-radar-row"), stacked ? 1.f : 0.f, 220.f);
        constexpr float btn_d = 36.f, right_pad = 18.f, bottom_pad = 16.f;
        const float btn_y = std::lerp(r.bottom() - bottom_pad - btn_d, r.y + (r.h - btn_d) * 0.5f, row_k);
        const Rect btn_base{r.right() - right_pad - btn_d, btn_y, btn_d, btn_d};

        const auto btn_it = ui.interact(play_id, btn_base);
        const auto card_it = ui.interact(card_id, r);
        if (card_it.hovered || btn_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        ui::Interaction visual_it = card_it;
        visual_it.hovered |= btn_it.hovered;
        const auto [hot, down] = ui.feel(card_id, visual_it, pace::steady);
        const Rect card = Rect{r.x, r.y - 1.5f * hot, r.w, r.h}.inset(down * 0.9f);
        const float radius = t.radius_l();
        draw_bento_surface(p, t, card, radius, hot);

        const bool playing = is_hero_active(Page::radar) && playback_.playing();
        const bool loading = is_hero_loading(Page::radar);
        const Rect btn_r{btn_base.x, btn_base.y - 1.5f * hot, btn_base.w, btn_base.h};

        // Acoustic radar rings + symmetric waveform bars + inertial sweep sector + center vinyl compass.
        const float art_a = smooth01((card.w - 165.f) / 30.f);
        float art_guard = btn_r.x - 14.f;
        if (art_a > 0.01f) {
            const float sc = std::clamp(std::min(card.h / 120.f, card.w / 210.f), 0.78f, std::lerp(1.04f, 0.88f, row_k));
            const float rcx_sq = card.right() - std::clamp(card.w * 0.28f, 54.f, 82.f);
            const float rcx_row = btn_r.x - 16.f - 52.f * sc;
            const float rcx = std::lerp(rcx_sq, rcx_row, row_k);
            const float rcy = card.y + card.h * std::lerp(0.47f, 0.50f, row_k);
            art_guard = std::lerp(btn_r.x - 14.f, rcx - std::lerp(30.f, 54.f, row_k) * sc - 8.f, art_a);

            const float raw_dt = rec_.radar_at >= 0.0 ? std::max(0.f, static_cast<float>(ui.now - rec_.radar_at)) : 0.f;
            rec_.radar_at = ui.now;
            const float target_v = t.motion > 0.f ? (playing ? 1.25f : visual_it.hovered ? 0.85f : 0.f) : 0.f;
            if (raw_dt > 0.f) {
                rec_.radar_speed += (target_v - rec_.radar_speed) * (1.f - std::exp(-raw_dt * (target_v > rec_.radar_speed ? 8.f : 6.f)));
                if (target_v == 0.f && rec_.radar_speed < 0.01f) {
                    rec_.radar_speed = 0.f;
                }
                if (rec_.radar_speed > 0.f) {
                    rec_.radar_angle = std::fmod(rec_.radar_angle + rec_.radar_speed * std::min(raw_dt, 0.05f), 2.f * std::numbers::pi_v<float>);
                }
            }
            if (rec_.radar_speed > 0.f || target_v > 0.f) {
                ui.wake(ui.now + 0.033);
            }

            ui.push_clip(card);
            Fade art_fade(p, art_a);
            for (const auto &[rad, k] : std::array<std::pair<float, float>, 4>{{{24.f * sc, 1.0f}, {38.f * sc, 0.75f}, {52.f * sc, 0.52f}, {66.f * sc, 0.32f}}}) {
                p.rect({rcx - rad, rcy - rad, rad * 2.f, rad * 2.f}, {}, rad, t.text.with_alpha((t.dark ? 0.15f : 0.17f) * k * (1.f + 0.32f * hot)), 1.f);
            }
            static constexpr std::array<float, 6> wave_h{0.26f, 0.48f, 0.80f, 0.42f, 0.62f, 0.28f};
            draw_waveform_bars(p, {rcx - 54.f * sc, rcy - 10.f * sc, 28.f * sc, 20.f * sc}, wave_h, 1.8f, 2.2f * sc, t.text_dim.with_alpha(0.36f + 0.18f * hot));
            draw_waveform_bars(p, {rcx + 26.f * sc, rcy - 10.f * sc, 28.f * sc, 20.f * sc}, wave_h, 1.8f, 2.2f * sc, t.text_dim.with_alpha(0.36f + 0.18f * hot));

            constexpr float sector = 0.78f;
            const float gain = 1.35f * (1.f + 0.35f * hot);
            for (int b = 0; b < 7; ++b) {
                const float r_out = (22.f + static_cast<float>(b) * 5.2f) * sc;
                const float radial_fade = 1.f - static_cast<float>(b) * 0.10f;
                p.arc({rcx - r_out, rcy - r_out, r_out * 2.f, r_out * 2.f}, 5.6f * sc, rec_.radar_angle, sector, t.accent.with_alpha(0.085f * radial_fade * gain));
                p.arc({rcx - r_out, rcy - r_out, r_out * 2.f, r_out * 2.f}, 5.6f * sc, rec_.radar_angle + sector * 0.52f, sector * 0.48f,
                      t.accent.with_alpha(0.075f * radial_fade * gain));
            }
            const float lead_a = rec_.radar_angle + sector;
            const float ray_r0 = 16.f * sc, ray_r1 = 56.f * sc, ray_len = ray_r1 - ray_r0, ray_rm = (ray_r0 + ray_r1) * 0.5f;
            const float rx = rcx + std::sin(lead_a) * ray_rm, ry = rcy - std::cos(lead_a) * ray_rm;
            p.rect({rx - 0.85f, ry - ray_len * 0.5f, 1.7f, ray_len}, t.accent.with_alpha(0.46f * gain), 0.85f, {}, 0, lead_a);

            const float cd = 32.f * sc;
            p.rect({rcx - cd * 0.5f, rcy - cd * 0.5f, cd, cd}, ink, cd * 0.5f, t.dark ? white.with_alpha(0.22f) : ui::Color{0.2f, 0.2f, 0.2f, 0.75f}, 1.f);
            p.rect({rcx - 2.f * sc, rcy - 7.f * sc, 4.f * sc, 14.f * sc}, t.accent, 2.f * sc, {}, 0, lead_a);
            p.rect({rcx - 3.f * sc, rcy - 3.f * sc, 6.f * sc, 6.f * sc}, t.elevated, 3.f * sc);
            ui.pop_clip();
        }

        const float pad_x = stacked ? 18.f : 20.f;
        const float tx = card.x + pad_x;
        const float title_fs = (!stacked && card.w < 236.f) ? type::heading : type::heading + 1.f;
        const float title_h = std::max(24.f, std::ceil(t.fs(title_fs) * 1.35f));
        const float tw = std::max(72.f, art_guard - tx);
        const auto sub_st = t.style(type::caption, t.text_dim);
        rec_.hero_wrap.clear();
        p.wrap_into(rec_.hero_wrap, lyren::tr("Favorites and new discoveries"), sub_st.size, tw);
        const float sub_lh = std::max(18.f, std::ceil(sub_st.size * 1.45f));
        const size_t max_lines = std::min<size_t>(2, rec_.hero_wrap.size());
        const float stack_h = title_h + 4.f + static_cast<float>(max_lines) * sub_lh;
        const float top_y = std::round(std::lerp(card.y + 18.f, card.y + (card.h - stack_h) * 0.5f, row_k));
        ui.label({tx, top_y, std::max(tw, card.w - pad_x * 2.f), title_h}, title, t.style(title_fs, t.text, text::semibold));
        for (size_t i = 0; i < max_lines; ++i) {
            ui.label({tx, top_y + title_h + 4.f + static_cast<float>(i) * sub_lh, tw, sub_lh}, rec_.hero_wrap[i], sub_st);
        }

        draw_hero_play_button(ui, play_id, btn_r, btn_it, playing, loading, false, 15.f);

        if (btn_it.clicked) {
            play_hero(Page::radar);
        } else if (card_it.clicked) {
            browser_.open(Page::radar);
        }
    }

    void Pages::draw_bento_releases(ui::Ui &ui, Rect r, std::string_view title, std::span<const std::string_view> covers, bool stacked) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const ui::Id card_id = ui.id("hero-releases");
        const float row_k = ui.spring(ui.id("hero-rel-row"), stacked ? 1.f : 0.f, 220.f);
        const auto card_it = ui.interact(card_id, r);
        if (card_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = ui.feel(card_id, card_it, pace::steady);
        const Rect card = Rect{r.x, r.y - 1.5f * hot, r.w, r.h}.inset(down * 0.9f);
        const float radius = t.radius_l();
        draw_bento_surface(p, t, card, radius, hot);

        constexpr float btn_d = 36.f, right_pad = 18.f, bottom_pad = 16.f;
        const float disc_y = std::lerp(card.bottom() - bottom_pad - btn_d, card.y + (card.h - btn_d) * 0.5f, row_k);
        const Rect disc{card.right() - right_pad - btn_d, disc_y, btn_d, btn_d};

        // Fanned new-release covers + peeking vinyl, generously scaled while keeping clean separation from the chevron button.
        const float art_a = smooth01((card.w - 175.f) / 30.f);
        float art_guard = disc.x - 14.f;
        if (art_a > 0.01f) {
            const float ms_w = (card.w - 108.f) * std::lerp(0.44f, 0.42f, row_k);
            const float ms_h = card.h * std::lerp(0.62f, 0.64f, row_k);
            const float ms = std::clamp(std::min(ms_w, ms_h), 50.f, 76.f);
            const float mx_sq = disc.x - ms * 0.62f - 8.f;
            const float my_sq = std::clamp(card.y + card.h * 0.44f, card.y + ms * 0.58f + 6.f, card.bottom() - ms * 0.58f - 6.f);
            const float mx_row = disc.x - 16.f - ms * 0.84f;
            const float my_row = card.y + card.h * 0.50f;
            const float mx = std::lerp(mx_sq, mx_row, row_k);
            const float my = std::lerp(my_sq, my_row, row_k);
            art_guard = std::lerp(disc.x - 14.f, mx - ms * 0.68f - 8.f, art_a);

            ui.push_clip(card);
            Fade art_fade(p, art_a);
            const ui::Color fb0_t = t.dark ? t.surface.mix(t.accent, 0.28f) : t.bg.mix(t.accent, 0.22f);
            const ui::Color fb0_b = t.dark ? t.surface.mix(t.accent, 0.13f) : t.bg.mix(t.accent, 0.08f);
            const ui::Color fb1_t = t.dark ? t.surface.mix(t.text, 0.18f) : t.bg.mix(t.text_dim, 0.20f);
            const ui::Color fb1_b = t.dark ? t.surface.mix(t.text, 0.09f) : t.bg.mix(t.text_dim, 0.08f);
            const std::string_view c0 = covers.size() > 0 ? covers[0] : std::string_view{};
            const std::string_view c1 = covers.size() > 1 ? covers[1] : std::string_view{};

            draw_vinyl_disc(p, t, mx + ms * 0.42f + 4.5f * hot, my + 2.f, ms * 0.80f, t.accent);
            draw_bento_sleeve(ui, {mx - ms * 0.14f - 2.5f * hot, my + ms * 0.08f}, ms * 0.88f, -0.14f - 0.035f * hot, c1, fb1_t, fb1_b, false);
            draw_bento_sleeve(ui, {mx + ms * 0.04f, my - ms * 0.05f}, ms, 0.07f + 0.03f * hot, c0, fb0_t, fb0_b, false);
            ui.pop_clip();
        }

        const float pad_x = stacked ? 18.f : 20.f;
        const float tx = card.x + pad_x;
        const float title_fs = (!stacked && card.w < 236.f) ? type::heading : type::heading + 1.f;
        const float title_h = std::max(24.f, std::ceil(t.fs(title_fs) * 1.35f));
        const float tw = std::max(72.f, art_guard - tx);
        const float top_y = card.y + (stacked ? 16.f : 18.f);
        ui.label({tx, top_y, tw, title_h}, title, t.style(title_fs, t.text, text::semibold));

        const auto sub_st = t.style(type::caption, t.text_dim);
        rec_.hero_wrap.clear();
        p.wrap_into(rec_.hero_wrap, lyren::tr("Latest songs and albums"), sub_st.size, tw);
        const float sub_lh = std::max(18.f, std::ceil(sub_st.size * 1.45f));
        const size_t max_lines = std::min<size_t>(2, rec_.hero_wrap.size());
        for (size_t i = 0; i < max_lines; ++i) {
            ui.label({tx, top_y + title_h + 3.f + static_cast<float>(i) * sub_lh, tw, sub_lh}, rec_.hero_wrap[i], sub_st);
        }

        const auto new_st = t.style(type::micro, t.accent, text::semibold);
        const float new_w = std::ceil(p.measure("NEW", new_st)) + 16.f;
        const float badge_y = std::lerp(disc.y + (disc.h - 20.f) * 0.5f, card.bottom() - 16.f - 20.f, row_k);
        const Rect badge{tx, badge_y, new_w, 20.f};
        p.rect(badge, t.accent.with_alpha(t.dark ? 0.22f : 0.14f), 6.f);
        ui.label(badge, "NEW", new_st, Align::center);

        const ui::Color disc_rest = t.control_bg();
        const ui::Color disc_bg = disc_rest.mix(t.text, (t.dark ? 0.08f : 0.045f) * hot);
        const ui::Color disc_edge = t.surface_edge((t.dark ? 2.6f : 2.8f) + 1.8f * hot);
        p.rect(disc, disc_bg, disc.w * 0.5f, disc_edge, 1.f);
        const Rect ic = ui::center(disc, 15.f, 15.f);
        const ui::Color ic_fg = (t.dark ? t.text.with_alpha(0.85f) : t.text.with_alpha(0.75f)).mix(t.text, hot);
        p.icon("chevron-right", {ic.x + 1.5f * hot, ic.y, ic.w, ic.h}, ic_fg);

        if (card_it.clicked) {
            browser_.open(Page::releases);
        }
    }

    void Pages::recommend_page(ui::Ui &ui, Rect r) {
        resolve_hero_play();
        if (browser_.active() == Source::subsonic && !signed_in()) {
            const Rect body = page_frame(r);
            page_title(ui, body, r.y + 28, lyren::tr("Discover"), lyren::tr(env_.source_name(browser_.active_key())));
            page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", true);
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        auto &lib = shelf();
        const auto &features = provider().features;
        const auto &active_key = browser_.active_key();
        struct Hero {
            Page page;
            std::string_view title;
        };
        std::inplace_vector<Hero, 4> heroes;
        const auto today = browser_.today();
        if (features.daily.songs) {
            heroes.push_back({Page::daily, "Daily mix"});
        }
        if (browser_.supports(Page::fm, active_key.source, active_key.instance)) {
            heroes.push_back({Page::fm, provider().radio_title});
        }
        if (features.radar) {
            heroes.push_back({Page::radar, "Radar"});
        }
        if (browser_.supports(Page::releases, active_key.source, active_key.instance)) {
            heroes.push_back({Page::releases, "New releases"});
        }
        const int hero_count = static_cast<int>(heroes.size());
        const Rect body = page_frame(r);
        const CardGrid daily_grid(ui, ui.id("daily-cards"), body.w);
        const CardGrid g(ui, ui.id("rec-cards"), body.w);
        constexpr float top_pad = 28.f, title_h = 74.f, gap = 14.f, after_heroes = 34.f;
        const float fs_k = std::clamp(t.font_size / 14.f, 1.f, 1.45f);

        const uint64_t visit = browser_.route().serial;
        const bool reset_bento = rec_.bento_visit != visit || rec_.bento_count != hero_count;
        if (reset_bento) {
            rec_.bento_visit = visit;
            rec_.bento_count = hero_count;
            rec_.bento_mode = -1;
            rec_.bento_from_mode = -1;
            rec_.bento_since = -10.0;
        }
        const int prev_mode = rec_.bento_mode;
        auto resolve_mode = [&](float wide_bp, float med_bp) {
            if (rec_.bento_mode < 0) {
                rec_.bento_mode = body.w >= wide_bp ? 2 : (med_bp > 0.f && body.w >= med_bp ? 1 : 0);
                return rec_.bento_mode;
            }
            if (rec_.bento_mode == 2 && body.w < wide_bp - 16.f) {
                rec_.bento_mode = (med_bp > 0.f && body.w >= med_bp) ? 1 : 0;
            } else if (rec_.bento_mode == 1) {
                if (body.w >= wide_bp + 16.f) {
                    rec_.bento_mode = 2;
                } else if (body.w < med_bp - 16.f) {
                    rec_.bento_mode = 0;
                }
            } else if (rec_.bento_mode == 0) {
                if (body.w >= wide_bp + 16.f) {
                    rec_.bento_mode = 2;
                } else if (med_bp > 0.f && body.w >= med_bp + 16.f) {
                    rec_.bento_mode = 1;
                }
            }
            return rec_.bento_mode;
        };

        std::array<Rect, 4> bento_target{};
        float target_bento_h = 0.f;
        int mode = 0;
        if (hero_count == 4) {
            mode = resolve_mode(796.f, 500.f);
            if (mode == 2) {
                target_bento_h = std::round(256.f * fs_k);
                const float left_w = std::round(std::clamp((body.w - gap) * 0.48f, 340.f, body.w - gap - 380.f));
                const float right_x = left_w + gap, right_w = body.w - left_w - gap;
                const float fm_h = std::round((target_bento_h - gap) * 0.5f), bot_h = target_bento_h - fm_h - gap;
                const float half_w = (right_w - gap) * 0.5f;
                bento_target[0] = {0.f, 0.f, left_w, target_bento_h};
                bento_target[1] = {right_x, 0.f, right_w, fm_h};
                bento_target[2] = {right_x, fm_h + gap, half_w, bot_h};
                bento_target[3] = {right_x + half_w + gap, fm_h + gap, right_w - half_w - gap, bot_h};
            } else if (mode == 1) {
                const float h0 = std::round(152.f * fs_k), h1 = std::round(114.f * fs_k), h2 = std::round(124.f * fs_k);
                const float half_w = (body.w - gap) * 0.5f;
                bento_target[0] = {0.f, 0.f, body.w, h0};
                bento_target[1] = {0.f, h0 + gap, body.w, h1};
                bento_target[2] = {0.f, h0 + gap + h1 + gap, half_w, h2};
                bento_target[3] = {half_w + gap, h0 + gap + h1 + gap, body.w - half_w - gap, h2};
                target_bento_h = h0 + gap + h1 + gap + h2;
            } else {
                const float h0 = std::round(148.f * fs_k), h1 = std::round(108.f * fs_k);
                bento_target[0] = {0.f, 0.f, body.w, h0};
                bento_target[1] = {0.f, h0 + gap, body.w, h1};
                bento_target[2] = {0.f, h0 + h1 + 2.f * gap, body.w, h1};
                bento_target[3] = {0.f, h0 + 2.f * h1 + 3.f * gap, body.w, h1};
                target_bento_h = h0 + 3.f * h1 + 3.f * gap;
            }
        } else if (hero_count == 3) {
            mode = resolve_mode(796.f, 500.f);
            if (mode == 2) {
                target_bento_h = std::round(252.f * fs_k);
                const float left_w = std::round((body.w - gap) * 0.48f);
                const float right_x = left_w + gap, right_w = body.w - left_w - gap;
                const float half_h = std::round((target_bento_h - gap) * 0.5f);
                bento_target[0] = {0.f, 0.f, left_w, target_bento_h};
                bento_target[1] = {right_x, 0.f, right_w, half_h};
                bento_target[2] = {right_x, half_h + gap, right_w, target_bento_h - half_h - gap};
            } else if (mode == 1) {
                const float h0 = std::round(148.f * fs_k), h1 = std::round(114.f * fs_k);
                const float half_w = (body.w - gap) * 0.5f;
                bento_target[0] = {0.f, 0.f, body.w, h0};
                bento_target[1] = {0.f, h0 + gap, half_w, h1};
                bento_target[2] = {half_w + gap, h0 + gap, body.w - half_w - gap, h1};
                target_bento_h = h0 + gap + h1;
            } else {
                const float h0 = std::round(148.f * fs_k), h1 = std::round(114.f * fs_k);
                bento_target[0] = {0.f, 0.f, body.w, h0};
                bento_target[1] = {0.f, h0 + gap, body.w, h1};
                bento_target[2] = {0.f, h0 + 2.f * gap + h1, body.w, h1};
                target_bento_h = h0 + 2.f * gap + 2.f * h1;
            }
        } else if (hero_count == 2) {
            mode = resolve_mode(560.f, 0.f);
            if (mode == 2) {
                target_bento_h = std::round(130.f * fs_k);
                const float half_w = (body.w - gap) * 0.5f;
                bento_target[0] = {0.f, 0.f, half_w, target_bento_h};
                bento_target[1] = {half_w + gap, 0.f, body.w - half_w - gap, target_bento_h};
            } else {
                const float row_h = std::round(116.f * fs_k);
                bento_target[0] = {0.f, 0.f, body.w, row_h};
                bento_target[1] = {0.f, row_h + gap, body.w, row_h};
                target_bento_h = row_h * 2.f + gap;
            }
        } else if (hero_count == 1) {
            target_bento_h = std::round(136.f * fs_k);
            bento_target[0] = {0.f, 0.f, body.w, target_bento_h};
        }

        if (prev_mode < 0) {
            rec_.bento_from_mode = mode;
            rec_.bento_from = rec_.bento_cur = bento_target;
            rec_.bento_h_from = rec_.bento_h_cur = target_bento_h;
        } else if (mode != prev_mode) {
            rec_.bento_from_mode = prev_mode;
            rec_.bento_from = rec_.bento_cur;
            rec_.bento_h_from = rec_.bento_h_cur;
            rec_.bento_since = ui.now;
        }
        const float morph_k = hero_count ? ui.progress(rec_.bento_since, 240.f, ease::linear) : 1.f;
        if (morph_k < 1.f) {
            const bool expanding = mode > rec_.bento_from_mode;
            const float lead = ease::emphasized(std::clamp(morph_k / 0.50f, 0.f, 1.f));
            const float follow = ease::standard(std::clamp((morph_k - 0.30f) / 0.70f, 0.f, 1.f));
            const float kx = expanding ? lead : follow;
            const float ky = expanding ? follow : lead;
            for (int i = 0; i < hero_count; ++i) {
                const auto idx = static_cast<size_t>(i);
                rec_.bento_cur[idx] = {
                    std::lerp(rec_.bento_from[idx].x, bento_target[idx].x, kx),
                    std::lerp(rec_.bento_from[idx].y, bento_target[idx].y, ky),
                    std::lerp(rec_.bento_from[idx].w, bento_target[idx].w, kx),
                    std::lerp(rec_.bento_from[idx].h, bento_target[idx].h, ky),
                };
            }
            rec_.bento_h_cur = std::lerp(rec_.bento_h_from, target_bento_h, ky);
        } else {
            rec_.bento_cur = bento_target;
            rec_.bento_h_cur = target_bento_h;
        }
        const auto &bento_rel = rec_.bento_cur;
        const float bento_h = hero_count ? rec_.bento_h_cur : 0.f;

        const float heroes_h = hero_count ? bento_h + after_heroes : 0.f;
        const float daily_h = lib.daily_lists.empty() ? 0.f : 42.f + daily_grid.height(lib.daily_lists.size()) + 36.f;
        const float content = top_pad + title_h + heroes_h + daily_h + 42.f + std::max(g.height(lib.recommended.cards.size()), 120.f) + 32.f;
        const float off = ui.begin_scroll(ui.id("recommend"), r, content);
        const Rect clip = ui.clip();

        if (const float wash_a = 1.f - smooth01(off / 220.f); wash_a > 0.01f) {
            const float wash_h = std::max(280.f, top_pad + title_h + bento_h + 36.f);
            const float strength = t.dark ? (t.neutral_accent ? 0.025f : 0.042f) : (t.neutral_accent ? 0.010f : 0.016f);
            p.gradient({clip.x, clip.y, clip.w, wash_h}, t.accent.with_alpha(strength * wash_a), t.accent.with_alpha(0), t.radius_sheet());
        }

        float y = r.y + top_pad - off;
        if (y + title_h > clip.y && y < clip.bottom()) {
            ui.label({body.x, y, body.w, 38.f}, lyren::tr("For you"), t.style(type::display, t.text, text::semibold));
            detail_.subtitle.clear();
            auto out = std::back_inserter(detail_.subtitle);
            std::format_to(out, "{}, ", std::string_view(date_label(today)));
            if (lib.account) {
                std::vformat_to(out, lyren::tr("Picked for you, {}"), std::make_format_args(lib.account->name));
            } else {
                detail_.subtitle.append(lyren::tr("Picked for you"));
            }
            ui.label({body.x, y + 42.f, body.w, 20.f}, detail_.subtitle, t.style(type::label, t.text_dim));
        }
        y += title_h;

        if (hero_count && y + bento_h > clip.y && y < clip.bottom()) {
            const auto *daily_list = features.daily.songs ? browser_.peek_built_in(Page::daily) : nullptr;
            std::inplace_vector<std::string_view, 3> daily_covers;
            if (daily_list) {
                for (size_t i = 0; i < daily_list->tracks.size() && i < 24 && daily_covers.size() < daily_covers.capacity(); ++i) {
                    const std::string_view url = daily_list->tracks[i].cover;
                    if (!url.empty() && !std::ranges::contains(daily_covers, url)) {
                        daily_covers.push_back(url);
                    }
                }
            }

            std::inplace_vector<std::string_view, 2> release_covers;
            auto add_rel_cover = [&](std::string_view url) {
                if (!url.empty() && release_covers.size() < release_covers.capacity() && !std::ranges::contains(release_covers, url)) {
                    release_covers.push_back(url);
                }
            };
            for (size_t i = 0; i < lib.releases[0].tracks.size() && i < 12 && release_covers.size() < 2; ++i) {
                add_rel_cover(lib.releases[0].tracks[i].cover);
            }
            for (size_t i = 0; i < lib.releases[1].cards.size() && i < 12 && release_covers.size() < 2; ++i) {
                add_rel_cover(lib.releases[1].cards[i].cover);
            }

            for (int i = 0; i < hero_count; ++i) {
                const auto idx = static_cast<size_t>(i);
                const auto &entry = heroes[idx];
                const float in = ui.cascade(browser_.entered, i, pace::arrive);
                Fade fade(p, in);
                const Rect cr{body.x + bento_rel[idx].x, y + bento_rel[idx].y + (1.f - in) * 8.f, bento_rel[idx].w, bento_rel[idx].h};
                if (cr.bottom() < clip.y || cr.y > clip.bottom()) {
                    continue;
                }
                const bool stacked = mode == 0 || (hero_count == 3 && mode == 2 && i > 0);
                const std::string_view title = lyren::tr(entry.title);
                switch (entry.page) {
                    case Page::daily:
                        draw_bento_daily(ui, cr, small_format<8>("{:02}", static_cast<unsigned>(today.day())), month_short(today.month()), title, daily_list, daily_covers,
                                         stacked);
                        break;
                    case Page::fm:
                        draw_bento_fm(ui, cr, title, stacked);
                        break;
                    case Page::radar:
                        draw_bento_radar(ui, cr, title, stacked);
                        break;
                    case Page::releases:
                        draw_bento_releases(ui, cr, title, release_covers, stacked);
                        break;
                    default:
                        break;
                }
            }
        }
        y += heroes_h;

        if (!lib.daily_lists.empty()) {
            section_heading(ui, body.x, y, body.w, lyren::tr("Daily playlists"), int_text(lib.daily_lists.size()));
            const Rect daily_r{body.x, y + 42.f, body.w, 0.f};
            bool play = false;
            if (int i = card_grid(ui, daily_r, ui.id("daily-cards"), lib.daily_lists, false, std::max(browser_.entered + 0.06, lib.daily_since), &play); i >= 0) {
                open_grid_card(ui, daily_r, ui.id("daily-cards"), lib.daily_lists, i, false, play);
            }
            y += daily_h;
        }
        const Listing &res = lib.recommended;
        const auto recommendation_title = active_key.source == Source::bilibili ? "Recommended music" : "Recommended playlists";
        section_heading(ui, body.x, y, body.w, lyren::tr(recommendation_title), res.cards.empty() ? SmallText<24>{} : int_text(res.cards.size()));
        y += 42.f;
        if (!page_status(ui, {body.x, y, body.w, std::max(120.f, r.bottom() - y)}, res.loading && res.cards.empty(), res.error, false, Placeholder::cards)) {
            const Rect rec_r{body.x, y, body.w, 0.f};
            bool play = false;
            if (int i = card_grid(ui, rec_r, ui.id("rec-cards"), res.cards, false, std::max(browser_.entered + 0.06, res.since), &play); i >= 0) {
                open_grid_card(ui, rec_r, ui.id("rec-cards"), res.cards, i, false, play);
            }
        }
        ui.end_scroll();
    }

} // namespace lyren
