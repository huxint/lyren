#include "app/view/pages.hpp"

#include <linux/input-event-codes.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <inplace_vector>
#include <numbers>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "audio/spool.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using ui::Align;
    using ui::hsl;
    using ui::Rect;
    using ui::TextStyle;
    namespace ease = ui::ease;
    namespace type = ui::type;
    namespace pace = ui::pace;
    namespace control = ui::control;

    namespace {
        // Shared borderless tonal Bento card surface (matching settings, profile, and stats cards): translucent
        // theme-ink lift in dark mode, soft theme-matched paper tint in light mode — zero box outlines or heavy shadows.
        void draw_bento_surface(ui::Painter &p, const ui::Theme &t, Rect card, float radius, float hot) {
            const ui::Color fill = t.dark ? t.fill(0.92f + 0.45f * hot) : t.bg.mix(t.surface, 0.48f - 0.14f * hot);
            p.rect(card, fill, radius);
        }

        // Opaque secondary action-button backing (FM, Radar, Releases): matches the theme's own surface temperature
        // cleanly above the Bento card so Radar's concentric rings never bleed through.
        ui::Color bento_button_bg(const ui::Theme &t) {
            return t.dark ? t.surface.mix(t.text, 0.095f) : t.surface;
        }

        // Tactile pressed vinyl disc with fine concentric grooves, opposing lacquer specular arcs, and center label.
        void draw_vinyl_disc(ui::Painter &p, const ui::Theme &t, float cx, float cy, float d, ui::Color label_col, float spin = 0.f) {
            const float r = d * 0.5f;
            const Rect disc{cx - r, cy - r, d, d};
            const ui::Color sh = t.dark ? ui::Color{0, 0, 0, 0.34f} : t.text.with_alpha(0.08f);
            p.shadow({disc.x, disc.y + 1.5f, disc.w, disc.h}, r, std::clamp(d * 0.065f, 3.f, 6.5f), sh);
            const ui::Color rim = t.dark ? white.with_alpha(0.24f) : ui::Color{0.16f, 0.15f, 0.14f, 0.85f};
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
            // Brushed warm-silver metallic reads cleanly against both pitch-black vinyl lacquer and paper/dark cards.
            const ui::Color metal = t.dark ? ui::Color{0.82f, 0.80f, 0.78f, 0.88f} : ui::Color{0.76f, 0.73f, 0.69f, 0.96f};
            const ui::Color head = t.dark ? ui::Color{0.92f, 0.90f, 0.88f, 0.94f} : ui::Color{0.62f, 0.58f, 0.54f, 0.98f};
            const ui::Color pivot_outer = t.dark ? ui::Color{0.68f, 0.66f, 0.64f, 0.92f} : ui::Color{0.66f, 0.62f, 0.58f, 0.95f};
            const ui::Color pivot_inner = t.dark ? ink : ui::Color{0.28f, 0.25f, 0.23f, 0.92f};
            // Arm rod centered midway between pivot and cartridge tip.
            const float ax = px - sa * arm_len * 0.5f, ay = py + ca * arm_len * 0.5f;
            const Rect rod{ax - 1.35f, ay - arm_len * 0.5f, 2.7f, arm_len};
            p.shadow({rod.x, rod.y + 1.5f, rod.w, rod.h}, 1.35f, 3.f, t.dark ? ui::Color{0, 0, 0, 0.36f} : t.text.with_alpha(0.16f), false, std::nullopt, angle);
            p.rect(rod, metal, 1.35f, {}, 0, angle);
            // Angled headshell cartridge at tip.
            const float tx = px - sa * arm_len, ty = py + ca * arm_len;
            const Rect cart{tx - 2.9f, ty - 4.8f, 5.8f, 9.6f};
            p.shadow({cart.x, cart.y + 1.5f, cart.w, cart.h}, 1.8f, 2.8f, t.dark ? ui::Color{0, 0, 0, 0.32f} : t.text.with_alpha(0.20f), false, std::nullopt, angle + 0.18f);
            p.rect(cart, head, 1.8f, white.with_alpha(0.28f), 0.75f, angle + 0.18f);
            // Pivot housing and center pin.
            p.shadow({px - 6.f, py - 5.f, 12.f, 12.f}, 6.f, 3.5f, t.dark ? ui::Color{0, 0, 0, 0.32f} : t.text.with_alpha(0.09f));
            p.rect({px - 6.f, py - 6.f, 12.f, 12.f}, pivot_outer, 6.f, white.with_alpha(0.25f), 1.f);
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
                if (const float sa = t.dark ? (0.24f + 0.10f * bhot) : (0.09f * bhot); sa > 0.01f) {
                    p.shadow({disc.x, disc.y + 1.5f, disc.w, disc.h}, disc.w * 0.5f, 5.f + 2.f * bhot, t.dark ? ui::Color{0, 0, 0, sa} : t.text.with_alpha(sa));
                }
                p.rect(disc, t.accent.mix(white, 0.08f * bhot), disc.w * 0.5f);
            } else {
                const ui::Color rest_bg = bento_button_bg(t);
                const ui::Color rest_edge = t.surface_edge(t.dark ? 3.2f : 3.6f);
                p.rect(disc, rest_bg.mix(t.accent, lit), disc.w * 0.5f, rest_edge.with_alpha(1.f - lit), 1.25f);
            }
            const ui::Color fg = (t.dark ? t.text.with_alpha(0.85f) : t.text.with_alpha(0.75f)).mix(t.on_accent(), lit);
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

        // Architectural artwork for built-in lists (liked, recent, cloud, radar, daily): a restrained tonal gradient
        // with fine acoustic groove rings.
        void built_in_art(ui::Painter &p, const ui::Theme &t, Rect r, float hue, float radius, std::string_view icon) {
            const ui::Color top = hsl(hue, 0.42f, t.dark ? 0.30f : 0.56f);
            const ui::Color bottom = hsl(hue + 0.06f, 0.36f, t.dark ? 0.14f : 0.38f);
            p.gradient(r, top, bottom, radius);
            for (const float k : {0.14f, 0.27f}) {
                const Rect ring = r.inset(r.w * k);
                p.rect(ring, {}, ring.w / 2, white.with_alpha(t.dark ? 0.08f : 0.14f), 1);
            }
            if (!icon.empty()) {
                const float s = std::round(r.w * 0.34f);
                p.icon(icon, ui::center(r, s, s), white.with_alpha(0.92f));
            }
        }

        // Headed paragraphs laid out into caller buffers; there are only a few, and shaping is cached.
        float measure_prose(ui::Painter &p, const ui::Theme &t, float w, std::span<const std::pair<std::string, std::string>> sections, std::vector<std::string_view> &wrapped,
                            std::vector<size_t> &ends, float tail = 24) {
            const TextStyle body = t.style(type::body, t.text.mix(t.text_dim, 0.25f));
            const float lh = std::round(body.size * 1.75f), head_h = 36, gap = 24;
            wrapped.clear();
            ends.clear();
            ends.reserve(sections.size());
            float content = 0;
            for (size_t i = 0; i < sections.size(); ++i) {
                const auto &[head, text] = sections[i];
                const size_t start = wrapped.size();
                p.wrap_lines_into(wrapped, text, body.size, w);
                ends.push_back(wrapped.size());
                content += (head.empty() ? 0 : head_h) + static_cast<float>(wrapped.size() - start) * lh;
                content += i + 1 < sections.size() ? gap : tail;
            }
            return content;
        }

        void draw_prose(ui::Ui &ui, float x, float y, float w, std::span<const std::pair<std::string, std::string>> sections, std::span<const std::string_view> wrapped,
                        std::span<const size_t> ends) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const TextStyle body = t.style(type::body, t.text.mix(t.text_dim, 0.25f));
            const float lh = std::round(body.size * 1.75f), head_h = 36, gap = 24;
            const Rect clip = ui.clip();
            size_t begin = 0;
            for (size_t i = 0; i < sections.size(); ++i) {
                if (!sections[i].first.empty()) {
                    if (y + 28 > clip.y && y < clip.bottom()) {
                        ui.label({x, y + 4, w, 24}, sections[i].first, t.style(type::heading, t.text, text::semibold));
                    }
                    y += head_h;
                }
                for (size_t k = begin; k < ends[i]; ++k) {
                    if (y + lh > clip.y && y < clip.bottom()) {
                        p.text(x, y + lh * 0.72f, wrapped[k], body, w);
                    }
                    y += lh;
                }
                begin = ends[i];
                y += gap;
            }
        }

        void prose(ui::Ui &ui, Rect r, ui::Id id, std::span<const std::pair<std::string, std::string>> sections, float tail = 24) {
            std::vector<std::string_view> wrapped;
            std::vector<size_t> ends;
            const float w = r.w - 16;
            const float content = measure_prose(ui.painter(), ui.theme(), w, sections, wrapped, ends, tail);
            const float off = ui.begin_scroll(id, r, content);
            draw_prose(ui, r.x, r.y - off, w, sections, wrapped, ends);
            ui.end_scroll();
        }

        std::string trim_notes(std::string_view text) {
            constexpr std::string_view ws = " \t\r\n";
            const size_t first = text.find_first_not_of(ws);
            if (first == text.npos) {
                return {};
            }
            const size_t last = text.find_last_not_of(ws);
            std::string out;
            out.reserve(last - first + 1);
            for (const char ch : text.substr(first, last - first + 1)) {
                if (ch != '\r') {
                    out.push_back(ch);
                }
            }
            return out;
        }

        std::string collapse_summary(std::string_view text) {
            std::string out;
            out.reserve(std::min<size_t>(text.size(), 256));
            bool space = false;
            for (const char raw : text) {
                const unsigned char ch = static_cast<unsigned char>(raw);
                if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                    space = !out.empty();
                    continue;
                }
                if (out.size() >= 240 && (ch & 0xc0u) != 0x80u) {
                    out += "…";
                    break;
                }
                if (space) {
                    out.push_back(' ');
                    space = false;
                }
                out.push_back(raw);
            }
            return out;
        }

        std::pair<float, float> notes_modal_size(ui::Ui &u, std::string_view title, std::string_view about) {
            auto &p = u.painter();
            const auto &t = u.theme();
            const TextStyle title_style = t.style(type::title, t.text, text::semibold);
            const TextStyle body = t.style(type::body, t.text);
            const float lh = std::round(body.size * 1.75f);

            float max_line_w = p.measure(title, title_style) + 40.f;
            for (auto part : std::views::split(about, '\n')) {
                const std::string_view seg(part.begin(), part.end());
                if (!seg.empty()) {
                    max_line_w = std::max(max_line_w, p.measure(seg, body));
                }
            }
            const float max_w = std::max(320.f, std::min(560.f, u.width - 64.f));
            const float min_w = std::min(400.f, max_w);
            const float w = std::clamp(std::ceil(max_line_w) + 56.f, min_w, max_w);

            const float text_w = std::max(120.f, w - 56.f);
            const size_t lines = std::max<size_t>(1, p.wrap_lines(about, body.size, text_w).size());
            const float max_h = std::max(168.f, std::min(560.f, u.height - 120.f));
            const float h = std::clamp(100.f + static_cast<float>(lines) * lh, 168.f, max_h);
            return {w, h};
        }

        void show_notes(ui::Ui &ui, std::string_view title, std::string_view raw_about) {
            std::string about = trim_notes(raw_about);
            if (about.empty()) {
                return;
            }
            const auto [init_w, init_h] = notes_modal_size(ui, title, about);
            std::array sections{std::pair{std::string{}, std::move(about)}};
            ui.open_modal(init_w, init_h,
                          [title = std::string(title), sections = std::move(sections), last_w = ui.width, last_h = ui.height,
                           last_fs = ui.theme().fs(type::body)](ui::Ui &u, Rect mr) mutable {
                              const float fs = u.theme().fs(type::body);
                              if (u.width != last_w || u.height != last_h || fs != last_fs) {
                                  last_w = u.width, last_h = u.height, last_fs = fs;
                                  const auto [w, h] = notes_modal_size(u, title, sections[0].second);
                                  u.resize_modal(w, h);
                              }
                              dialog_title(u, mr, title);
                              prose(u, {mr.x, mr.y + 48, mr.w + 16, mr.h - 48}, u.id("list-notes"), sections, 0);
                          });
        }

        std::string_view source_short_label(const Providers &providers, Source source, std::string_view instance) {
            if (const auto *entry = providers.entry(source, instance)) {
                return lyren::tr(entry->short_name);
            }
            return lyren::tr(platform(source).short_name);
        }

        SmallText<24> format_listen_time(int64_t seconds) {
            if (seconds <= 0) {
                return small_format<24>("0m");
            }
            const std::chrono::hh_mm_ss duration{std::chrono::seconds{seconds}};
            const auto hours = duration.hours().count(), mins = duration.minutes().count();
            if (hours > 0) {
                return mins > 0 ? small_format<24>("{}h {:02}m", hours, mins) : small_format<24>("{}h", hours);
            }
            return mins > 0 ? small_format<24>("{}m", mins) : small_format<24>("{}s", seconds);
        }

        SmallText<8> date_label(std::chrono::year_month_day day) {
            return small_format<8>("{}/{}", static_cast<unsigned>(day.month()), static_cast<unsigned>(day.day()));
        }

        // Smoothly morphs a button between a labelled pill (compact == 0) and an icon-only circle (compact == 1).
        bool morph_button(ui::Ui &ui, ui::Id id, ui::Rect r, std::string_view label, ui::ButtonKind kind, std::string_view icon, float compact, float full_w) {
            const float ck = std::clamp(compact, 0.f, 1.f);
            if (ck <= 0.01f) {
                return ui.button(id, {r.x, r.y, full_w, r.h}, label, kind, icon);
            }
            if (ck >= 0.99f) {
                return ui.button(id, {r.x, r.y, r.h, r.h}, {}, kind, icon, label);
            }
            const float w = std::round(std::lerp(full_w, r.h, ck));
            const ui::Rect box{r.x, r.y, w, r.h};
            const bool clicked = ui.button(id, box, {}, kind, {});
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const float text_a = smooth01((0.65f - ck) / 0.65f);
            const ui::Color fg = kind == ui::ButtonKind::tonal ? t.accent : t.text;
            const auto st = t.style(ui::type::label, fg.with_alpha(text_a), text::medium);
            const float tw = p.measure(label, st);
            const float icon_x = std::lerp(box.x + (full_w - tw - 22.f) * 0.5f, box.x + (box.w - 16.f) * 0.5f, ck);
            ui.push_clip(box);
            p.icon(icon, {icon_x, box.y + (box.h - 16.f) * 0.5f, 16.f, 16.f}, fg);
            if (text_a > 0.01f) {
                p.text_in({icon_x + 22.f, box.y, tw + 1.f, box.h}, label, st);
            }
            ui.pop_clip();
            return clicked;
        }

        // Latches a narrow-layout flag immediately on overflow (margin < 0) with a 24px dead band before expanding back.
        void latch_margin(bool &flag, bool reset, float margin) {
            if (reset) {
                flag = margin < 0.f;
            } else if (margin < 0.f) {
                flag = true;
            } else if (margin > 24.f) {
                flag = false;
            }
        }

        struct HeaderLayout {
            float ck = 0.f, sk = 0.f;
            float art_d = 148.f, btn_h = control::large;
            float tx = 0.f, tw = 0.f;
            float action_x = 0.f, action_y = 0.f;
            float wide_tw = 0.f, compact_tw = 0.f;
            bool new_visit = false;
        };

        HeaderLayout resolve_header(ui::Ui &ui, Rect r, Rect frame, float wide_actions_w, float compact_actions_w, uint64_t visit, uint64_t &last_visit, bool &compact_flag,
                                    bool &stacked_flag, ui::Id compact_id, ui::Id stacked_id) {
            HeaderLayout lay;
            lay.new_visit = last_visit != visit;
            if (lay.new_visit) {
                last_visit = visit;
            }
            lay.wide_tw = frame.w - 148.f - 28.f;
            lay.compact_tw = frame.w - 116.f - 20.f;
            latch_margin(compact_flag, lay.new_visit, std::min(r.w - 680.f, lay.wide_tw - wide_actions_w));
            latch_margin(stacked_flag, lay.new_visit, lay.compact_tw - compact_actions_w);
            if (stacked_flag) {
                compact_flag = true;
            }
            lay.ck = ui.spring(ui::sub_id(compact_id, visit), compact_flag ? 1.f : 0.f, 260.f);
            lay.sk = ui.spring(ui::sub_id(stacked_id, visit), stacked_flag ? 1.f : 0.f, 220.f);
            lay.art_d = std::round(std::lerp(std::lerp(148.f, 116.f, lay.ck), 84.f, lay.sk));
            lay.btn_h = std::round(std::lerp(control::large, control::medium, lay.ck));
            lay.tx = frame.x + lay.art_d + std::round(std::lerp(28.f, 20.f, lay.ck));
            lay.tw = std::max(0.f, frame.right() - lay.tx);
            const float cov_bottom = r.y + 28.f + lay.art_d;
            // Two-phase L-curve: drop below cover before sliding left (and reverse on unstack), avoiding cover overlap.
            const float y_k = smooth01(lay.sk / 0.45f);
            const float x_k = smooth01((lay.sk - 0.30f) / 0.70f);
            lay.action_x = std::round(std::lerp(lay.tx, frame.x, x_k));
            lay.action_y = std::round(std::lerp(cov_bottom - lay.btn_h, cov_bottom + 14.f, y_k));
            return lay;
        }
    } // namespace

    float Pages::play_buttons(ui::Ui &ui, float x, float y, const std::vector<Track> &tracks, float height, float compact) {
        const float ck = std::clamp(compact, 0.f, 1.f);
        const auto play_label = lyren::tr("Play all");
        const auto shuffle_label = lyren::tr("Shuffle");
        const float play_w = ui.button_width(play_label, true);
        const float shuffle_full = ui.button_width(shuffle_label, true);
        const float shuffle_w = std::round(std::lerp(shuffle_full, height, ck));
        const float gap = std::lerp(10.f, 8.f, ck);
        ui::Enabled possible(ui, !tracks.empty());
        if (ui.button(ui.id("play-all"), {x, y, play_w, height}, play_label, ui::ButtonKind::primary, "play-fill")) {
            playback_.play_all(tracks, false);
        }
        x += play_w + gap;
        if (morph_button(ui, ui.id("shuffle-all"), {x, y, shuffle_w, height}, shuffle_label, ui::ButtonKind::secondary, "shuffle", ck, shuffle_full)) {
            playback_.play_all(tracks, true);
        }
        return x + shuffle_w + gap;
    }

    float Pages::collection_button(ui::Ui &ui, float x, float y, float height, float compact) {
        const float ck = std::clamp(compact, 0.f, 1.f);
        const auto &route = browser_.route();
        const Card &c = route.card;
        const bool artist = route.page == Page::artist;
        const auto reported = artist ? route.artist->info->followed : route.list->album.collected;
        const SourceKey sk{c.source, c.instance};
        const auto kept = library_.kept(sk, artist ? Library::Preference::artist : Library::Preference::album, c.id, reported);
        const auto yes = lyren::tr(artist ? "Following" : "Saved"), no = lyren::tr(artist ? "Follow" : "Save");
        const float full_w = std::max(ui.button_width(yes, true), ui.button_width(no, true));
        const Rect r{x, y, std::round(std::lerp(full_w, height, ck)), height};
        if (!kept) {
            if (library_.shelf(sk).collection[artist].loading) {
                ui.spinner(ui::center(r, 16, 16), ui.theme().text_dim, 2);
            } else {
                const auto retry = lyren::tr("Retry");
                if (morph_button(ui, ui.id("collection-retry"), r, retry, ui::ButtonKind::secondary, "refresh-cw", ck, full_w)) {
                    spawn(library_.load_collection(sk));
                }
            }
            return r.w;
        }
        const bool on = *kept;
        const auto label = on ? yes : no;
        const auto icon = artist ? (on ? "user-check" : "user-plus") : (on ? "star-fill" : "star");
        const auto kind = artist && !on ? ui::ButtonKind::tonal : ui::ButtonKind::secondary;
        if (morph_button(ui, ui.id(artist ? "follow" : "collect"), r, label, kind, icon, ck, full_w)) {
            if (artist) {
                const auto &info = *route.artist->info;
                library_.set_followed({.kind = CardKind::artist, .source = c.source, .instance = c.instance, .id = c.id, .title = info.name, .cover = info.avatar}, !on);
            } else {
                library_.set_collected(
                    {.kind = CardKind::album, .source = c.source, .instance = c.instance, .id = c.id, .title = c.title, .subtitle = route.list->album.artist, .cover = c.cover},
                    !on);
            }
        }
        return r.w;
    }

    bool Pages::page_tabs(ui::Ui &ui, ui::Id id, Rect r, std::span<const std::string_view> labels, int &selected, std::span<const bool> enabled) {
        const int before = selected;
        std::inplace_vector<std::string_view, 8> visible;
        std::inplace_vector<int, 8> indices;
        int tab = 0;
        for (size_t i = 0; i < labels.size(); ++i) {
            if (enabled.empty() || enabled[i]) {
                if (static_cast<int>(i) == selected) {
                    tab = static_cast<int>(visible.size());
                }
                visible.push_back(labels[i]);
                indices.push_back(static_cast<int>(i));
            }
        }
        ui.tabs(id, r, visible, tab);
        selected = indices[tab];
        if (selected == before) {
            return false;
        }
        browser_.reset_selection();
        browser_.tab_since = ui.now;
        browser_.tab_direction = selected > before ? 1 : -1;
        return true;
    }

    float Pages::tab_enter(ui::Ui &ui, Rect &content) const {
        const float k = ui.progress(browser_.tab_since, pace::glide);
        content.x += (1 - k) * 14 * static_cast<float>(browser_.tab_direction);
        return k;
    }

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
        return hero_loading_ && hero_loading_->page == page && hero_loading_->source == browser_.active_key();
    }

    void Pages::resolve_hero_play() {
        if (!hero_loading_) {
            return;
        }
        const auto pending = *hero_loading_;
        if (pending.source != browser_.active_key() || pending.queue_version != playback_.queue_version() || pending.account_gen != library_.shelf(pending.source).account_gen) {
            hero_loading_.reset();
            return;
        }
        if (pending.page == Page::fm) {
            auto &lib = library_.shelf(pending.source);
            if (lib.radio_loading) {
                return;
            }
            hero_loading_.reset();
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
        hero_loading_.reset();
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
            const uint64_t gen = ++hero_play_gen_;
            hero_loading_ = HeroPending{key, Page::fm, playback_.queue_version(), lib.account_gen};
            env_.redraw();
            if (!lib.radio_loading) {
                spawn([](Pages *self, std::weak_ptr<LoopGate> gate, SourceKey sk, uint64_t gen) -> Task<void> {
                    co_await self->library_.load_radio(sk);
                    if (!gate.expired() && gen == self->hero_play_gen_) {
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
        const uint64_t gen = ++hero_play_gen_;
        hero_loading_ = HeroPending{key, page, playback_.queue_version(), lib.account_gen};
        env_.redraw();
        if (!list->busy()) {
            spawn([](Pages *self, std::weak_ptr<LoopGate> gate, std::shared_ptr<Browser::TrackList> list, Page page, SourceKey sk, uint64_t gen) -> Task<void> {
                co_await self->browser_.load_list(std::move(list), page, {.source = sk.source, .instance = sk.instance}, false, false);
                if (!gate.expired() && gen == self->hero_play_gen_) {
                    self->resolve_hero_play();
                }
            }(this, cache_gate_, std::move(list), page, key, gen));
        }
    }

    std::string_view Pages::daily_artists_preview(const Browser::TrackList *daily) {
        if (!daily || daily->tracks.empty()) {
            return {};
        }
        if (daily == daily_preview_ptr_ && daily->tracks.size() == daily_preview_n_ && daily->tracks.front().id == daily_preview_first_) {
            return daily_preview_;
        }
        daily_preview_ptr_ = daily;
        daily_preview_n_ = daily->tracks.size();
        daily_preview_first_ = daily->tracks.front().id;
        daily_preview_.clear();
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
                daily_preview_ += " / ";
            }
            daily_preview_ += names[i];
        }
        return daily_preview_;
    }

    void Pages::draw_bento_sleeve(ui::Ui &ui, std::pair<float, float> center, float size, float angle, std::string_view url, ui::Color top_c, ui::Color bot_c, bool ring) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect sr{center.first - size * 0.5f, center.second - size * 0.5f, size, size};
        const float rad = std::min(ring ? t.radius : t.radius_s(), size * 0.10f);
        const ui::Color sh = t.dark ? ui::Color{0, 0, 0, 0.36f} : t.text.with_alpha(0.10f);
        p.shadow({sr.x, sr.y + (ring ? 2.f : 1.5f), sr.w, sr.h}, rad, std::clamp(size * 0.075f, 3.5f, 8.f), sh, false, std::nullopt, angle);
        if (!url.empty()) {
            p.rect(sr, top_c.mix(t.elevated, 0.35f), rad, {}, 0, angle);
            cover(ui, sr, url, rad, {}, angle);
            p.rect(sr, {}, rad, t.dark ? white.with_alpha(0.16f) : t.elevated.with_alpha(0.85f), 1.f, angle);
            return;
        }
        p.gradient(sr, top_c, bot_c, rad, angle);
        p.rect(sr, {}, rad, t.dark ? white.with_alpha(0.12f) : t.surface_edge(2.4f), 1.f, angle);
        if (ring) {
            const Rect inner = sr.inset(size * 0.22f);
            p.rect(inner, {}, inner.w * 0.5f, white.with_alpha(t.dark ? 0.08f : 0.22f), 1.f, angle);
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
        const Rect btn_tall{r.x + 24.f, r.bottom() - 16.f - 40.f, 40.f, 40.f};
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
        const float title_y = std::round(std::lerp(card.y + std::floor((card.h - stack_h) * 0.5f), cal_tall.bottom() + 18.f, y_k));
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
            const float max_sleeve = std::min(card.h * 0.62f, std::max(46.f, (card.w - 178.f) * 0.44f));
            const float sleeve_s = std::clamp(max_sleeve, 46.f, 78.f);
            const float vd = sleeve_s * 0.90f;
            const float total_art_w = sleeve_s + vd * 0.68f + 12.f;
            const float art_gap = std::clamp(card.w * 0.055f, 16.f, 48.f);
            const float sleeve_x = btn_r.x - art_gap - total_art_w;
            const float sleeve_y = card.y + (card.h - sleeve_s) * 0.5f;
            text_right = std::lerp(btn_r.x - 14.f, sleeve_x - 12.f, art_a);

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
            p.shadow({sleeve.x, sleeve.y + 1.f, sleeve.w, sleeve.h}, srad, 3.5f, t.dark ? ui::Color{0, 0, 0, 0.28f} : t.text.with_alpha(0.055f));
            const float live_art = ui.anim(ui.id("hero-fm-live-art"), on_air && fm_track && !fm_track->cover.empty() ? 1.f : 0.f, 300.f);
            if (live_art < 0.99f) {
                Fade f(p, 1.f - live_art);
                const ui::Color paper = t.dark ? t.surface.mix(t.text, 0.11f) : t.surface;
                p.rect(sleeve, paper, srad);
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
        const float title_h = std::max(24.f, std::ceil(t.fs(title_fs) * 1.35f));
        const float sub_h = std::max(18.f, std::ceil(t.fs(type::caption) * 1.4f));
        const float top_y = card.y + (stacked ? 16.f : 18.f);
        ui.label({tx, top_y, tw, title_h}, title, t.style(title_fs, t.text, text::semibold));
        if (on_air && fm_track && !fm_track->title.empty()) {
            const auto track_line = fm_track->artist.empty() ? small_format<96>("{}", fm_track->title) : small_format<96>("{} · {}", fm_track->title, fm_track->artist);
            ui.label({tx, top_y + title_h + 3.f, tw, sub_h}, track_line, t.style(type::caption, t.text_dim));
        } else {
            ui.label({tx, top_y + title_h + 3.f, tw, sub_h}, lyren::tr("A station that learns your taste"), t.style(type::caption, t.text_dim));
        }

        // LIVE pill badge (20px tall, matching NEW badge height and bottom alignment across cards).
        const auto live_st = t.style(type::micro, playing ? t.accent : t.text_dim, text::semibold);
        const float live_tw = std::ceil(p.measure("LIVE", live_st));
        const Rect badge{tx, card.bottom() - (stacked ? 16.f : 18.f) - 20.f, live_tw + 30.f, 20.f};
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
        // Locked to the same 36px circle and 18px right axis as FM and Releases; glides smoothly between
        // bottom-right corner (wide/medium half-card) and vertically centered (narrow stacked row).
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
        // Acoustic radar rings + inertial sweep sector + center vinyl compass. In stacked row mode the compass
        // shifts cleanly left of the centered play button so waveforms never collide with it.
        const float art_a = smooth01((card.w - 165.f) / 30.f);
        float art_guard = btn_r.x - 14.f;
        if (art_a > 0.01f) {
            const float sc = std::clamp(std::min(card.h / 124.f, card.w / 220.f), 0.78f, std::lerp(1.02f, 0.84f, row_k));
            const float rcx_sq = card.right() - std::clamp(card.w * 0.28f, 52.f, 76.f);
            const float rcx_row = btn_r.x - 14.f - 50.f * sc;
            const float rcx = std::lerp(rcx_sq, rcx_row, row_k);
            const float rcy = card.y + card.h * std::lerp(0.46f, 0.50f, row_k);
            art_guard = std::lerp(btn_r.x - 14.f, rcx - std::lerp(28.f, 52.f, row_k) * sc - 8.f, art_a);

            // Smooth inertial angular sweep: accelerates on hover/play and coasts gently to rest without snapping.
            const float raw_dt = radar_at_ >= 0.0 ? std::max(0.f, static_cast<float>(ui.now - radar_at_)) : 0.f;
            radar_at_ = ui.now;
            const float target_v = t.motion > 0.f ? (playing ? 1.25f : visual_it.hovered ? 0.85f : 0.f) : 0.f;
            if (raw_dt > 0.f) {
                radar_speed_ += (target_v - radar_speed_) * (1.f - std::exp(-raw_dt * (target_v > radar_speed_ ? 8.f : 6.f)));
                if (target_v == 0.f && radar_speed_ < 0.01f) {
                    radar_speed_ = 0.f;
                }
                if (radar_speed_ > 0.f) {
                    radar_angle_ = std::fmod(radar_angle_ + radar_speed_ * std::min(raw_dt, 0.05f), 2.f * std::numbers::pi_v<float>);
                }
            }
            if (radar_speed_ > 0.f || target_v > 0.f) {
                ui.wake(ui.now + 0.033);
            }

            ui.push_clip(card);
            Fade art_fade(p, art_a);
            for (const auto &[rad, k] : std::array<std::pair<float, float>, 4>{{{24.f * sc, 1.0f}, {38.f * sc, 0.75f}, {52.f * sc, 0.52f}, {66.f * sc, 0.32f}}}) {
                p.rect({rcx - rad, rcy - rad, rad * 2.f, rad * 2.f}, {}, rad, t.text.with_alpha((t.dark ? 0.15f : 0.13f) * k * (1.f + 0.32f * hot)), 1.f);
            }
            static constexpr std::array<float, 6> wave_h{0.26f, 0.48f, 0.80f, 0.42f, 0.62f, 0.28f};
            draw_waveform_bars(p, {rcx - 54.f * sc, rcy - 10.f * sc, 28.f * sc, 20.f * sc}, wave_h, 1.8f, 2.2f * sc, t.text_dim.with_alpha(0.36f + 0.18f * hot));
            draw_waveform_bars(p, {rcx + 26.f * sc, rcy - 10.f * sc, 28.f * sc, 20.f * sc}, wave_h, 1.8f, 2.2f * sc, t.text_dim.with_alpha(0.36f + 0.18f * hot));

            constexpr float sector = 0.78f;
            const float gain = (t.dark ? 1.35f : 1.0f) * (1.f + 0.40f * hot);
            for (int b = 0; b < 8; ++b) {
                const float r_out = (23.f + static_cast<float>(b) * 4.2f) * sc;
                const float radial_fade = 1.f - static_cast<float>(b) * 0.085f;
                p.arc({rcx - r_out, rcy - r_out, r_out * 2.f, r_out * 2.f}, 4.6f * sc, radar_angle_, sector, t.accent.with_alpha(0.085f * radial_fade * gain));
                p.arc({rcx - r_out, rcy - r_out, r_out * 2.f, r_out * 2.f}, 4.6f * sc, radar_angle_ + sector * 0.52f, sector * 0.48f,
                      t.accent.with_alpha(0.075f * radial_fade * gain));
            }
            const float lead_a = radar_angle_ + sector;
            const float ray_r0 = 17.f * sc, ray_r1 = 54.f * sc, ray_len = ray_r1 - ray_r0, ray_rm = (ray_r0 + ray_r1) * 0.5f;
            const float rx = rcx + std::sin(lead_a) * ray_rm, ry = rcy - std::cos(lead_a) * ray_rm;
            p.rect({rx - 0.75f, ry - ray_len * 0.5f, 1.5f, ray_len}, t.accent.with_alpha(0.42f * gain), 0.75f, {}, 0, lead_a);

            const float cd = 34.f * sc;
            p.shadow({rcx - cd * 0.5f, rcy - cd * 0.5f + 1.5f, cd, cd}, cd * 0.5f, 4.f, t.dark ? ui::Color{0, 0, 0, 0.36f} : t.text.with_alpha(0.09f));
            p.rect({rcx - cd * 0.5f, rcy - cd * 0.5f, cd, cd}, ink, cd * 0.5f, t.dark ? white.with_alpha(0.24f) : ui::Color{0.2f, 0.2f, 0.2f, 0.75f}, 1.f);
            const float gr = 11.f * sc;
            p.rect({rcx - gr, rcy - gr, gr * 2.f, gr * 2.f}, {}, gr, white.with_alpha(0.10f), 1.f);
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
        hero_wrap_.clear();
        p.wrap_into(hero_wrap_, lyren::tr("Favorites and new discoveries"), sub_st.size, tw);
        const float sub_lh = std::max(18.f, std::ceil(sub_st.size * 1.45f));
        const size_t max_lines = std::min<size_t>(2, hero_wrap_.size());
        const float stack_h = title_h + 4.f + static_cast<float>(max_lines) * sub_lh;
        const float top_y = std::round(std::lerp(card.y + 18.f, card.y + (card.h - stack_h) * 0.5f, row_k));
        ui.label({tx, top_y, std::max(tw, card.w - pad_x * 2.f), title_h}, title, t.style(title_fs, t.text, text::semibold));
        for (size_t i = 0; i < max_lines; ++i) {
            ui.label({tx, top_y + title_h + 4.f + static_cast<float>(i) * sub_lh, tw, sub_lh}, hero_wrap_[i], sub_st);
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

        // Shared optical action rail: 36px circle, 18px right inset, smoothly aligned with FM and Radar.
        constexpr float btn_d = 36.f, right_pad = 18.f, bottom_pad = 16.f;
        const float disc_y = std::lerp(card.bottom() - bottom_pad - btn_d, card.y + (card.h - btn_d) * 0.5f, row_k);
        const Rect disc{card.right() - right_pad - btn_d, disc_y, btn_d, btn_d};

        // Fanned new-release covers + peeking vinyl, scaled generously with card room while clearing the chevron button.
        const float art_a = smooth01((card.w - 175.f) / 30.f);
        float art_guard = disc.x - 14.f;
        if (art_a > 0.01f) {
            const float ms_w = (card.w - std::lerp(108.f, 110.f, row_k)) * std::lerp(0.44f, 0.42f, row_k);
            const float ms_h = card.h * std::lerp(0.56f, 0.58f, row_k);
            const float ms = std::clamp(std::min(ms_w, ms_h), 44.f, 70.f);
            const float mx_sq = disc.x - ms * 0.56f - 5.f;
            const float my_sq = std::clamp(card.y + card.h * 0.42f, card.y + ms * 0.59f + 8.f, card.bottom() - ms * 0.59f - 8.f);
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
        hero_wrap_.clear();
        p.wrap_into(hero_wrap_, lyren::tr("Latest songs and albums"), sub_st.size, tw);
        const float sub_lh = std::max(18.f, std::ceil(sub_st.size * 1.45f));
        const size_t max_lines = std::min<size_t>(2, hero_wrap_.size());
        for (size_t i = 0; i < max_lines; ++i) {
            ui.label({tx, top_y + title_h + 3.f + static_cast<float>(i) * sub_lh, tw, sub_lh}, hero_wrap_[i], sub_st);
        }

        // NEW pill badge (20px tall; vertically centered with bottom-right chevron in half-cards, and aligned to
        // LIVE badge's 16px bottom padding in stacked row mode).
        const auto new_st = t.style(type::micro, t.accent, text::semibold);
        const float new_w = std::ceil(p.measure("NEW", new_st)) + 16.f;
        const float badge_y = std::lerp(disc.y + (disc.h - 20.f) * 0.5f, card.bottom() - 16.f - 20.f, row_k);
        const Rect badge{tx, badge_y, new_w, 20.f};
        p.rect(badge, t.accent.with_alpha(t.dark ? 0.22f : 0.14f), 6.f);
        ui.label(badge, "NEW", new_st, Align::center);

        const ui::Color disc_rest = bento_button_bg(t);
        const ui::Color disc_bg = disc_rest.mix(t.text, (t.dark ? 0.08f : 0.045f) * hot);
        const ui::Color disc_edge = t.surface_edge((t.dark ? 3.2f : 3.6f) + 2.2f * hot);
        p.rect(disc, disc_bg, disc.w * 0.5f, disc_edge, 1.25f);
        const Rect ic = ui::center(disc, 15.f, 15.f);
        const ui::Color ic_fg = (t.dark ? t.text.with_alpha(0.85f) : t.text.with_alpha(0.75f)).mix(t.text, hot);
        p.icon("chevron-right", {ic.x + 1.5f * hot, ic.y, ic.w, ic.h}, ic_fg);

        if (card_it.clicked) {
            browser_.open(Page::releases);
        }
    }

    void Pages::draw_dock_pill(ui::Ui &ui, ui::Id id, Rect r, Page page, std::string_view day, std::string_view icon, std::string_view title, std::string_view action,
                               bool show_action, bool icon_only) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const bool playable = action == "play-fill";
        const bool has_action = show_action && !icon_only;
        const Rect disc_base{r.right() - 30.f, r.y + (r.h - 24.f) * 0.5f, 24.f, 24.f};

        ui::Interaction btn_it;
        if (has_action && playable) {
            btn_it = ui.interact(ui::sub_id(id, 0xd0), disc_base);
        }
        const auto card_it = ui.interact(id, r);
        if (card_it.hovered || btn_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        ui::Interaction visual_it = card_it;
        visual_it.hovered |= btn_it.hovered;
        const auto [hot, down] = ui.feel(id, visual_it, pace::steady);
        const Rect pill = Rect{r.x, r.y - 0.5f * hot, r.w, r.h}.inset(down * 0.6f);
        const float radius = t.round(pill.h);
        const ui::Color paper = t.dark ? t.fill(0.90f + 0.45f * hot) : t.bg.mix(t.surface, 0.48f - 0.16f * hot);
        p.rect(pill, paper, radius);
        if (icon_only && card_it.hovered && !card_it.held) {
            ui.tooltip(id, pill, title);
        }

        const Rect emblem = icon_only ? ui::center(pill, 26.f, 26.f) : Rect{pill.x + 5.f, pill.y + (pill.h - 26.f) * 0.5f, 26.f, 26.f};
        const ui::Color emblem_rest = t.dark ? t.fill(1.25f) : t.surface;
        const ui::Color emblem_hot = t.dark ? t.accent.with_alpha(0.20f) : t.surface.mix(t.accent, 0.14f);
        p.rect(emblem, emblem_rest.mix(emblem_hot, hot), emblem.h * 0.5f);
        if (icon.empty()) {
            ui.label(emblem, day, {.size = std::min(t.fs(type::caption), emblem.h * 0.54f), .color = t.accent, .features = text::semibold | text::tabular_nums}, Align::center);
        } else {
            p.icon(icon, ui::center(emblem, 15.f, 15.f), t.text.with_alpha(0.78f).mix(t.accent, hot));
        }

        if (!icon_only) {
            const float tx = emblem.right() + 8.f;
            const float tw = std::max(0.f, pill.right() - tx - (has_action ? 36.f : 12.f));
            ui.label({tx, pill.y + (pill.h - 20.f) * 0.5f, tw, 20.f}, title, t.style(type::label, t.text, text::medium));
        }

        if (has_action) {
            const Rect disc{disc_base.x, disc_base.y - 0.5f * hot, disc_base.w, disc_base.h};
            if (playable) {
                const bool playing = is_hero_active(page) && playback_.playing();
                const bool loading = is_hero_loading(page);
                const float lit = std::max(hot, playing ? 1.f : 0.f);
                const ui::Color rest_bg = t.dark ? t.fill(1.25f) : t.surface;
                p.rect(disc, rest_bg.mix(t.accent, lit), disc.w * 0.5f, t.border.with_alpha(t.dark ? 0.f : 0.80f * (1.f - lit)), t.dark ? 0.f : 1.f);
                const ui::Color fg = (t.dark ? t.text_dim : t.text.with_alpha(0.75f)).mix(t.on_accent(), lit);
                if (loading) {
                    ui.spinner(ui::center(disc, 12.f, 12.f), fg, 1.8f);
                } else {
                    p.icon(playing ? "pause-fill" : "play-fill", ui::center(disc, 12.f, 12.f), fg);
                }
            } else {
                const Rect ic = ui::center(disc, 14.f, 14.f);
                p.icon(action, {ic.x + 1.5f * hot, ic.y, ic.w, ic.h}, t.text_dim.mix(t.text, hot));
            }
        }

        if (btn_it.clicked) {
            play_hero(page);
        } else if (card_it.clicked) {
            browser_.open(page);
        }
    }

    float Pages::special_hue(Page page) {
        switch (page) {
            case Page::liked:
                return 0.97f;
            case Page::recent:
                return 0.72f;
            case Page::pinned:
                return 0.52f;
            case Page::cloud:
                return 0.58f;
            default:
                return 0.98f;
        }
    }

    float Pages::hue(ui::Ui &ui) {
        const auto &route = browser_.route();
        const float size = 148 * ui.painter().scale();
        if (route.page == Page::playlist || route.page == Page::local_playlist || route.page == Page::album || route.page == Page::similar) {
            return cover_hue(route.card.cover, size);
        }
        if (route.page == Page::liked) {
            const auto *pl = route.list ? route.list->playlist.get() : nullptr;
            const std::string_view art = pl && !pl->cover.empty()                    ? std::string_view(pl->cover)
                                         : !shelf().liked.cover.empty()              ? std::string_view(shelf().liked.cover)
                                         : route.list && !route.list->tracks.empty() ? std::string_view(route.list->tracks.front().cover)
                                                                                     : std::string_view{};
            return art.empty() ? -1.f : cover_hue(art, size);
        }
        if (route.page == Page::artist && route.artist && route.artist->info) {
            return cover_hue(route.artist->info->avatar, size);
        }
        return -1;
    }

    float Pages::wash_scale(ui::Ui &ui) const {
        const Page page = browser_.route().page;
        if (page == Page::playlist || page == Page::local_playlist || page == Page::album) {
            return 1.f - smooth01(ui.scroll_offset(scroll_id(ui, "tracks")) / 180.f);
        }
        if (page == Page::artist) {
            return 1.f - smooth01(ui.scroll_offset(scroll_id(ui, "artist")) / 180.f);
        }
        return 1.f;
    }

    Pages::CoverMorph Pages::resolve_cover_morph(ui::Ui &ui, Page page, Rect cov, float dest_radius) const {
        CoverMorph m{.rect = cov, .radius = dest_radius};
        if (page != Page::playlist && page != Page::local_playlist && page != Page::album && page != Page::artist) {
            return m;
        }
        const auto &orig = browser_.cover_origin();
        if (orig.serial != browser_.route().serial || orig.w <= 0.f || (ui.now - orig.at) > 0.5) {
            return m;
        }
        m.active = true;
        m.k = ui.progress(orig.at, 280.f, ease::emphasized);
        // Shell::page already fades the entering sheet; keep header settle subtle without double-zeroing early frames.
        m.text_in = ui.progress(orig.at, 240.f, ease::emphasized);
        m.act_in = ui.progress(orig.at + 0.012, 240.f, ease::emphasized);
        if (m.k < 1.f) {
            const Rect from{orig.x, orig.y, orig.w, orig.h};
            const Rect settled{cov.x - shell_.page_dx(), cov.y, cov.w, cov.h};
            m.rect = mix(from, settled, m.k);
            const float from_r = orig.round ? from.w * 0.5f : ui.theme().radius;
            m.radius = std::lerp(from_r, dest_radius, m.k);
        }
        return m;
    }

    void Pages::draw_detail_sticky_bar(ui::Ui &ui, Rect r, Rect frame, Rect scroll_clip, float pinned, std::string_view art_url, bool round_art, std::string_view placeholder,
                                       std::string_view title, const std::vector<Track> &tracks) {
        if (pinned <= 0.01f) {
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const float corner = t.radius_sheet();
        ui.push_clip({scroll_clip.x, scroll_clip.y, scroll_clip.w, sticky_bar_h});
        p.rect({scroll_clip.x, scroll_clip.y, scroll_clip.w, std::max(sticky_bar_h, corner * 2.f)}, t.surface.with_alpha(pinned), {corner, corner, 0, 0});
        {
            Fade f(p, pinned);
            ui::Enabled live(ui, pinned >= 0.5f, 1.f);
            const float dy = (1.f - pinned) * 6.f;
            const Rect mini_cov{frame.x, r.y + (sticky_bar_h - 28.f) * 0.5f + dy, 28.f, 28.f};
            cover(ui, mini_cov, art_url, round_art ? 14.f : std::min(6.f, t.radius_s()), placeholder);
            float right = frame.right();
            if (!tracks.empty()) {
                const Rect play_r{right - 30.f, r.y + (sticky_bar_h - 30.f) * 0.5f + dy, 30.f, 30.f};
                const ui::Id play_id = ui.id("sticky-play");
                if (play_morph_button(ui, play_id, play_r, false, 13.f, true)) {
                    playback_.play_all(tracks, false);
                }
                if (ui.hovering(play_r) && !ui.input().left_down) {
                    ui.tooltip(play_id, play_r, lyren::tr("Play all"));
                }
                right = play_r.x - 12.f;
            }
            const float tx = mini_cov.right() + 10.f;
            ui.label({tx, r.y + dy, std::max(0.f, right - tx), sticky_bar_h}, title, t.style(type::heading, t.text, text::semibold));
        }
        ui.pop_clip();
        const float x0 = std::lerp(frame.x, scroll_clip.x, pinned);
        const float x1 = std::lerp(frame.right(), scroll_clip.right(), pinned);
        p.rect({x0, r.y + sticky_bar_h - 1.f, std::max(0.f, x1 - x0), 1.f}, t.line(pinned));
    }

    void Pages::capture_grid_card(ui::Ui &ui, Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round) {
        if (index < 0 || static_cast<size_t>(index) >= cards.size()) {
            last_card_cov_ = {};
            return;
        }
        const auto idx = static_cast<size_t>(index);
        const auto ucols = static_cast<size_t>(CardGrid::columns(grid_r.w, round ? 130.f : 150.f));
        const float count = ui.spring_value(ui::sub_id(id, 0xc0), static_cast<float>(ucols));
        const float cw = (grid_r.w + CardGrid::gap) / count - CardGrid::gap;
        const float ch = cw + CardGrid::caption;
        ui.push_id(id);
        const ui::Id base = item_id(ui, cards[idx]);
        uint64_t occ = 0;
        for (size_t k = 0; k < idx; ++k) {
            if (item_id(ui, cards[k]) == base) {
                ++occ;
            }
        }
        const ui::Id item = occ == 0 ? base : ui::sub_id(base, occ);
        ui.pop_id();
        const float col = ui.spring_value(ui::sub_id(item, 0xc0), static_cast<float>(idx % ucols));
        const float row = ui.spring_value(ui::sub_id(item, 0xc1), static_cast<float>(idx / ucols));
        last_card_cov_ = {grid_r.x + col * (cw + CardGrid::gap), grid_r.y + row * (ch + CardGrid::gap), cw, cw};
        last_card_round_ = round;
    }

    void Pages::open_captured_card(const Card &card) {
        const Rect cov = std::exchange(last_card_cov_, Rect{});
        if (cov.w > 0.f) {
            browser_.open_card(card, cov.x, cov.y, cov.w, cov.h, last_card_round_);
        } else {
            browser_.open(card);
        }
    }

    void Pages::open_grid_card(ui::Ui &ui, Rect grid_r, ui::Id id, std::span<const Card> cards, int index, bool round) {
        if (index >= 0 && static_cast<size_t>(index) < cards.size()) {
            capture_grid_card(ui, grid_r, id, cards, index, round);
            open_captured_card(cards[static_cast<size_t>(index)]);
        }
    }

    void Pages::release_cache(Page active) {
        if (active != Page::stats) {
            stats_cache_ = {};
            stats_tracks_.clear();
            stats_tracks_.shrink_to_fit();
            stats_cached_range_ = -1;
        }
        if (active != Page::local_playlist) {
            local_pl_tracks_.clear();
            local_pl_tracks_.shrink_to_fit();
            local_pl_id_.clear();
            local_pl_serial_ = 0;
        }
    }

    void Pages::draw(ui::Ui &ui, Rect r) {
        auto &route = browser_.route();
        switch (route.page) {
            case Page::local:
                return local_page(ui, r);
            case Page::recommend:
                return recommend_page(ui, r);
            case Page::toplist:
                return toplist_page(ui, r);
            case Page::square:
                return square_page(ui, r);
            case Page::fm:
                return fm_page(ui, r);
            case Page::releases:
                return releases_page(ui, r);
            case Page::collection:
                return collection_page(ui, r);
            case Page::dislikes:
                return dislikes_page(ui, r);
            case Page::stats:
                return stats_page(ui, r);
            case Page::search:
                return search_page(ui, r);
            case Page::artist:
                if (route.artist) {
                    return artist_page(ui, r);
                }
                page_status(ui, r, true, "", false);
                return;
            default:
                break;
        }
        if (route.page == Page::local_playlist) {
            const uint64_t serial = env_.store ? env_.store->playlists_serial() : 0;
            if (local_pl_id_ != route.card.id || local_pl_serial_ != serial) {
                local_pl_id_ = route.card.id;
                local_pl_serial_ = serial;
                local_pl_tracks_ = local_playlists_.tracks(route.card.id);
                if (auto fresh = local_playlists_.card(route.card.id)) {
                    route.card = std::move(*fresh);
                }
            }
            return list_page(ui, r, local_pl_tracks_, false, "", browser_.entered);
        }
        if (route.page == Page::pinned) {
            return list_page(ui, r, pins_.tracks(), false, "", browser_.entered);
        }
        // What played on this device is at hand; cloud recent plays live on the platform shelf.
        if (route.page == Page::recent) {
            if (shelf().recent_tab == 0 || !signed_in()) {
                const auto &played = playback_.history(browser_.active(), browser_.active_key().instance);
                return list_page(ui, r, played, false, "", std::max(browser_.entered, browser_.tab_since));
            }
            const auto &recent = shelf().recent_plays;
            return list_page(ui, r, recent.tracks, recent.loading, recent.error, std::max(recent.since, browser_.tab_since));
        }
        // No list yet: the account is still loading, or the page waits for a login.
        if (!route.list) {
            static const std::vector<Track> none;
            const std::string_view failed = route.page == Page::liked ? shelf().error : std::string_view{};
            return list_page(ui, r, none, failed.empty(), failed, browser_.tab_since);
        }
        Browser::TrackList &list = *route.list;
        list_page(ui, r, list.tracks, list.loading, list.error, std::max(list.since, browser_.tab_since));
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
            std::string_view id, big, badge, title, icon, action;
        };
        std::inplace_vector<Hero, 4> heroes;
        const auto today = browser_.today();
        const auto day = small_format<8>("{:02}", static_cast<unsigned>(today.day()));
        const std::string_view month_lbl = month_short(today.month());
        if (features.daily.songs) {
            heroes.push_back({Page::daily, "hero-daily", day, month_lbl, "Daily mix", {}, "play-fill"});
        }
        if (browser_.supports(Page::fm, active_key.source, active_key.instance)) {
            heroes.push_back({Page::fm, "hero-fm", {}, {}, provider().radio_title, "radio", "play-fill"});
        }
        if (features.radar) {
            heroes.push_back({Page::radar, "hero-radar", {}, {}, "Radar", "radio", "play-fill"});
        }
        if (browser_.supports(Page::releases, active_key.source, active_key.instance)) {
            heroes.push_back({Page::releases, "hero-releases", {}, {}, "New releases", "disc-3", "chevron-right"});
        }
        const int hero_count = static_cast<int>(heroes.size());
        const Rect body = page_frame(r);
        const CardGrid daily_grid(ui, ui.id("daily-cards"), body.w);
        const CardGrid g(ui, ui.id("rec-cards"), body.w);
        constexpr float top_pad = 28.f, title_h = 74.f, gap = 14.f, after_heroes = 28.f;
        constexpr float dock_h = metrics::sticky_h, pill_h = 36.f, pill_gap = 10.f, pill_pad_y = (dock_h - pill_h) * 0.5f;
        const float fs_k = std::clamp(t.font_size / 14.f, 1.f, 1.45f);

        // Hysteresis prevents layout thrashing near sidebar-fold breakpoints; two-phase reflow (horizontal then
        // vertical when expanding, vertical then horizontal when collapsing) glides all Bento cards and playlists
        // below without mid-flight overlap.
        const uint64_t visit = browser_.route().serial;
        const bool reset_bento = bento_visit_ != visit || bento_count_ != hero_count;
        if (reset_bento) {
            bento_visit_ = visit;
            bento_count_ = hero_count;
            bento_mode_ = -1;
            bento_from_mode_ = -1;
            bento_since_ = -10.0;
        }
        const int prev_mode = bento_mode_;
        auto resolve_mode = [&](float wide_bp, float med_bp) {
            if (bento_mode_ < 0) {
                bento_mode_ = body.w >= wide_bp ? 2 : (med_bp > 0.f && body.w >= med_bp ? 1 : 0);
                return bento_mode_;
            }
            if (bento_mode_ == 2 && body.w < wide_bp - 16.f) {
                bento_mode_ = (med_bp > 0.f && body.w >= med_bp) ? 1 : 0;
            } else if (bento_mode_ == 1) {
                if (body.w >= wide_bp + 16.f) {
                    bento_mode_ = 2;
                } else if (body.w < med_bp - 16.f) {
                    bento_mode_ = 0;
                }
            } else if (bento_mode_ == 0) {
                if (body.w >= wide_bp + 16.f) {
                    bento_mode_ = 2;
                } else if (med_bp > 0.f && body.w >= med_bp + 16.f) {
                    bento_mode_ = 1;
                }
            }
            return bento_mode_;
        };

        // Compute responsive Bento geometry in scroll-independent local coordinates relative to (body.x, bento_top).
        std::array<Rect, 4> bento_target{};
        float target_bento_h = 0.f;
        int mode = 0;
        if (hero_count == 4) {
            mode = resolve_mode(796.f, 500.f);
            if (mode == 2) {
                target_bento_h = std::round(264.f * fs_k);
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
                target_bento_h = std::round(256.f * fs_k);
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
            bento_from_mode_ = mode;
            bento_from_ = bento_cur_ = bento_target;
            bento_h_from_ = bento_h_cur_ = target_bento_h;
        } else if (mode != prev_mode) {
            bento_from_mode_ = prev_mode;
            bento_from_ = bento_cur_;
            bento_h_from_ = bento_h_cur_;
            bento_since_ = ui.now;
        }
        const float morph_k = hero_count ? ui.progress(bento_since_, 240.f, ease::linear) : 1.f;
        if (morph_k < 1.f) {
            const bool expanding = mode > bento_from_mode_;
            const float lead = ease::emphasized(std::clamp(morph_k / 0.50f, 0.f, 1.f));
            const float follow = ease::standard(std::clamp((morph_k - 0.30f) / 0.70f, 0.f, 1.f));
            const float kx = expanding ? lead : follow;
            const float ky = expanding ? follow : lead;
            for (int i = 0; i < hero_count; ++i) {
                const auto idx = static_cast<size_t>(i);
                bento_cur_[idx] = {
                    std::lerp(bento_from_[idx].x, bento_target[idx].x, kx),
                    std::lerp(bento_from_[idx].y, bento_target[idx].y, ky),
                    std::lerp(bento_from_[idx].w, bento_target[idx].w, kx),
                    std::lerp(bento_from_[idx].h, bento_target[idx].h, ky),
                };
            }
            bento_h_cur_ = std::lerp(bento_h_from_, target_bento_h, ky);
        } else {
            bento_cur_ = bento_target;
            bento_h_cur_ = target_bento_h;
        }
        const auto &bento_rel = bento_cur_;
        const float bento_h = hero_count ? bento_h_cur_ : 0.f;

        const float heroes_h = hero_count ? bento_h + after_heroes : 0.f;
        const float daily_h = lib.daily_lists.empty() ? 0.f : 42.f + daily_grid.height(lib.daily_lists.size()) + 36.f;
        const float content = top_pad + title_h + heroes_h + daily_h + 42.f + std::max(g.height(lib.recommended.cards.size()), 120.f) + 32.f;
        const ui::Id scroll = ui.id("recommend");
        const float off = ui.begin_scroll(scroll, r, content);
        const Rect clip = ui.clip();
        const float corner = t.radius_sheet();

        // Gentle full-header wash dissolves as the page scrolls; kept restrained so every dark and light scheme
        // preserves its own surface temperature even under vivid cover-derived auto-accents.
        if (const float wash_a = 1.f - smooth01(off / 220.f); wash_a > 0.01f) {
            const float wash_h = std::max(280.f, top_pad + title_h + bento_h + 36.f);
            const float strength = t.dark ? (t.neutral_accent ? 0.025f : 0.042f) : (t.neutral_accent ? 0.010f : 0.016f);
            p.gradient({clip.x, clip.y, clip.w, wash_h}, t.accent.with_alpha(strength * wash_a), t.accent.with_alpha(0), corner);
        }

        std::array<std::string_view, 4> titles{};
        std::array<Rect, 4> dock_rects{};
        bool dock_action = true, dock_icon_only = false;
        if (hero_count) {
            const auto dock_title_style = t.style(type::label, t.text, text::medium);
            std::array<float, 4> title_ws{};
            float sum_full = 0.f, sum_compact = 0.f;
            for (int i = 0; i < hero_count; ++i) {
                const auto idx = static_cast<size_t>(i);
                titles[idx] = lyren::tr(heroes[idx].title);
                title_ws[idx] = std::ceil(p.measure(titles[idx], dock_title_style)) + 1.f;
                sum_full += title_ws[idx] + 81.f;
                sum_compact += title_ws[idx] + 55.f;
            }
            const float gaps_w = hero_count > 1 ? pill_gap * static_cast<float>(hero_count - 1) : 0.f;
            dock_action = sum_full + gaps_w <= body.w;
            const bool dock_natural = dock_action || (sum_compact + gaps_w <= body.w);
            const float each_w = (body.w - gaps_w) / static_cast<float>(hero_count);
            dock_icon_only = !dock_natural && each_w < 84.f;
            float dx = body.x;
            for (int i = 0; i < hero_count; ++i) {
                const auto idx = static_cast<size_t>(i);
                const float w = dock_action ? title_ws[idx] + 81.f : dock_natural ? title_ws[idx] + 55.f : each_w;
                dock_rects[idx] = {dx, r.y + pill_pad_y, w, pill_h};
                dx += w + pill_gap;
            }
        }

        // Docked quick-access pill bar glides in only after the Bento block has cleared the top of the viewport.
        // Laid out before scrolled content (so it takes clicks first) and raised above it after so mid-scroll frames
        // never slice or overlap the pinned bar.
        const float bento_end = top_pad + title_h + bento_h;
        const float dock_start = hero_count ? std::max(0.f, bento_end - 24.f) : 0.f;
        const float pinned = hero_count ? smooth01((off - dock_start) / 40.f) : 0.f;
        const size_t dock_from = p.mark();

        if (hero_count && pinned > 0.01f) {
            ui.push_clip({clip.x, clip.y, clip.w, dock_h});
            p.rect({clip.x, clip.y, clip.w, std::max(dock_h, corner * 2.f)}, t.surface.with_alpha(pinned), {corner, corner, 0, 0});
            {
                ui::Enabled live(ui, pinned >= 0.5f, 1.f);
                for (int i = 0; i < hero_count; ++i) {
                    const auto idx = static_cast<size_t>(i);
                    const auto &entry = heroes[idx];
                    const float lag = static_cast<float>(i) * 0.06f;
                    const float pill_k = smooth01((pinned - lag) / std::max(0.2f, 1.f - lag));
                    if (pill_k <= 0.01f) {
                        continue;
                    }
                    Fade f(p, pill_k);
                    const Rect dr{dock_rects[idx].x, dock_rects[idx].y - (1.f - pill_k) * 8.f, dock_rects[idx].w, dock_rects[idx].h};
                    draw_dock_pill(ui, ui::sub_id(ui.id(entry.id), 0x70), dr, entry.page, entry.big, entry.icon, titles[idx], entry.action, dock_action, dock_icon_only);
                }
            }
            ui.pop_clip();
            const float x0 = std::lerp(body.x, clip.x, pinned);
            const float x1 = std::lerp(body.right(), clip.right(), pinned);
            p.rect({x0, r.y + dock_h - 1.f, std::max(0.f, x1 - x0), 1.f}, t.line(pinned));
        }
        const size_t dock_to = p.mark();

        // Once the sticky bar is active, clip scrolled content below dock_h so hidden cards cannot steal clicks.
        const float cut_y = pinned >= 0.5f ? r.y + dock_h : r.y;
        ui.push_clip({clip.x, cut_y, clip.w, std::max(0.f, clip.bottom() - cut_y)});

        float y = r.y + top_pad - off;
        // Page title and greeting dissolve cleanly before reaching the top clip edge so glyphs are never sliced.
        const float title_a = 1.f - smooth01((off - 4.f) / 30.f);
        const float sub_a = 1.f - smooth01((off - 36.f) / 34.f);
        if (y + title_h > cut_y && y < clip.bottom()) {
            if (title_a > 0.01f) {
                Fade tf(p, title_a);
                ui.label({body.x, y, body.w, 38.f}, lyren::tr("For you"), t.style(type::display, t.text, text::semibold));
            }
            if (sub_a > 0.01f) {
                Fade sf(p, sub_a);
                subtitle_.clear();
                auto out = std::back_inserter(subtitle_);
                std::format_to(out, "{}, ", std::string_view(date_label(today)));
                if (lib.account) {
                    std::vformat_to(out, lyren::tr("Picked for you, {}"), std::make_format_args(lib.account->name));
                } else {
                    subtitle_.append(lyren::tr("Picked for you"));
                }
                const auto sub_st = t.style(type::label, t.text_dim);
                const float sub_w = std::min(std::ceil(p.measure(subtitle_, sub_st)) + 1.f, std::max(0.f, body.w - 24.f));
                ui.label({body.x, y + 42.f, sub_w, 20.f}, subtitle_, sub_st);
                if (sub_w + 22.f <= body.w) {
                    const ui::Color wave_c = playback_.playing() ? t.accent.with_alpha(0.72f) : t.faint();
                    p.icon("audio-lines", {body.x + sub_w + 8.f, y + 45.f, 14.f, 14.f}, wave_c);
                }
            }
        }
        y += title_h;

        // Editorial Bento hero section (dissolves cleanly right before the sticky dock fades in).
        const float bento_out = hero_count ? 1.f - smooth01((off - std::max(0.f, dock_start - 16.f)) / 24.f) : 0.f;
        if (hero_count && bento_out > 0.01f && y + bento_h > cut_y && y < clip.bottom()) {
            Fade out_fade(p, bento_out);
            const auto *daily_list = features.daily.songs ? browser_.peek_built_in(Page::daily) : nullptr;
            std::inplace_vector<std::string_view, 3> daily_covers;
            auto add_daily_cover = [&](std::string_view url) {
                if (!url.empty() && daily_covers.size() < daily_covers.capacity() && !std::ranges::contains(daily_covers, url)) {
                    daily_covers.push_back(url);
                }
            };
            if (daily_list) {
                for (size_t i = 0; i < daily_list->tracks.size() && i < 24 && daily_covers.size() < 3; ++i) {
                    add_daily_cover(daily_list->tracks[i].cover);
                }
            }
            for (size_t i = 0; i < lib.daily_lists.size() && daily_covers.size() < 3; ++i) {
                add_daily_cover(lib.daily_lists[i].cover);
            }
            for (size_t i = 0; i < lib.recommended.cards.size() && daily_covers.size() < 3; ++i) {
                add_daily_cover(lib.recommended.cards[i].cover);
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
                if (cr.bottom() < cut_y || cr.y > clip.bottom()) {
                    continue;
                }
                const bool stacked = mode == 0 || (hero_count == 3 && mode == 2 && i > 0);
                switch (entry.page) {
                    case Page::daily:
                        draw_bento_daily(ui, cr, entry.big, entry.badge, titles[idx], daily_list, daily_covers, stacked);
                        break;
                    case Page::fm:
                        draw_bento_fm(ui, cr, titles[idx], stacked);
                        break;
                    case Page::radar:
                        draw_bento_radar(ui, cr, titles[idx], stacked);
                        break;
                    case Page::releases:
                        draw_bento_releases(ui, cr, titles[idx], release_covers, stacked);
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
            if (int i = card_grid(ui, daily_r, ui.id("daily-cards"), lib.daily_lists, false, std::max(browser_.entered + 0.06, lib.daily_since)); i >= 0) {
                open_grid_card(ui, daily_r, ui.id("daily-cards"), lib.daily_lists, i, false);
            }
            y += daily_h;
        }
        const Listing &res = lib.recommended;
        section_heading(ui, body.x, y, body.w, lyren::tr("Recommended playlists"), res.cards.empty() ? SmallText<24>{} : int_text(res.cards.size()));
        y += 42.f;
        if (!page_status(ui, {body.x, y, body.w, std::max(120.f, r.bottom() - y)}, res.loading && res.cards.empty(), res.error, false, Placeholder::cards)) {
            const Rect rec_r{body.x, y, body.w, 0.f};
            if (int i = card_grid(ui, rec_r, ui.id("rec-cards"), res.cards, false, std::max(browser_.entered + 0.06, res.since)); i >= 0) {
                open_grid_card(ui, rec_r, ui.id("rec-cards"), res.cards, i, false);
            }
        }
        ui.pop_clip();
        if (dock_to > dock_from) {
            p.raise(dock_from, dock_to);
        }
        ui.end_scroll();
    }

    void Pages::toplist_page(ui::Ui &ui, Rect r) {
        const Listing &res = shelf().toplists;
        const Rect body = page_frame(r);
        const CardGrid g(ui, ui.id("top-cards"), body.w);
        const float off = ui.begin_scroll(ui.id("toplists"), r, 28 + 82 + g.height(res.cards.size()) + 32);
        const float y = r.y + 28 - off;
        page_title(ui, body, y, lyren::tr("Charts"), lyren::tr("Official charts, updated daily or weekly"));
        if (!page_status(ui, {body.x, y + 82, body.w, r.bottom() - y - 82}, res.loading, res.error, false, Placeholder::cards)) {
            const Rect top_r{body.x, y + 82, body.w, 0};
            if (int i = card_grid(ui, top_r, ui.id("top-cards"), res.cards, false, std::max(browser_.entered + 0.04, res.since)); i >= 0) {
                open_grid_card(ui, top_r, ui.id("top-cards"), res.cards, i, false);
            }
        }
        ui.end_scroll();
    }

    void Pages::square_page(ui::Ui &ui, Rect r) {
        if (browser_.active() == Source::subsonic && !signed_in()) {
            const Rect body = page_frame(r);
            page_title(ui, body, r.y + 28, lyren::tr("Browse"), lyren::tr(env_.source_name(browser_.active_key())));
            page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", true);
            return;
        }
        auto &lib = shelf();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        const CardGrid g(ui, ui.id("square-cards"), body.w);
        constexpr float chips_y = 82, grid_y = chips_y + 52;
        const float content = 28 + grid_y + std::max(g.height(lib.square.cards.size()), 120.f) + (lib.square.more() ? 64 : 32);
        const float off = ui.begin_scroll(ui.id("square"), r, content);
        const float y = r.y + 28 - off;
        page_title(ui, body, y, lyren::tr("Browse"), lyren::tr("Explore playlists by category"));

        // The popular categories as far as they fit, the picked one among them, the rest behind More categories.
        const Category all;
        std::vector<const Category *> categories{&all};
        if (!lib.category.id.empty() && std::ranges::find(lib.categories.hot, lib.category.id, &Category::id) == lib.categories.hot.end()) {
            categories.push_back(&lib.category);
        }
        for (const auto &category : lib.categories.hot) {
            categories.push_back(&category);
        }
        const bool can_sort = provider().capabilities.square_sort;
        const std::array<std::string_view, 2> sort_labels{lyren::tr("Popular"), lyren::tr("Newest")};
        float sort_w = 0.f;
        if (can_sort && body.w >= 360.f) {
            const auto sst = t.style(type::label, {}, text::medium);
            sort_w = std::ceil(ui.painter().measure(sort_labels[0], sst)) + std::ceil(ui.painter().measure(sort_labels[1], sst)) + 44.f;
            int sort_idx = lib.square_newest ? 1 : 0;
            if (ui.segmented(ui.id("square-sort"), {body.right() - sort_w, y + chips_y, sort_w, 30.f}, sort_labels, sort_idx, true)) {
                library_.set_square_sort(browser_.active_key(), sort_idx == 1);
            }
        }
        const float chips_right = sort_w > 0.f ? body.right() - sort_w - 12.f : body.right();

        float x = body.x;
        const float more_w = lib.categories.groups.empty() ? 0 : ui.chip_width(lyren::tr("More categories"), true);
        const Category *picked = nullptr;
        ui.push_id(ui.id("square-chips"));
        for (const Category *category : categories) {
            const auto name = category->id.empty() ? lyren::tr("All") : std::string_view(category->name);
            const float w = ui.chip_width(name);
            if (x + w + 8 + more_w > chips_right) {
                break;
            }
            if (ui.chip(ui.id(category->id), {x, y + chips_y, w, 30}, name, category->id == lib.category.id)) {
                picked = category;
            }
            x += w + 8;
        }
        if (more_w > 0 && ui.chip(ui.id("more-categories"), {x, y + chips_y, more_w, 30}, lyren::tr("More categories"), false, "chevron-down")) {
            ui.open_modal(600, 480, [this](ui::Ui &u, Rect m) {
                categories_modal(u, m);
            });
        }
        ui.pop_id();
        if (picked) {
            library_.set_category(browser_.active_key(), *picked);
        }

        const float gy = y + grid_y;
        if (!page_status(ui, {body.x, gy, body.w, std::max(120.f, r.bottom() - gy)}, lib.square.loading && lib.square.cards.empty(),
                         lib.square.cards.empty() ? lib.square.error : std::string_view{}, false, Placeholder::cards)) {
            const double since = std::max({browser_.entered + 0.04, lib.square_since, lib.square.since});
            const Rect sq_r{body.x, gy, body.w, 0};
            if (int i = card_grid(ui, sq_r, ui.id("square-cards"), lib.square.cards, false, since); i >= 0) {
                open_grid_card(ui, sq_r, ui.id("square-cards"), lib.square.cards, i, false);
            }
            const float end = gy + g.height(lib.square.cards.size());
            if (lib.square.loading) {
                ui.spinner(ui::center({body.x, end, body.w, 64}, 20, 20), t.text_dim, 2);
            } else if (end < r.bottom() + 400) {
                library_.load_square(browser_.active_key());
            }
        }
        ui.end_scroll();
    }

    void Pages::fm_page(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        const auto &t = ui.theme();
        const Rect frame = page_frame(r);
        page_title(ui, frame, r.y + 28, lyren::tr(provider().radio_title), lyren::tr("Tuned to what you play"));
        const auto &modes = provider().radio_modes;
        float below_y = r.y + 94;
        if (!modes.empty() && signed_in()) {
            const int cur_mode = std::clamp(lib.radio_mode, 0, static_cast<int>(modes.size()) - 1);
            float modes_w = 0;
            for (size_t i = 0; i < modes.size(); ++i) {
                modes_w += ui.chip_width(lyren::tr(modes[i].label)) + (i ? 6.f : 0.f);
            }
            const float bar_y = r.y + 96;
            if (modes_w <= frame.w) {
                float cx = frame.x;
                ui.push_id(ui.id("fm-modes"));
                for (size_t i = 0; i < modes.size(); ++i) {
                    const auto lbl = lyren::tr(modes[i].label);
                    const float cw = ui.chip_width(lbl);
                    if (ui.chip(ui.id(static_cast<uint64_t>(i)), {cx, bar_y, cw, 28}, lbl, static_cast<int>(i) == cur_mode)) {
                        library_.set_radio_mode(browser_.active_key(), static_cast<int>(i), playback_.radio(browser_.active_key()));
                    }
                    cx += cw + 6;
                }
                ui.pop_id();
            } else {
                const auto cur_lbl = lyren::tr(modes[static_cast<size_t>(cur_mode)].label);
                const float cw = std::min(ui.chip_width(cur_lbl, true), frame.w);
                const Rect pill{frame.x, bar_y, cw, 28};
                if (ui.chip(ui.id("fm-mode-menu"), pill, cur_lbl, true, "chevron-down")) {
                    std::vector<ui::MenuItem> items;
                    items.reserve(modes.size());
                    for (size_t i = 0; i < modes.size(); ++i) {
                        items.push_back({.label = std::string(lyren::tr(modes[i].label)),
                                         .action =
                                             [this, i] {
                                                 library_.set_radio_mode(browser_.active_key(), static_cast<int>(i), playback_.radio(browser_.active_key()));
                                             },
                                         .checked = static_cast<int>(i) == cur_mode});
                    }
                    ui.open_menu(pill.x, pill.bottom() + 6, std::move(items));
                }
            }
            below_y = r.y + 134;
        }
        const Rect below{r.x, below_y, r.w, std::max(0.f, r.bottom() - below_y)};
        if (page_status(ui, below, lib.radio_loading && lib.radio.empty(), lib.radio.empty() ? lib.radio_error : std::string_view{}, !signed_in())) {
            return;
        }
        if (lib.radio.empty()) {
            return;
        }
        lib.radio_pos = std::min(lib.radio_pos, static_cast<int>(lib.radio.size()) - 1);
        const Track &track = lib.radio[static_cast<size_t>(lib.radio_pos)];
        const bool on_air = playback_.radio(browser_.active_key()) && playback_.is_current(track);
        const bool active = on_air && playback_.playing();
        const bool can_dislike = provider().capabilities.radio_dislike;
        const bool can_like = provider(track).capabilities.likes;
        const bool has_upcoming = static_cast<size_t>(lib.radio_pos + 1) < lib.radio.size();

        // Hysteresis keeps resizing near the breakpoint from flipping between stacked and side-by-side layouts.
        if (below.h < 352.f && r.w >= 472.f) {
            fm_wide_ = true;
        } else if (below.h > 368.f || r.w < 448.f) {
            fm_wide_ = false;
        }
        const float wide_k = ui.spring(ui.id("fm-wide"), fm_wide_ ? 1.f : 0.f, 380.f);
        const float compact_k = ui.spring(ui.id("fm-compact"), below.h < 360.f ? 1.f : 0.f, 320.f);

        struct FmLayout {
            Rect cov, title, sub, next_label, play, like, dislike, next;
            bool has_next = false;
        };

        auto make_wide = [&] {
            FmLayout l;
            const float art = std::clamp(std::min(below.h - 36.f, r.w * 0.34f), 96.f, 200.f);
            constexpr float gap = 28.f;
            const float info_w = std::clamp(r.w - art - gap - 64.f, 180.f, 340.f);
            l.has_next = has_upcoming && below.h >= 172.f;
            const float info_h = l.has_next ? 142.f : 114.f;
            const float group_h = std::max(art, info_h);
            const Rect group = ui::center(below, art + gap + info_w, group_h);
            l.cov = {group.x, group.y + (group_h - art) / 2, art, art};
            const float ix = l.cov.right() + gap;
            const float iy = group.y + (group_h - info_h) / 2;
            l.title = {ix, iy, info_w, 28.f};
            l.sub = {ix, iy + 30.f, info_w, 20.f};
            const float by = iy + 66.f;
            // Preserve the stacked button order (dislike, like, play, next) so buttons glide in formation without crossing.
            float bx = (can_dislike || can_like) ? ix - 10.f : ix;
            if (can_dislike) {
                l.dislike = {bx, by + 4.f, 40.f, 40.f};
                bx += 48.f;
            }
            if (can_like) {
                l.like = {bx, by + 4.f, 40.f, 40.f};
                bx += 52.f;
            } else if (can_dislike) {
                bx += 4.f;
            }
            l.play = {bx, by, 48.f, 48.f};
            l.next = {l.play.right() + 12.f, by + 4.f, 40.f, 40.f};
            l.next_label = {ix, l.play.bottom() + 10.f, info_w, 18.f};
            return l;
        };

        auto make_stacked = [&] {
            FmLayout l;
            const float t_gap = std::lerp(22.f, 10.f, compact_k);
            const float b_gap = std::lerp(88.f, 68.f, compact_k);
            const float v_pad = std::lerp(60.f, 16.f, compact_k);
            const float base_h = b_gap + 48.f;
            const float max_art = std::min(r.w * (r.w < 460.f ? 0.56f : 0.36f), below.h - base_h - v_pad);
            const float size = std::clamp(max_art, 72.f, 320.f);
            l.has_next = has_upcoming && below.h >= size + base_h + 44.f;
            const Rect col = ui::center(below, size, size + base_h + (l.has_next ? 38.f : 0.f));
            l.cov = {col.x, col.y, size, size};
            const float text_w = std::max(0.f, std::min(r.w - 48.f, size + 220.f));
            const float tx = col.x + (size - text_w) / 2;
            l.title = {tx, col.y + size + t_gap, text_w, 28.f};
            l.sub = {tx, l.title.y + 30.f, text_w, 20.f};
            const float by = col.y + size + b_gap, cx = col.x + size / 2;
            l.play = {cx - 24.f, by, 48.f, 48.f};
            l.like = {l.play.x - 52.f, by + 4.f, 40.f, 40.f};
            l.dislike = {can_like ? l.play.x - 104.f : l.play.x - 52.f, by + 4.f, 40.f, 40.f};
            l.next = {l.play.right() + 12.f, by + 4.f, 40.f, 40.f};
            l.next_label = {tx, l.play.bottom() + 20.f, text_w, 18.f};
            return l;
        };

        const FmLayout st = make_stacked();
        const FmLayout wd = make_wide();
        const Rect cov_slot = mix(st.cov, wd.cov, wide_k);
        const Rect play_r = mix(st.play, wd.play, wide_k);
        const Rect like_r = mix(st.like, wd.like, wide_k);
        const Rect dislike_r = mix(st.dislike, wd.dislike, wide_k);
        const Rect next_r = mix(st.next, wd.next, wide_k);
        const float next_a = ui.anim(ui.id("fm-next-a"), (fm_wide_ ? wd.has_next : st.has_next) ? 1.f : 0.f, pace::steady);

        // Interpolates text position smoothly from centered (wide_k = 0) to left-aligned (wide_k = 1) with no mid-flight snap.
        auto draw_morphed_label = [&](Rect sr, Rect wr, std::string_view text, const ui::TextStyle &style, float dy = 0.f) {
            const float tw = std::min(ui.painter().measure(text, style), sr.w);
            const float sx = sr.x + std::max(0.f, (sr.w - tw) / 2);
            const float x = std::lerp(sx, wr.x, wide_k);
            const float y = std::lerp(sr.y, wr.y, wide_k) + dy;
            const float w = std::lerp(sr.w - (sx - sr.x), wr.w, wide_k);
            ui.label({x, y, std::max(0.f, w), std::lerp(sr.h, wr.h, wide_k)}, text, style, Align::left);
        };

        const float presence = t.motion > 0 ? ui.spring(ui.id("fm-presence"), active ? 1.f : 0.f, 480) : 1.f;
        const float resting = 0.97f + 0.03f * presence;
        const Rect cov = ui::center(cov_slot, cov_slot.w * resting, cov_slot.h * resting);

        if (fm_cur_.id != track.id || fm_cur_.source != track.source) {
            if (!fm_cur_.id.empty()) {
                fm_prev_ = fm_cur_;
                fm_since_ = ui.now;
            }
            fm_cur_ = track;
        }
        const float change = ui.progress(fm_since_, 360.f, ease::standard);
        if (change < 1.f && !fm_prev_.cover.empty()) {
            cover(ui, cov, fm_prev_.cover, t.radius_l());
        }
        {
            Fade cov_fade(ui.painter(), change);
            cover(ui, cov, track.cover, t.radius_l());
        }
        const ui::Id cov_id = ui.id("fm-cover");
        const auto art_it = ui.interact(cov_id, cov);
        if (art_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        if (const float chot = ui.anim_zero(cov_id, art_it.hovered ? 1.f : 0.f, pace::quick); chot > 0.01f) {
            auto &p = ui.painter();
            p.rect(cov, ui::Color{0, 0, 0, 0.24f * chot}, t.radius_l());
            p.icon(active ? "pause-fill" : "play-fill", ui::center(cov, 34, 34), white.with_alpha(0.92f * chot));
        }
        if (art_it.right_clicked) {
            shell_.tracks.menu(ui, art_it.px, art_it.py, lib.radio, lib.radio_pos);
        }

        auto draw_fm_caption = [&](const Track &song, float alpha, float dy) {
            Fade fade(ui.painter(), alpha);
            draw_morphed_label(st.title, wd.title, song.title, t.style(type::title, t.text, text::semibold), dy);
            const std::string sub = song.album.empty() ? song.artist : song.artist + " · " + song.album;
            draw_morphed_label(st.sub, wd.sub, sub, t.style(type::label, t.text_dim), dy);
        };
        const float out = smooth01(change / 0.45f), in = smooth01((change - 0.25f) / 0.75f);
        if (out < 1.f && !fm_prev_.title.empty()) {
            draw_fm_caption(fm_prev_, 1.f - out, -8.f * out);
        }
        draw_fm_caption(track, in, 8.f * (1.f - in));

        auto next = [&] {
            const auto &key = browser_.active_key();
            if (playback_.radio(key)) {
                playback_.skip(1);
            } else {
                library_.advance_radio(key);
            }
        };
        if (can_like) {
            heart(ui, ui.id("fm-like"), like_r, track, 19);
        }
        if (can_dislike) {
            if (ui.icon_button(ui.id("fm-trash"), dislike_r, "thumbs-down", 19, false, lyren::tr("Not interested"))) {
                library_.dislike_radio(track);
                next();
                return;
            }
        }
        const bool play_clicked = play_morph_button(ui, ui.id("fm-play"), play_r, active, 18, true);
        if (lib.radio_pending && lib.radio_loading) {
            ui.spinner(ui::center(next_r, 18, 18), t.text_dim, 2);
        } else if (ui.icon_button(ui.id("fm-next"), next_r, "skip-forward", 19, false, lyren::tr("Next"))) {
            next();
            return;
        }
        if (next_a > 0.01f && has_upcoming) {
            Fade next_fade(ui.painter(), next_a);
            const Track &upcoming = lib.radio[static_cast<size_t>(lib.radio_pos + 1)];
            draw_morphed_label(st.next_label, wd.next_label, std::format("{}: {} - {}", lyren::tr("Up next"), upcoming.title, upcoming.artist), t.style(type::caption, t.faint()));
        }
        if (play_clicked || art_it.clicked) {
            if (on_air) {
                playback_.toggle();
            } else {
                lib.radio_pending = false;
                playback_.play_radio(browser_.active_key(), lib.radio, lib.radio_pos);
            }
        }
    }

    void Pages::releases_page(ui::Ui &ui, Rect r) {
        if (browser_.active() == Source::subsonic && !signed_in()) {
            const Rect body = page_frame(r);
            page_title(ui, body, r.y + 28, lyren::tr("New releases"), lyren::tr(env_.source_name(browser_.active_key())));
            page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", true);
            return;
        }
        auto &lib = shelf();
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        page_title(ui, body, r.y + 28, lyren::tr("New releases"), lyren::tr("Latest songs and albums"));

        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());
        const std::array<std::string_view, 2> tabs = {lyren::tr("Songs"), lyren::tr("Albums")};
        const std::array enabled = {!provider().release_categories[0].empty(), !provider().release_categories[1].empty()};
        if (page_tabs(ui, ui.id("release-tabs"), {tab_bar.x, tab_bar.y, tab_bar.w - 44, tab_bar.h}, tabs, lib.release_tab, enabled)) {
            library_.load_releases(browser_.active_key());
        }
        const int tab = lib.release_tab;
        Listing &res = lib.releases[tab];
        const Rect refresh_r{tab_bar.right() - 30, tab_bar.y + (tab_bar.h - 30) / 2, 30, 30};
        if (res.loading) {
            ui.spinner(ui::center(refresh_r, 16, 16), t.text_dim, 2);
        } else if (ui.icon_button(ui.id("release-refresh"), refresh_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
            library_.set_release_category(browser_.active_key(), lib.release_category[tab]);
        }

        // One calm toolbar row: play controls on the left for Songs, and region filter chips (or a capsule menu when
        // narrow) cleanly aligned beside them.
        const float bar_y = tab_bar.bottom() + 14;
        float filter_x = body.x;
        if (tab == 0) {
            filter_x = play_buttons(ui, body.x, bar_y, res.tracks, control::medium, ui.spring(ui.id("rel-compact"), body.w < 540 ? 1.f : 0.f, 240.f)) + 6;
        }
        const auto &categories = provider().release_categories[tab];
        float chips_w = 0;
        for (size_t i = 0; i < categories.size(); ++i) {
            chips_w += ui.chip_width(lyren::tr(categories[i].name)) + (i ? 6.f : 0.f);
        }
        const float avail = body.right() - filter_x;
        if (chips_w <= avail) {
            float cx = tab == 0 ? body.right() - chips_w : body.x;
            ui.push_id(ui.id("release-cats"));
            for (size_t i = 0; i < categories.size(); ++i) {
                const auto name = lyren::tr(categories[i].name);
                const float w = ui.chip_width(name);
                if (ui.chip(ui.id(static_cast<uint64_t>(i)), {cx, bar_y, w, control::medium}, name, static_cast<int>(i) == lib.release_category[tab])) {
                    library_.set_release_category(browser_.active_key(), static_cast<int>(i));
                }
                cx += w + 6;
            }
            ui.pop_id();
        } else {
            const std::string_view category = lyren::tr(categories[lib.release_category[tab]].name);
            const float cw = std::min(ui.chip_width(category, true), std::max(60.f, body.right() - filter_x));
            const Rect pill{tab == 0 ? body.right() - cw : body.x, bar_y, cw, control::medium};
            if (ui.chip(ui.id("release-category"), pill, category, true, "chevron-down")) {
                std::vector<ui::MenuItem> items;
                for (size_t i = 0; i < categories.size(); ++i) {
                    items.push_back({.label = std::string(lyren::tr(categories[i].name)),
                                     .action =
                                         [this, i] {
                                             library_.set_release_category(browser_.active_key(), static_cast<int>(i));
                                         },
                                     .checked = i == static_cast<size_t>(lib.release_category[tab])});
                }
                ui.open_menu(pill.x, pill.bottom() + 6, std::move(items));
            }
        }

        const float top = bar_y + control::medium + 14;
        Rect content{body.x - 12, top, body.w + 24, r.bottom() - top - 8};
        Fade fade(p, tab_enter(ui, content));
        if (res.size() == 0 && page_status(ui, tab ? content.inset(12, 12) : content, res.loading, res.error, false, tab ? Placeholder::cards : Placeholder::rows)) {
            return;
        }
        if (res.loaded && res.size() == 0) {
            return empty(ui, content, tab ? "disc-album" : "music", lyren::tr(tab ? "No albums found" : "No songs here yet"));
        }
        if (tab == 0) {
            shell_.tracks.list(ui, content, ui.id("release-songs"), res.tracks, std::max({browser_.entered, browser_.tab_since, res.since}));
        } else {
            bool near_end;
            if (int i = grid_view(ui, content, ui.id("release-albums"), res.cards, false, std::max({browser_.entered, browser_.tab_since, res.since}), res.more(), near_end);
                i >= 0) {
                open_captured_card(res.cards[static_cast<size_t>(i)]);
            }
            if (near_end) {
                library_.load_releases(browser_.active_key());
            }
        }
    }

    void Pages::collection_page(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        const Rect body = page_frame(r);
        page_title(ui, body, r.y + 28, lyren::tr("My collection"), lyren::tr("Saved albums and followed artists"));
        if (page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", !signed_in())) {
            return;
        }
        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        ui.painter().rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, ui.theme().line());
        const std::array<std::string_view, 2> tabs = {lyren::tr("Albums"), lyren::tr("Artists")};
        const std::array enabled = {provider().capabilities.collect_albums, provider().capabilities.follow_artists};
        page_tabs(ui, ui.id("collection-tabs"), {tab_bar.x, tab_bar.y, tab_bar.w - 44, tab_bar.h}, tabs, lib.collection_tab, enabled);
        const Listing &res = lib.collection[lib.collection_tab];
        const Rect refresh_r{tab_bar.right() - 30, tab_bar.y + (tab_bar.h - 30) / 2, 30, 30};
        if (res.loading) {
            ui.spinner(ui::center(refresh_r, 16, 16), ui.theme().text_dim, 2);
        } else if (ui.icon_button(ui.id("collection-refresh"), refresh_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
            spawn(library_.load_collection(browser_.active_key()));
        }
        Rect content{body.x - 12, tab_bar.bottom() + 10, body.w + 24, r.bottom() - tab_bar.bottom() - 18};
        Fade fade(ui.painter(), tab_enter(ui, content));
        if (res.cards.empty() &&
            page_status(ui, content.inset(12, 12), res.loading && !res.loaded, res.error, false, lib.collection_tab ? Placeholder::faces : Placeholder::cards)) {
            return;
        }
        if (res.loaded && res.cards.empty()) {
            return empty(ui, content, lib.collection_tab ? "users" : "disc-album", lyren::tr(lib.collection_tab ? "No followed artists yet" : "No saved albums yet"));
        }
        bool near_end;
        const ui::Id id = ui.id(lib.collection_tab ? "collection-artists" : "collection-albums");
        if (int i = grid_view(ui, content, id, res.cards, lib.collection_tab == 1, std::max({browser_.entered, browser_.tab_since, res.since}), false, near_end); i >= 0) {
            open_captured_card(res.cards[static_cast<size_t>(i)]);
        }
    }

    void Pages::dislikes_page(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        page_title(ui, body, r.y + 28, lyren::tr("Disliked"), lyren::tr("Manage what you hear in recommendations"));
        if (page_status(ui, {r.x, r.y + 100, r.w, r.h - 100}, false, "", !signed_in())) {
            return;
        }
        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());
        const std::array<std::string_view, 3> tabs = {lyren::tr("Songs"), lyren::tr("Artists"), lyren::tr("Styles")};
        const std::array icons = {"music", "mic-vocal", "audio-lines"};
        if (page_tabs(ui, ui.id("dislike-tabs"), {tab_bar.x, tab_bar.y, tab_bar.w - 44, tab_bar.h}, tabs, lib.dislike_tab)) {
            if (!lib.dislikes[lib.dislike_tab]) {
                spawn(library_.load_dislikes(browser_.active_key(), static_cast<DislikeKind>(lib.dislike_tab)));
            }
        }
        const Library::DislikeList none;
        const auto &cached = lib.dislikes[lib.dislike_tab];
        const Library::DislikeList &list = cached ? *cached : none;
        const bool loading = !cached || list.loading;
        const Rect refresh_r{tab_bar.right() - 30, tab_bar.y + (tab_bar.h - 30) / 2, 30, 30};
        if (loading) {
            ui.spinner(ui::center(refresh_r, 16, 16), t.text_dim, 2);
        } else if (ui.icon_button(ui.id("dislike-refresh"), refresh_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
            spawn(library_.load_dislikes(browser_.active_key(), static_cast<DislikeKind>(lib.dislike_tab)));
        }
        Rect content{body.x - 12, tab_bar.bottom() + 12, body.w + 24, r.bottom() - tab_bar.bottom() - 20};
        Fade fade(p, tab_enter(ui, content));
        if (!list.error.empty()) {
            page_status(ui, content.inset(12, 0), false, list.error, false);
            return;
        }
        if (list.items.empty()) {
            if (!loading) {
                empty(ui, content.inset(12, 0), "thumbs-down", lyren::tr("Nothing disliked here"));
            } else {
                page_status(ui, content, true, "", false, Placeholder::rows);
            }
            return;
        }
        constexpr float row_h = 68;
        const float off = ui.begin_scroll(ui::sub_id(ui.id("dislikes"), static_cast<uint64_t>(lib.dislike_tab)), content, row_h * static_cast<float>(list.items.size()));
        const size_t first = static_cast<size_t>(off / row_h);
        const size_t last = std::min(list.items.size(), static_cast<size_t>((off + content.h) / row_h) + 1);
        const float restore_w = ui.button_width(lyren::tr("Restore"), true);
        for (size_t i = first; i < last; ++i) {
            const Dislike &item = list.items[i];
            ui.push_id(ui.id(item.id));
            Rect row{content.x, content.y - off + row_h * static_cast<float>(i), content.w, row_h};
            const float k = ui.cascade(std::max({browser_.entered, browser_.tab_since, list.since}), static_cast<int>(i - first), pace::arrive);
            Fade row_fade(p, k);
            row.y += (1 - k) * 8;
            const ui::Id restore_id = ui.id("restore");
            if (const float hot = ui.anim(ui.id("row"), ui.hovering(row) || ui.is_active(restore_id) ? 1 : 0, pace::quick); hot > 0) {
                p.rect(row.inset(0, 2), t.fill(hot), t.radius_s());
            }
            const Rect art{row.x + 12, row.y + 12, 44, 44};
            const float art_r = lib.dislike_tab == 1 ? 22.f : t.radius_s();
            cover(ui, art, item.cover, art_r, icons[lib.dislike_tab]);
            const float text_x = art.right() + 14, text_w = std::max(0.f, row.right() - 12 - restore_w - 16 - text_x);
            const auto [b1, b2] = two_line_baselines(p, row, t.fs(type::body), t.fs(type::caption), 4.f);
            p.text(text_x, b1, item.name.empty() ? item.id : item.name, t.style(type::body, t.text, text::medium), text_w);
            p.text(text_x, b2, lyren::tr("Hidden from recommendations"), t.style(type::caption, t.text_dim), text_w);
            {
                ui::Enabled idle(ui, !loading && !list.pending.contains(item.id));
                if (ui.button(restore_id, {row.right() - 12 - restore_w, row.y + (row.h - control::medium) / 2, restore_w, control::medium}, lyren::tr("Restore"),
                              ui::ButtonKind::secondary, "check")) {
                    library_.set_dislike(item, false);
                }
            }
            ui.pop_id();
        }
        ui.end_scroll();
    }

    void Pages::stats_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);

        auto load_stats = [&] {
            if (!env_.store) {
                return;
            }
            const uint64_t serial = env_.store->stats_serial();
            if (stats_cached_range_ == stats_range_ && stats_serial_ == serial) {
                return;
            }
            const auto range = stats_range_ == 0 ? Store::StatsRange::week : stats_range_ == 1 ? Store::StatsRange::month : Store::StatsRange::all;
            stats_cache_ = env_.store->listening_stats(range);
            stats_tracks_.clear();
            stats_tracks_.reserve(stats_cache_.top_tracks.size());
            for (const auto &ts : stats_cache_.top_tracks) {
                stats_tracks_.push_back(ts.track);
            }
            stats_cached_range_ = stats_range_;
            stats_serial_ = serial;
        };
        load_stats();

        constexpr float row_h = 56.f, col_gap = 32.f, hero_wide_h = 252.f, hero_stack_h = 460.f, dock_h = 56.f;
        const std::array<std::string_view, 3> range_labels{lyren::tr("7 days"), lyren::tr("30 days"), lyren::tr("All time")};
        float widest = 0.f;
        for (const auto l : range_labels) {
            widest = std::max(widest, p.measure(l, t.style(type::label, {}, text::medium)));
        }
        const float seg_w = std::min(std::max(204.f, (std::ceil(widest) + 26.f) * 3.f), body.w);
        const auto recent_lbl = lyren::tr("Recently played");
        const float recent_full_w = ui.button_width(recent_lbl, true);

        const uint64_t visit = browser_.route().serial;
        const bool new_visit = stats_visit_ != visit;
        auto latch = [&](bool &flag, float v, float mid, bool below) {
            if (new_visit) {
                flag = below ? v < mid : v >= mid;
            } else if (v >= mid + 12.f) {
                flag = !below;
            } else if (v < mid - 12.f) {
                flag = below;
            }
        };
        latch(stats_two_col_, body.w, 720.f, false);
        latch(stats_compact_recent_, body.w, seg_w + 380.f, true);
        latch(stats_stacked_hdr_, body.w, (stats_compact_recent_ ? control::medium : recent_full_w) + 10.f + seg_w + 220.f, true);
        if (new_visit) {
            stats_visit_ = visit;
            stats_seg_slot_.reset();
            stats_recent_slot_.reset();
        }

        const float recent_w = ui.spring(ui.id("stats-recent-w"), stats_compact_recent_ ? control::medium : recent_full_w, 260.f);
        const float hdr_stack_k = ui.spring(ui.id("stats-hdr-stack"), stats_stacked_hdr_ ? 1.f : 0.f, 300.f);
        const float wide_k = ui.spring(ui.id("stats-wide-k"), stats_two_col_ ? 1.f : 0.f, 320.f);
        const float hdr_h = std::lerp(76.f, 114.f, hdr_stack_k);
        const float hero_h = std::lerp(hero_stack_h, hero_wide_h, smooth01((wide_k - 0.15f) / 0.85f));

        size_t n_tracks = std::min<size_t>(stats_cache_.top_tracks.size(), 15);
        size_t n_artists = std::min<size_t>(stats_cache_.top_artists.size(), 10);
        float split_k = n_tracks > 0 && n_artists > 0 ? wide_k : 0.f;
        float tracks_block_h = n_tracks > 0 ? 36.f + static_cast<float>(n_tracks) * row_h : 0.f;
        const float artists_block_h = n_artists > 0 ? 36.f + static_cast<float>(n_artists) * row_h : 0.f;
        float content_h = 28.f + hdr_h + (stats_cache_.total_plays == 0 ? 280.f : hero_h + 28.f);
        if (stats_cache_.total_plays > 0) {
            const float stacked_h = (tracks_block_h > 0 ? tracks_block_h + (artists_block_h > 0 ? 26.f : 28.f) : 0.f) + (artists_block_h > 0 ? artists_block_h + 28.f : 0.f);
            content_h += std::lerp(stacked_h, std::max(tracks_block_h, artists_block_h) + 28.f, split_k);
        }

        const float off = ui.begin_scroll(ui.id("stats-scroll"), r, content_h);
        const Rect scroll_clip = ui.clip();
        const float corner = t.radius_l();
        if (const float wash_a = (1.f - smooth01(off / 180.f)) * ui.progress(browser_.entered, pace::glide); wash_a > 0.01f) {
            p.gradient({scroll_clip.x, scroll_clip.y, scroll_clip.w, 240.f}, t.accent.with_alpha((t.dark ? 0.10f : 0.055f) * wash_a), t.accent.with_alpha(0), corner);
        }

        // Scroll-latched sticky header bar raised above body content so range switching stays reachable while scrolling.
        const float pinned = (1.f - hdr_stack_k) * smooth01((off - 22.f) / 34.f);
        const size_t hdr_mark = p.mark();
        if (pinned > 0.01f) {
            ui.push_clip({scroll_clip.x, scroll_clip.y, scroll_clip.w, dock_h});
            p.rect({scroll_clip.x, scroll_clip.y, scroll_clip.w, std::max(dock_h, corner * 2)}, t.surface.with_alpha(pinned), {corner, corner, 0, 0});
            ui.pop_clip();
            const float x0 = std::lerp(body.x, scroll_clip.x, pinned), x1 = std::lerp(body.right(), scroll_clip.right(), pinned);
            p.rect({x0, r.y + dock_h - 1.f, std::max(0.f, x1 - x0), 1.f}, t.line(pinned));
        }

        float y = r.y + 28.f - off;
        if (const float title_a = 1.f - (1.f - hdr_stack_k) * smooth01((off - 8.f) / 36.f); title_a > 0.01f) {
            Fade tf(p, title_a);
            const float title_w = std::lerp(std::max(140.f, body.w - recent_w - 10.f - seg_w - 16.f), body.w, hdr_stack_k);
            page_title(ui, {body.x, y, title_w, 66.f}, y, lyren::tr("Listening stats"), lyren::tr("Local listening across all platforms"));
        }

        const int hdr_mode = stats_stacked_hdr_ ? 1 : 0;
        const Rect seg_target = stats_stacked_hdr_ ? Rect{body.x, r.y + 100.f, std::min(seg_w, body.w - recent_w - 10.f), control::medium}
                                                   : Rect{body.right() - seg_w, r.y + 32.f, seg_w, control::medium};
        const Rect recent_target = stats_stacked_hdr_ ? Rect{seg_target.right() + 10.f, r.y + 100.f, recent_w, control::medium}
                                                      : Rect{seg_target.x - 10.f - recent_w, r.y + 32.f, recent_w, control::medium};
        Rect seg_r = stats_seg_slot_.resolve(ui, seg_target, hdr_mode, 320.f);
        Rect recent_r = stats_recent_slot_.resolve(ui, recent_target, hdr_mode, 320.f);
        const float dock_ctrl_y = r.y + (dock_h - control::medium) * 0.5f;
        seg_r.y = std::lerp(std::max(dock_ctrl_y, seg_r.y - off), seg_r.y - off, hdr_stack_k);
        recent_r.y = std::lerp(std::max(dock_ctrl_y, recent_r.y - off), recent_r.y - off, hdr_stack_k);
        const bool show_recent_label = !stats_compact_recent_ && recent_r.w >= recent_full_w - 12.f;
        const bool go_recent = ui.button(ui.id("stats-to-recent"), recent_r, show_recent_label ? recent_lbl : std::string_view{}, ui::ButtonKind::secondary, "history",
                                         show_recent_label ? std::string_view{} : recent_lbl);
        const int prev_range = stats_range_;
        if (ui.segmented(ui.id("stats-range"), seg_r, range_labels, stats_range_)) {
            browser_.tab_direction = stats_range_ > prev_range ? 1 : -1;
            browser_.tab_since = ui.now;
            stats_inspect_kind_ = 0;
            load_stats();
            n_tracks = std::min<size_t>(stats_cache_.top_tracks.size(), 15);
            n_artists = std::min<size_t>(stats_cache_.top_artists.size(), 10);
            split_k = n_tracks > 0 && n_artists > 0 ? wide_k : 0.f;
            tracks_block_h = n_tracks > 0 ? 36.f + static_cast<float>(n_tracks) * row_h : 0.f;
            ui.redraw();
        }

        const auto &stats = stats_cache_;
        if (pinned > 0.01f) {
            Fade pf(p, pinned);
            const auto dock_title = lyren::tr("Listening stats");
            const auto dock_st = t.style(type::heading, t.text, text::semibold);
            const float dtw = std::ceil(p.measure(dock_title, dock_st)) + 2.f;
            const float dock_avail = std::max(0.f, recent_r.x - body.x - 16.f);
            ui.label({body.x, r.y, std::min(dtw, dock_avail), dock_h}, dock_title, dock_st);
            if (stats.total_plays > 0 && dock_avail > dtw + 90.f) {
                const auto sum = small_format<64>("{}, {}", std::string_view(format_listen_time(stats.total_seconds)), lyren::trf("{} plays", stats.total_plays));
                ui.label({body.x + dtw + 12.f, r.y, dock_avail - dtw - 12.f, dock_h}, sum, t.style(type::caption, t.text_dim, text::tabular_nums));
            }
        }
        const size_t hdr_end = p.mark();
        y += hdr_h;

        const float cut_y = pinned > 0.01f ? (r.y + dock_h) : scroll_clip.y;
        ui.push_clip({scroll_clip.x, cut_y, scroll_clip.w, std::max(0.f, scroll_clip.bottom() - cut_y)});

        std::optional<Track> toggled_like;
        std::optional<Card> open_artist;
        if (stats.total_plays == 0) {
            empty(ui, {body.x, y, body.w, std::max(240.f, r.bottom() - y)}, "bar-chart", lyren::tr("No listening stats yet"),
                  lyren::tr("Play songs on any platform to build your listening overview"));
        } else {
            ui.push_id(ui.id(browser_.route().serial));

            auto source_by_id = [&](std::string_view source_id) -> std::string_view {
                if (const auto sk = parse_source_key(source_id)) {
                    return source_short_label(env_.providers, sk->source, sk->instance);
                }
                return source_id;
            };
            constexpr std::array<std::string_view, 4> period_keys{"Dawn", "Morning", "Afternoon", "Night"};
            const std::array<ui::Color, 4> seg_colors{t.accent, t.accent.mix(t.text, 0.42f).with_alpha(0.72f), t.text_dim.with_alpha(0.72f), t.faint()};

            const size_t n_sources = stats.by_source.size();
            const bool multi_source = n_sources > 1;
            const int64_t total_sec = std::max<int64_t>(1, stats.total_seconds);
            size_t peak_hour = 0;
            int64_t peak_sec = 0;
            std::array<int64_t, 4> period_sec{};
            std::array<int, 4> period_plays{};
            for (size_t h = 0; h < 24; ++h) {
                const int64_t s = stats.by_hour[h];
                period_sec[h / 6] += s;
                period_plays[h / 6] += stats.plays_by_hour[h];
                if (s > peak_sec) {
                    peak_sec = s;
                    peak_hour = h;
                }
            }

            const float roll_in = ui.progress(browser_.entered, 540.f, ease::emphasized);
            const float tab_wave = ui.progress(browser_.tab_since, 520.f, ease::standard);
            const auto shown_secs = static_cast<int64_t>(std::llround(std::max(0.0, ui.spring_d(ui.id("roll-sec"), static_cast<double>(stats.total_seconds), 340.f) * roll_in)));
            const int shown_plays = static_cast<int>(std::lround(std::max(0.0, ui.spring_d(ui.id("roll-plays"), static_cast<double>(stats.total_plays), 320.f) * roll_in)));
            const int shown_songs = static_cast<int>(std::lround(std::max(0.0, ui.spring_d(ui.id("roll-songs"), static_cast<double>(stats.unique_tracks), 320.f) * roll_in)));
            const int shown_artists = static_cast<int>(std::lround(std::max(0.0, ui.spring_d(ui.id("roll-artists"), static_cast<double>(stats.unique_artists), 320.f) * roll_in)));

            // Acoustic Chronometer hero card: canonical card surface + two-phase L-curve wide <-> narrow morph.
            const float hero_in = ui.cascade(browser_.entered, 0, pace::arrive);
            const Rect hero_card{body.x, y + (1.f - hero_in) * 10.f, body.w, hero_h};
            {
                Fade hero_fade(p, hero_in);
                p.rect(hero_card, t.dark ? t.fill(0.85f) : t.bg.mix(t.surface, 0.36f), t.radius_l() * 0.8f);
                ui.push_clip(hero_card);

                const Rect dial_area =
                    mix(Rect{hero_card.x, hero_card.y, hero_card.w, 228.f}, Rect{hero_card.x, hero_card.y, 256.f, hero_wide_h}, smooth01((wide_k - 0.25f) / 0.75f));
                const float info_x = std::lerp(hero_card.x, hero_card.x + 257.f, smooth01(wide_k / 0.55f));
                const float info_y = std::lerp(hero_card.y + 229.f, hero_card.y, smooth01((wide_k - 0.45f) / 0.55f));
                const Rect info_area{info_x, info_y, std::max(0.f, hero_card.right() - info_x), std::max(0.f, hero_card.bottom() - info_y)};

                if (wide_k > 0.01f) {
                    p.rect({dial_area.right(), hero_card.y + 22.f, 1.f, std::max(0.f, hero_card.h - 44.f)}, t.line(0.55f * smooth01((wide_k - 0.5f) / 0.5f)));
                }
                if (const float hdiv_a = smooth01((0.5f - wide_k) / 0.5f); hdiv_a > 0.01f) {
                    p.rect({hero_card.x + 20.f, dial_area.bottom(), std::max(0.f, hero_card.w - 40.f), 1.f}, t.line(0.55f * hdiv_a));
                }

                const float ix = info_area.x + 24.f, iw = std::max(0.f, info_area.w - 48.f);
                const float band3_y = info_area.y + std::lerp(148.f, 168.f, wide_k), strip_y = band3_y + 20.f;
                const size_t shown_segs = multi_source ? std::min<size_t>(n_sources, 4) : 4;
                constexpr float tile_gap = 20.f, strip_h = 44.f;
                const float tile_w = std::max(0.f, (iw - tile_gap * static_cast<float>(shown_segs - 1)) / static_cast<float>(shown_segs));

                constexpr float tau = 2.f * std::numbers::pi_v<float>, slot = tau / 24.f;
                constexpr float r_track_in = 70.f, r_plat_out = 61.f, plat_base_th = 4.5f;
                const float cx = dial_area.x + dial_area.w * 0.5f, cy = dial_area.y + dial_area.h * 0.5f;
                const float plat_gap_rad = (plat_base_th + 5.5f) / (r_plat_out - plat_base_th * 0.5f);
                const float plat_usable = std::max(0.1f, tau - static_cast<float>(shown_segs) * plat_gap_rad);

                std::array<float, 4> src_starts{}, src_sweeps{};
                if (multi_source) {
                    float cur = 0.f;
                    for (size_t i = 0; i < shown_segs; ++i) {
                        const float sw = std::max(0.04f, plat_usable * std::clamp(static_cast<float>(stats.by_source[i].seconds) / static_cast<float>(total_sec), 0.f, 1.f));
                        src_starts[i] = cur;
                        src_sweeps[i] = sw;
                        cur += sw + plat_gap_rad;
                    }
                }

                int hovered_hour = -1, hovered_source = -1, hovered_period = -1;
                if (const auto dial_it = ui.interact(ui.id("stats-dial"), {cx - 102.f, cy - 102.f, 204.f, 204.f}); dial_it.hovered) {
                    const float dx = dial_it.px - cx, dy = dial_it.py - cy, dist = std::hypot(dx, dy);
                    float angle = std::atan2(dx, -dy);
                    if (angle < 0.f) {
                        angle += tau;
                    }
                    if (dist >= r_track_in - 4.f && dist <= r_track_in + 24.f) {
                        hovered_hour = static_cast<int>(std::floor(angle / slot)) % 24;
                        ui.cursor = wl::Cursor::pointer;
                    } else if (multi_source && dist >= r_plat_out - 10.f && dist < r_track_in - 4.f) {
                        for (size_t i = 0; i < shown_segs; ++i) {
                            if (angle >= src_starts[i] && angle <= src_starts[i] + src_sweeps[i] + plat_gap_rad) {
                                hovered_source = static_cast<int>(i);
                                ui.cursor = wl::Cursor::pointer;
                                break;
                            }
                        }
                    }
                }
                for (size_t i = 0; i < shown_segs; ++i) {
                    if (ui.hovering({ix + static_cast<float>(i) * (tile_w + tile_gap), strip_y, tile_w, strip_h})) {
                        (multi_source ? hovered_source : hovered_period) = static_cast<int>(i);
                        ui.cursor = wl::Cursor::pointer;
                    }
                }
                if (hovered_hour >= 0) {
                    stats_inspect_kind_ = 1, stats_inspect_idx_ = hovered_hour;
                } else if (hovered_source >= 0) {
                    stats_inspect_kind_ = 2, stats_inspect_idx_ = hovered_source;
                } else if (hovered_period >= 0) {
                    stats_inspect_kind_ = 3, stats_inspect_idx_ = hovered_period;
                }

                // Concentric vinyl grooves + 24-hour radial spectrogram petals.
                p.rect({cx - r_track_in, cy - r_track_in, r_track_in * 2.f, r_track_in * 2.f}, {}, r_track_in, t.line(0.42f), 1.f);
                p.rect({cx - 54.f, cy - 54.f, 108.f, 108.f}, {}, 54.f, t.line(0.32f), 1.f);

                const bool any_hour_focus = hovered_hour >= 0 || hovered_period >= 0;
                ui.push_id(ui.id("stats-dial-hours"));
                for (size_t h = 0; h < 24; ++h) {
                    const ui::Id bid = ui.id(static_cast<uint64_t>(h));
                    const float h_in = ui.progress(browser_.entered + static_cast<double>(h) * 0.015, 360.f, ease::emphasized);
                    const float wave_pulse =
                        tab_wave < 1.f && t.motion > 0.f
                            ? std::sin(std::clamp(tab_wave * 1.45f - static_cast<float>(h) / 24.f * 0.45f, 0.f, 1.f) * std::numbers::pi_v<float>) * (1.f - tab_wave)
                            : 0.f;
                    const bool hour_focus = (hovered_hour == static_cast<int>(h)) || (hovered_period >= 0 && static_cast<int>(h) / 6 == hovered_period);
                    const float hot = std::max(0.f, ui.spring(ui::sub_id(bid, 3), hour_focus ? 1.f : 0.f, 180.f, 0.18f));
                    const int64_t sec = stats.by_hour[h];
                    const float ratio = peak_sec > 0 && sec > 0 ? static_cast<float>(sec) / static_cast<float>(peak_sec) : 0.f;
                    const float th_spring = ui.spring(ui::sub_id(bid, 1), sec > 0 ? (4.2f + 6.4f * std::pow(ratio, 0.85f)) : 2.2f, 320.f, 0.14f);
                    const float th = std::max(2.0f, th_spring * h_in + 3.6f * hot + 2.6f * wave_pulse);
                    const float r_out = r_track_in + th;
                    const float sweep = std::max(0.025f, slot - (th + 3.8f) / (r_track_in + th * 0.5f));
                    const float active_a = ui.anim(ui::sub_id(bid, 2), sec > 0 ? (h == peak_hour ? 1.f : (0.34f + 0.58f * ratio)) : 0.f, pace::steady);
                    const float dim_k = ui.anim(ui::sub_id(bid, 4), any_hour_focus && !hour_focus ? 0.34f : 1.f, pace::quick);
                    const ui::Color quiet_col = (t.dark ? t.fill(1.75f) : t.border.with_alpha(0.92f)).mix(t.accent, 0.45f * hot).with_alpha(dim_k);
                    const ui::Color col = active_a > 0.01f ? t.accent.with_alpha(std::clamp((active_a + 0.28f * hot + 0.18f * wave_pulse) * dim_k, 0.08f, 1.f)) : quiet_col;
                    p.arc({cx - r_out, cy - r_out, r_out * 2.f, r_out * 2.f}, th, (static_cast<float>(h) + 0.5f) * slot - sweep * 0.5f, sweep, col);
                }
                ui.pop_id();

                if (multi_source) {
                    const float plat_in = ui.progress(browser_.entered + 0.08, 480.f, ease::emphasized);
                    const ui::Id plat_id = ui.id("stats-dial-plat");
                    for (size_t i = 0; i < shown_segs; ++i) {
                        const float s_start = ui.spring(ui::sub_id(plat_id, i * 4), src_starts[i], 320.f);
                        const float s_sweep = ui.spring(ui::sub_id(plat_id, i * 4 + 1), src_sweeps[i], 320.f) * plat_in;
                        const float shot = std::max(0.f, ui.spring(ui::sub_id(plat_id, i * 4 + 2), hovered_source == static_cast<int>(i) ? 1.f : 0.f, 180.f, 0.16f));
                        const float sdim = ui.anim(ui::sub_id(plat_id, i * 4 + 3), hovered_source >= 0 && hovered_source != static_cast<int>(i) ? 0.28f : 1.f, pace::quick);
                        const float sr = r_plat_out + 1.4f * shot;
                        if (s_sweep > 0.01f) {
                            p.arc({cx - sr, cy - sr, sr * 2.f, sr * 2.f}, plat_base_th + 2.8f * shot, s_start + plat_gap_rad * 0.5f, s_sweep, seg_colors[i].with_alpha(sdim));
                        }
                    }
                }

                struct Cardinal {
                    float dx, dy;
                    int quad;
                    std::string_view lbl;
                };
                constexpr std::array<Cardinal, 4> cardinals{{{0.f, -97.f, 0, "00"}, {97.f, 0.f, 1, "06"}, {0.f, 97.f, 2, "12"}, {-97.f, 0.f, 3, "18"}}};
                for (const auto &[dx, dy, quad, lbl] : cardinals) {
                    const bool lit = (hovered_hour >= 0 && hovered_hour / 6 == quad) || hovered_period == quad;
                    const float lit_k = ui.anim(ui::sub_id(ui.id("stats-cardinal"), static_cast<uint64_t>(quad)), lit ? 1.f : 0.f, pace::quick);
                    ui.label({cx + dx - 12.f, cy + dy - 8.f, 24.f, 16.f}, lbl, t.style(type::micro, t.faint().mix(t.text, lit_k), text::tabular_nums), Align::center);
                }

                // Split-phase center readout so resting and hovered labels never ghost over each other.
                const float inspect_k = ui.anim(ui.id("stats-dial-inspect"), (hovered_hour >= 0 || hovered_source >= 0 || hovered_period >= 0) ? 1.f : 0.f, pace::quick);
                const Rect ctr{cx - 50.f, cy - 34.f, 100.f, 68.f};
                auto draw_ctr = [&](float alpha, float dy, std::string_view top, ui::Color top_col, uint8_t top_f, std::string_view mid, std::string_view bot, ui::Color bot_col,
                                    uint8_t bot_f) {
                    Fade f(p, alpha);
                    ui.label({ctr.x, ctr.y + 2.f + dy, ctr.w, 15.f}, top, t.style(type::micro, top_col, top_f), Align::center);
                    ui.label({ctr.x, ctr.y + 18.f + dy, ctr.w, 30.f}, mid, t.style(22.f, t.text, text::semibold | text::tabular_nums), Align::center);
                    if (!bot.empty()) {
                        ui.label({ctr.x, ctr.y + 50.f + dy, ctr.w, 15.f}, bot, t.style(type::micro, bot_col, bot_f), Align::center);
                    }
                };
                if (const float rest_a = std::clamp(1.f - inspect_k * 2.f, 0.f, 1.f); rest_a > 0.01f) {
                    const std::string peak_lbl = peak_sec > 0 ? lyren::trf("Peak {:02}:00", peak_hour) : std::string{};
                    draw_ctr(rest_a, -(1.f - rest_a) * 3.f, lyren::tr("Listening time"), t.text_dim, 0, format_listen_time(shown_secs), peak_lbl, t.accent,
                             text::medium | text::tabular_nums);
                }
                if (const float insp_a = std::clamp(inspect_k * 2.f - 1.f, 0.f, 1.f); insp_a > 0.01f && stats_inspect_kind_ > 0) {
                    const float dy = (1.f - insp_a) * 3.f;
                    if (stats_inspect_kind_ == 1 && stats_inspect_idx_ >= 0 && stats_inspect_idx_ < 24) {
                        const auto h = static_cast<size_t>(stats_inspect_idx_);
                        draw_ctr(insp_a, dy, small_format<24>("{:02}:00–{:02}:00", h, (h + 1) % 24), t.accent, text::semibold | text::tabular_nums,
                                 format_listen_time(stats.by_hour[h]), lyren::trf("{} plays", stats.plays_by_hour[h]), t.text_dim, text::tabular_nums);
                    } else if (stats_inspect_kind_ == 2 && stats_inspect_idx_ >= 0 && static_cast<size_t>(stats_inspect_idx_) < n_sources) {
                        const auto &src = stats.by_source[static_cast<size_t>(stats_inspect_idx_)];
                        const int pct = static_cast<int>(std::lround(static_cast<double>(src.seconds) * 100.0 / static_cast<double>(total_sec)));
                        draw_ctr(insp_a, dy, source_by_id(src.source_id), t.accent, text::semibold | text::tabular_nums, small_format<16>("{}%", pct),
                                 format_listen_time(src.seconds), t.text_dim, text::tabular_nums);
                    } else if (stats_inspect_kind_ == 3 && stats_inspect_idx_ >= 0 && stats_inspect_idx_ < 4) {
                        const auto pi = static_cast<size_t>(stats_inspect_idx_);
                        const int pct = static_cast<int>(std::lround(static_cast<double>(period_sec[pi]) * 100.0 / static_cast<double>(total_sec)));
                        draw_ctr(insp_a, dy, lyren::tr(period_keys[pi]), t.accent, text::semibold | text::tabular_nums, format_listen_time(period_sec[pi]),
                                 small_format<48>("{}% ({})", pct, lyren::trf("{} plays", period_plays[pi])), t.text_dim, text::tabular_nums);
                    }
                }

                // Right side: editorial habit identity + spring counters + cross-brushed breakdown strip.
                {
                    ui.push_clip(info_area);
                    Rect info_slide = info_area;
                    Fade info_fade(p, tab_enter(ui, info_slide));
                    const float sx = info_slide.x + 24.f, top_y = info_slide.y + std::lerp(14.f, 20.f, wide_k);

                    const std::string_view habit_key = peak_hour < 6    ? "Midnight listener"
                                                       : peak_hour < 12 ? "Morning rhythm"
                                                       : peak_hour < 18 ? "Afternoon flow"
                                                       : peak_hour < 22 ? "Evening unwind"
                                                                        : "Late-night repeat";
                    ui.label({sx, top_y, iw * 0.58f, 26.f}, lyren::tr(habit_key), t.style(type::title, t.text, text::semibold));
                    if (peak_sec > 0) {
                        const int peak_pct = static_cast<int>(std::lround(static_cast<double>(peak_sec) * 100.0 / static_cast<double>(total_sec)));
                        ui.label({sx + iw * 0.42f, top_y + 4.f, iw * 0.58f, 20.f}, small_format<32>("{:02}:00-{:02}:00 ({}%)", peak_hour, (peak_hour + 1) % 24, peak_pct),
                                 t.style(type::caption, t.accent, text::medium | text::tabular_nums), Align::right);
                    }
                    if (stats.active_days > 0) {
                        const auto pace = small_format<64>("{}, {}", lyren::trf("Active {}d", stats.active_days),
                                                           lyren::trf("Avg {}/d", std::string_view(format_listen_time(stats.total_seconds / stats.active_days))));
                        ui.label({sx, top_y + 29.f, iw, 18.f}, pace, t.style(type::caption, t.text_dim, text::tabular_nums));
                    }

                    const float div1_y = info_area.y + std::lerp(68.f, 78.f, wide_k);
                    p.rect({ix, div1_y, iw, 1.f}, t.line(0.55f));
                    const auto plays_text = grouped(shown_plays), songs_text = grouped(shown_songs), artists_text = grouped(shown_artists);
                    const std::array<std::pair<std::string_view, std::string_view>, 3> pillars{
                        {{lyren::tr("Plays"), plays_text}, {lyren::tr("Songs played"), songs_text}, {lyren::tr("Artists"), artists_text}}};
                    const float cell_w = iw / 3.f;
                    for (size_t i = 0; i < 3; ++i) {
                        const float px = sx + static_cast<float>(i) * cell_w;
                        ui.label({px, div1_y + 12.f, cell_w - 8.f, 16.f}, pillars[i].first, t.style(type::micro, t.text_dim));
                        ui.label({px, div1_y + 30.f, cell_w - 8.f, 26.f}, pillars[i].second, t.style(type::title, t.text, text::semibold | text::tabular_nums));
                    }

                    p.rect({ix, info_area.y + std::lerp(138.f, 154.f, wide_k), iw, 1.f}, t.line(0.55f));
                    ui.label({sx, band3_y, iw, 16.f}, lyren::tr(multi_source ? "By platform" : "Time of day"), t.style(type::micro, t.faint(), text::semibold));

                    const float tile_in = ui.progress(browser_.entered + 0.12, 420.f, ease::emphasized);
                    ui.push_id(ui.id("stats-tiles"));
                    for (size_t i = 0; i < shown_segs; ++i) {
                        const Rect tile{sx + static_cast<float>(i) * (tile_w + tile_gap), strip_y, tile_w, strip_h};
                        const ui::Id tid = ui.id(static_cast<uint64_t>(i));
                        const bool focused = (multi_source ? hovered_source : hovered_period) == static_cast<int>(i);
                        const float hot = ui.anim(tid, focused ? 1.f : 0.f, pace::quick);
                        if (hot > 0.01f) {
                            p.rect(tile.inset(-4.f, -2.f), t.fill(hot * 0.9f), t.radius_s());
                        }
                        const int64_t item_sec = multi_source ? stats.by_source[i].seconds : period_sec[i];
                        const float ratio = std::clamp(static_cast<float>(item_sec) / static_cast<float>(total_sec), 0.f, 1.f);
                        const int pct = static_cast<int>(std::lround(static_cast<double>(item_sec) * 100.0 / static_cast<double>(total_sec)));
                        const std::string_view name = multi_source ? source_by_id(stats.by_source[i].source_id) : lyren::tr(period_keys[i]);
                        const ui::Color dot_col = multi_source ? seg_colors[i] : t.accent.with_alpha(item_sec > 0 ? (0.42f + 0.58f * ratio) : 0.25f);

                        p.rect({tile.x, tile.y + 8.f, 6.f, 6.f}, dot_col, 3.f);
                        const auto pct_txt = small_format<16>("{}%", pct);
                        const auto pct_st = t.style(type::caption, t.text_dim.mix(t.accent, hot), (focused ? text::medium : 0) | text::tabular_nums);
                        const float pw = std::ceil(p.measure(pct_txt, pct_st)) + 2.f;
                        ui.label({tile.x + 11.f, tile.y + 1.f, std::max(0.f, tile.w - 11.f - pw - 4.f), 20.f}, name,
                                 t.style(type::caption, i == 0 ? t.text : t.text_dim.mix(t.text, hot), focused ? text::medium : 0));
                        ui.label({tile.right() - pw, tile.y + 1.f, pw, 20.f}, pct_txt, pct_st, Align::right);

                        const Rect bar_track{tile.x, tile.y + 27.f, tile.w, 3.5f};
                        p.rect(bar_track, t.fill(1.45f), 1.75f);
                        if (const float bw = std::max(item_sec > 0 ? 4.f : 0.f, ui.spring(ui::sub_id(tid, 1), tile.w * ratio, 320.f) * tile_in); bw > 0.5f) {
                            p.rect({bar_track.x, bar_track.y, std::min(bw, bar_track.w), bar_track.h}, dot_col.mix(t.accent, 0.35f * hot), 1.75f);
                        }
                    }
                    ui.pop_id();
                    ui.pop_clip();
                }
                ui.pop_clip();
            }

            y += hero_h + 28.f;
            const double since = std::max(browser_.entered, browser_.tab_since);
            const float rank_x_k = smooth01(split_k / 0.55f), rank_y_k = smooth01((split_k - 0.35f) / 0.65f);
            const float wide_left_w = std::round((body.w - col_gap) * 0.60f);
            const float left_w = std::lerp(body.w, wide_left_w, rank_x_k);
            const float right_x = std::lerp(body.x, body.x + wide_left_w + col_gap, rank_x_k);
            const float right_w = std::lerp(body.w, body.w - col_gap - wide_left_w, rank_x_k);
            const float tab_k = ui.progress(browser_.tab_since, pace::arrive, ease::emphasized);
            const float rank_dx = (1.f - tab_k) * 20.f * static_cast<float>(browser_.tab_direction);
            Fade rank_fade(p, tab_k);
            const Rect clip = ui.clip();

            if (n_tracks > 0) {
                section_heading(ui, body.x + rank_dx, y, left_w, lyren::tr("Most played"), int_text(n_tracks));
                const float list_y = y + 36.f;
                const auto plays_st = t.style(type::label, t.text, text::medium | text::tabular_nums);
                const auto dur_st = t.style(type::caption, t.faint(), text::tabular_nums);
                const auto src_st = t.style(type::caption, t.faint());
                struct RowMeta {
                    SmallText<32> plays;
                    SmallText<24> dur;
                    float pw = 0.f, dw = 0.f;
                    std::string_view src;
                };
                std::array<RowMeta, 15> rows;
                float metric_col_w = 0.f, source_col_w = 0.f;
                const bool show_src = multi_source && left_w >= 430.f;
                for (size_t i = 0; i < n_tracks; ++i) {
                    const auto &item = stats.top_tracks[i];
                    auto &m = rows[i];
                    m.plays = small_trf<32>("{} plays", item.plays);
                    m.dur = format_listen_time(item.seconds);
                    m.pw = p.measure(m.plays, plays_st);
                    m.dw = p.measure(m.dur, dur_st);
                    metric_col_w = std::max({metric_col_w, std::ceil(m.pw), std::ceil(m.dw)});
                    if (show_src) {
                        m.src = source_short_label(env_.providers, item.track.source, item.track.instance);
                        source_col_w = std::max(source_col_w, std::ceil(p.measure(m.src, src_st)) + 22.f);
                    }
                }
                metric_col_w = std::min(metric_col_w + 4.f, 92.f);
                source_col_w = std::min(source_col_w, 90.f);

                ui.push_id(ui.id("stats-tracks"));
                for (size_t i = 0; i < n_tracks; ++i) {
                    const float in = ui.cascade(since, static_cast<int>(i));
                    const Rect row{body.x + rank_dx - 4.f, list_y + static_cast<float>(i) * row_h + (1 - in) * 12.f, left_w + 8.f, row_h};
                    if (row.bottom() < clip.y || row.y > clip.bottom()) {
                        continue;
                    }
                    Fade row_fade(p, in);
                    const Track &track = stats.top_tracks[i].track;
                    const auto &m = rows[i];
                    const ui::Id tid = ui.id(static_cast<uint64_t>(i));
                    const ui::Id play_id = ui::sub_id(tid, 1), like_id = ui::sub_id(tid, 3);
                    const bool on = playback_.is_active(track), pointed = ui.hovering(row) || ui.is_active(tid) || ui.is_active(play_id) || ui.is_active(like_id);
                    const float hot = ui.anim_zero(tid, pointed ? 1.f : 0.f, pace::quick);
                    const float on_k = ui.anim_zero(ui::sub_id(tid, 4), on ? 1.f : 0.f, pace::steady);
                    if (hot > 0 || on_k > 0.01f) {
                        p.rect(row.inset(0, 2), t.fill(hot).mix(t.accent.with_alpha(0.065f + 0.045f * hot), on_k), t.radius_s());
                    }
                    const Rect idx_r{row.x + 4, row.y, 32, row.h};
                    if (hot > 0.01f) {
                        Fade fade(p, hot);
                        ui::Enabled live(ui, pointed, 1.f);
                        if (ui.icon_button(play_id, ui::center(idx_r, 30, 30), on && playback_.playing() ? "pause-fill" : "play-fill", 14)) {
                            playback_.is_current(track) ? playback_.toggle() : playback_.play(stats_tracks_, static_cast<int>(i));
                        }
                    }
                    if (const float rest_a = 1.f - hot; rest_a > 0.01f) {
                        if (on_k > 0.01f) {
                            Fade fade(p, rest_a * on_k);
                            live_equalizer(ui, ui::sub_id(tid, 2), ui::center(idx_r, 14, 14), t.accent);
                        }
                        if (on_k < 0.99f) {
                            Fade fade(p, rest_a * (1.f - on_k));
                            ui.label(idx_r, int_text(i + 1), t.style(type::label, i < 3 ? t.accent : t.faint(), (i < 3 ? text::semibold : 0) | text::tabular_nums), Align::center);
                        }
                    }
                    const Rect art{idx_r.right() + 4, row.y + (row.h - 40) / 2, 40, 40};
                    cover(ui, art, track.cover, t.radius_s());

                    const float metric_right = row.right() - 10.f;
                    p.text(metric_right - std::min(m.pw, metric_col_w), row.y + 25.f, m.plays, plays_st, metric_col_w);
                    p.text(metric_right - std::min(m.dw, metric_col_w), row.y + 43.f, m.dur, dur_st, metric_col_w);

                    float right_edge = metric_right - metric_col_w - 8.f;
                    const bool liked = library_.liked(track);
                    if (const float heart_a = liked ? 1.f : hot; heart_a > 0.01f) {
                        Fade fade(p, heart_a);
                        ui::Enabled live(ui, liked || pointed, 1.f);
                        heart(ui, like_id, {right_edge - 32.f, row.y + (row.h - 32.f) / 2, 32.f, 32.f}, track, 16, &toggled_like);
                    }
                    right_edge -= 36.f;
                    if (source_col_w > 0.f) {
                        const float sx0 = right_edge - source_col_w;
                        p.icon(platform(track.source).logo, {sx0, row.y + (row.h - 14.f) / 2, 14.f, 14.f}, src_st.color);
                        ui.label({sx0 + 18.f, row.y, source_col_w - 18.f, row.h}, m.src, src_st);
                        right_edge -= source_col_w + 12.f;
                    }
                    const float tx = art.right() + 12.f, tw = std::max(0.f, right_edge - tx);
                    p.text(tx, row.y + 25.f, track.title, t.style(type::body, t.text.mix(t.accent, on_k), on ? text::medium : 0), tw);
                    p.text(tx, row.y + 43.f, track.artist, t.style(type::caption, t.text_dim), tw);

                    const auto it = ui.interact(tid, row);
                    if (it.double_clicked) {
                        playback_.play(stats_tracks_, static_cast<int>(i));
                    } else if (it.right_clicked) {
                        shell_.tracks.menu(ui, it.px, it.py, stats_tracks_, static_cast<int>(i));
                    }
                }
                ui.pop_id();
            }

            if (n_artists > 0) {
                const float artists_y = std::lerp(tracks_block_h > 0 ? y + tracks_block_h + 26.f : y, y, rank_y_k);
                section_heading(ui, right_x + rank_dx, artists_y, right_w, lyren::tr("Top artists"), int_text(n_artists));
                const float list_y = artists_y + 36.f;
                const auto dur_st = t.style(type::label, t.text, text::medium | text::tabular_nums);
                const auto sub_st = t.style(type::caption, t.text_dim, text::tabular_nums);
                std::array<std::pair<SmallText<24>, float>, 10> durs;
                float dur_col_w = 0.f;
                for (size_t i = 0; i < n_artists; ++i) {
                    durs[i].first = format_listen_time(stats.top_artists[i].seconds);
                    durs[i].second = p.measure(durs[i].first, dur_st);
                    dur_col_w = std::max(dur_col_w, std::ceil(durs[i].second));
                }
                dur_col_w = std::min(dur_col_w + 4.f, 88.f);

                const int64_t top_artist_sec = std::max<int64_t>(1, stats.top_artists.front().seconds);
                ui.push_id(ui.id("stats-artists"));
                for (size_t i = 0; i < n_artists; ++i) {
                    const float in = ui.cascade(since, static_cast<int>(i));
                    const Rect row{right_x + rank_dx - 4.f, list_y + static_cast<float>(i) * row_h + (1 - in) * 12.f, right_w + 8.f, row_h};
                    if (row.bottom() < clip.y || row.y > clip.bottom()) {
                        continue;
                    }
                    Fade row_fade(p, in);
                    const auto &art = stats.top_artists[i];
                    const ui::Id aid = ui.id(static_cast<uint64_t>(i));
                    const bool clickable = !art.artist_id.empty();
                    const auto it = clickable ? ui.interact(aid, row) : ui::Interaction{};
                    if (clickable && it.hovered) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    const auto [hot, down] = clickable ? ui.feel(aid, it, pace::quick) : ui::Feel{};
                    if (hot > 0) {
                        p.rect(row.inset(down, 2 + down), t.fill(hot), t.radius_s());
                    }
                    ui.label({row.x + 4, row.y, 24, row.h}, int_text(i + 1), t.style(type::label, i < 3 ? t.accent : t.faint(), (i < 3 ? text::semibold : 0) | text::tabular_nums),
                             Align::center);
                    const Rect disc = Rect{row.x + 32.f, row.y + (row.h - 36.f) / 2 - hot, 36.f, 36.f}.inset(down * 0.8f);
                    cover(ui, disc, art.cover, disc.w * 0.5f, "user");

                    const float dur_right = row.right() - 10.f, nx = row.x + 80.f;
                    p.text(dur_right - std::min(durs[i].second, dur_col_w), row.y + 25.f, durs[i].first, dur_st, dur_col_w);
                    p.text(nx, row.y + 25.f, art.name, t.style(type::body, t.text, text::medium), std::max(0.f, dur_right - dur_col_w - nx - 10.f));
                    const auto plays_t = small_trf<32>("{} plays", art.plays);
                    const auto songs_t = art.tracks > 1 ? small_trf<32>("{} songs", art.tracks) : SmallText<32>{};
                    const auto sub =
                        art.tracks > 1 ? small_format<64>("{}, {}", std::string_view(plays_t), std::string_view(songs_t)) : small_format<64>("{}", std::string_view(plays_t));
                    const float sub_w = p.text(nx, row.y + 43.f, sub, sub_st, std::max(0.f, dur_right - nx));

                    if (const float bar_max_w = std::min(96.f, dur_right - (nx + sub_w + 14.f)); bar_max_w >= 28.f) {
                        const float share = std::clamp(static_cast<float>(art.seconds) / static_cast<float>(top_artist_sec), 0.f, 1.f);
                        const float bw = std::max(3.f, ui.spring(ui::sub_id(aid, 1), bar_max_w * share, 300.f) * in);
                        const Rect meter{dur_right - bar_max_w, row.y + 38.f, bar_max_w, 3.f};
                        p.rect(meter, t.fill(1.4f), 1.5f);
                        p.rect({meter.x, meter.y, std::min(bw, meter.w), meter.h}, t.accent.with_alpha(i < 3 ? 0.80f : 0.48f), 1.5f);
                    }
                    if (clickable && it.clicked) {
                        open_artist = Card{.kind = CardKind::artist, .source = art.source, .instance = art.instance, .id = art.artist_id, .title = art.name, .cover = art.cover};
                        last_card_cov_ = disc;
                        last_card_round_ = true;
                    }
                }
                ui.pop_id();
            }
            ui.pop_id();
        }

        ui.pop_clip();
        if (pinned > 0.01f) {
            p.raise(hdr_mark, hdr_end);
        }
        ui.end_scroll();

        if (toggled_like) {
            library_.toggle_like(std::move(*toggled_like));
        }
        if (go_recent) {
            browser_.open(Page::recent);
        } else if (open_artist) {
            open_captured_card(*open_artist);
        }
    }

    void Pages::artist_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        Browser::Artist &a = *browser_.route().artist;
        const Card &c = browser_.route().card;
        const Rect frame = page_frame(r);
        const float play_w = ui.button_width(lyren::tr("Play all"), true);
        const float shuffle_full = ui.button_width(lyren::tr("Shuffle"), true);
        const bool show_follow = a.info && provider(c).capabilities.follow_artists;
        const float follow_full = show_follow ? std::max(ui.button_width(lyren::tr("Following"), true), ui.button_width(lyren::tr("Follow"), true)) : 0.f;
        const float wide_w = play_w + 10.f + shuffle_full + (show_follow ? 10.f + follow_full : 0.f);
        const float compact_w = play_w + 8.f + control::medium + (show_follow ? 8.f + control::medium : 0.f);
        const HeaderLayout lay = resolve_header(ui, r, frame, wide_w, compact_w, browser_.route().serial, artist_visit_, artist_compact_, artist_stacked_, ui.id("artist-compact"),
                                                ui.id("artist-stacked"));
        const float hero_bottom_rel = std::max(28.f + lay.art_d, (lay.action_y - r.y) + lay.btn_h);
        const float bar_top_rel = hero_bottom_rel + 22.f;
        const float content_top_rel = bar_top_rel + 38.f + 10.f;

        const std::vector<Track> &songs = a.songs.tracks;
        Listing &res = a.tab == 0 ? a.songs : a.tab == 1 ? a.albums : a.intro;
        const bool is_empty = a.tab == 2 ? a.sections.empty() : res.size() == 0;
        const ui::Id page_scroll = scroll_id(ui, "artist");
        const ui::Id songs_id = scroll_id(ui, "artist-songs");
        const ui::Id albums_id = scroll_id(ui, "artist-albums");

        float tab_body_h = 0.f;
        if (!is_empty) {
            if (a.tab == 0) {
                const size_t shown_n = shell_.tracks.prepare_count(songs_id, songs);
                tab_body_h = 42.f + (shown_n > 0 ? static_cast<float>(shown_n) * 56.f + 16.f : 188.f);
            } else if (a.tab == 1) {
                const CardGrid g(ui, albums_id, frame.w, 150.f);
                tab_body_h = 12.f + g.height(a.albums.cards.size()) + (a.albums.loading ? 64.f : 20.f);
            } else {
                tab_body_h = 8.f + measure_prose(p, t, frame.w - 8.f, a.sections, intro_wrapped_, intro_ends_);
            }
        }
        const float err_banner_h = (!is_empty && !res.error.empty()) ? 32.f : 0.f;
        const float total_h = is_empty ? r.h : std::max(r.h, content_top_rel + tab_body_h + err_banner_h + 8.f);
        const float off = ui.begin_scroll(page_scroll, r, total_h);
        const Rect scroll_clip = ui.clip();
        const float pinned = !is_empty ? smooth01((off - (hero_bottom_rel - 44.f)) / 44.f) : 0.f;

        const std::string &avatar = a.info ? a.info->avatar : c.cover;
        const std::string_view artist_name = a.info ? std::string_view(a.info->name) : std::string_view(c.title);
        const size_t sticky_mark = p.mark();
        draw_detail_sticky_bar(ui, r, frame, scroll_clip, pinned, avatar, true, "user", artist_name, songs);
        const size_t sticky_end = p.mark();

        const Rect head{frame.x, r.y + 28.f - off, frame.w, lay.art_d};
        const Rect cov{head.x, head.y, lay.art_d, lay.art_d};
        const float action_y = lay.action_y - off;
        const CoverMorph morph = resolve_cover_morph(ui, Page::artist, cov, lay.art_d * 0.5f);
        size_t cov_mark = 0, cov_end = 0;
        const float head_a = 1.f - smooth01((off - (hero_bottom_rel - 64.f)) / 44.f);
        if (head_a > 0.005f) {
            Fade head_fade(p, head_a);
            ui::Enabled head_live(ui, head_a > 0.35f, 1.f);
            cov_mark = p.mark();
            {
                const float saved_a = p.alpha();
                if (morph.k < 1.f) {
                    p.set_alpha(std::lerp(shell_.page_alpha() * head_a, saved_a, morph.k));
                }
                cover(ui, morph.rect, avatar, morph.radius, "user");
                p.set_alpha(saved_a);
            }
            cov_end = p.mark();
            if (const auto it = ui.interact(ui.id("artist-link"), cov); it.right_clicked) {
                shell_.dialogs.link_menu(ui, it.px, it.py, c);
            } else if (it.clicked && !avatar.empty()) {
                shell_.dialogs.show_picture(ui, avatar, 1);
            } else if (it.hovered && !avatar.empty()) {
                ui.cursor = wl::Cursor::pointer;
            }
            {
                Fade text_fade(p, std::lerp(0.65f, 1.f, morph.text_in));
                const float text_shift = std::round(4.f * lay.sk) + (1.f - morph.text_in) * 6.f;
                ui.label({lay.tx, head.y + 2 + text_shift, lay.tw, 16}, lyren::tr("Artists"), t.style(type::micro, t.faint(), text::semibold));
                ui.label({lay.tx, head.y + 20 + text_shift, lay.tw, std::round(std::lerp(38.f, 30.f, lay.ck))}, artist_name,
                         t.style(lay.ck > 0.5f ? type::title : type::display, t.text, text::semibold));
                std::string about(lyren::tr(a.error));
                if (a.info) {
                    about = lyren::trf("{} songs, {} albums", a.info->songs, a.info->albums);
                    if (!a.info->alias.empty()) {
                        about = a.info->alias + " · " + about;
                    }
                }
                ui.label({lay.tx, head.y + std::round(std::lerp(62.f, 52.f, lay.ck)) + text_shift, lay.tw, 20}, about, t.style(type::label, t.text_dim));
            }
            {
                Fade act_fade(p, std::lerp(0.65f, 1.f, morph.act_in));
                const float ay = action_y + (1.f - morph.act_in) * 6.f;
                const float bx = play_buttons(ui, lay.action_x, ay, songs, lay.btn_h, lay.ck);
                if (show_follow) {
                    collection_button(ui, bx, ay, lay.btn_h, lay.ck);
                }
            }
        }

        const float cut_y = pinned > 0.01f ? std::lerp(scroll_clip.y, r.y + sticky_bar_h, smooth01(pinned / 0.35f)) : scroll_clip.y;
        ui.push_clip({scroll_clip.x, cut_y, scroll_clip.w, std::max(0.f, scroll_clip.bottom() - cut_y)});

        // Songs and albums load a page at a time as they scroll; each tab loads the first time it is picked.
        const std::array<std::string_view, 3> tabs = {lyren::tr("Songs"), lyren::tr("Albums"), lyren::tr("About")};
        const Rect bar{head.x, r.y + bar_top_rel - off, head.w, 38};
        p.rect({bar.x, bar.bottom() - 1, bar.w, 1}, t.line());
        const bool busy = res.loading || a.loading;
        const bool has_err = !res.error.empty() || !a.error.empty();
        const float retry_w = ui.button_width(lyren::tr("Retry"), true);
        const Rect retry{bar.right() - retry_w, bar.y + (bar.h - control::small) / 2, retry_w, control::small};
        float bar_reserve = !busy && has_err ? retry_w + 16.f : busy ? 32.f : 0.f;
        if (a.tab == 0 && provider(c).capabilities.artist_song_sort && bar.w >= 420.f) {
            const std::array<std::string_view, 2> sort_labels{lyren::tr("Popular"), lyren::tr("Newest")};
            const auto sst = t.style(type::label, {}, text::medium);
            const float sort_w = std::ceil(p.measure(sort_labels[0], sst)) + std::ceil(p.measure(sort_labels[1], sst)) + 40.f;
            int sort_idx = a.newest ? 1 : 0;
            if (ui.segmented(ui.id("artist-song-sort"), {bar.right() - bar_reserve - sort_w, bar.y + (bar.h - 28.f) / 2, sort_w, 28.f}, sort_labels, sort_idx, true)) {
                browser_.set_artist_song_sort(sort_idx == 1);
            }
            bar_reserve += sort_w + 12.f;
        }
        if (page_tabs(ui, ui.id("artist-tabs"), {bar.x, bar.y, std::max(0.f, bar.w - bar_reserve), bar.h}, std::span(tabs).first(provider(c).capabilities.artist_intro ? 3 : 2),
                      a.tab)) {
            if (off > hero_bottom_rel) {
                ui.scroll_to(page_scroll, hero_bottom_rel, false);
            }
            browser_.load_artist_tab(a.tab);
        }
        Listing &cur = a.tab == 0 ? a.songs : a.tab == 1 ? a.albums : a.intro;
        Rect content{head.x - 12, bar.bottom() + 10, head.w + 24, std::max(180.f, r.bottom() - (bar.bottom() + 10) - 8)};
        bool near_end = false;
        int clicked = -1;
        {
            Fade fade(p, tab_enter(ui, content));
            if (cur.loading || a.loading) {
                ui.spinner(ui::center({bar.right() - 30, bar.y + (bar.h - 30) / 2, 30, 30}, 16, 16), t.text_dim, 2);
            } else if ((!cur.error.empty() || !a.error.empty()) && ui.button(ui.id("artist-retry"), retry, lyren::tr("Retry"), ui::ButtonKind::secondary, "refresh-cw")) {
                if (!a.error.empty()) {
                    browser_.reload_artist();
                }
                if (!cur.error.empty()) {
                    browser_.load_artist_tab(a.tab, true);
                }
            }
            const bool cur_empty = a.tab == 2 ? a.sections.empty() : cur.size() == 0;
            const std::array looks{Placeholder::rows, Placeholder::cards, Placeholder::spinner};
            const bool drew_status = cur_empty && page_status(ui, a.tab == 1 ? content.inset(12, 12) : content, cur.loading || (!cur.loaded && cur.error.empty()), cur.error, false,
                                                              looks[static_cast<size_t>(a.tab)]);
            if (!drew_status) {
                if (cur_empty && cur.loaded) {
                    empty(ui, content, a.tab == 2 ? "user" : "music", lyren::tr(a.tab == 2 ? "No biography available" : "Nothing here yet"));
                } else if (!cur_empty) {
                    const double since = std::max({browser_.entered + 0.04, browser_.tab_since, cur.since});
                    switch (a.tab) {
                        case 0: {
                            const Tracks::ScrollHost host{
                                .scroll_id = page_scroll,
                                .viewport = r,
                                .offset = off,
                                .list_top_rel = content_top_rel,
                                .sticky_top = pinned > 0.01f ? sticky_bar_h : 0.f,
                            };
                            near_end = shell_.tracks.list(ui, {content.x, content.y, content.w, tab_body_h}, songs_id, songs, since, &host);
                            break;
                        }
                        case 1: {
                            const Rect inner = content.inset(12, 0);
                            const Rect grid_r{inner.x, content.y + 12, inner.w, 0};
                            clicked = card_grid(ui, grid_r, albums_id, a.albums.cards, false, since);
                            if (clicked >= 0) {
                                capture_grid_card(ui, grid_r, albums_id, a.albums.cards, clicked, false);
                            }
                            near_end = content.y + tab_body_h < r.bottom() + 400;
                            if (a.albums.loading) {
                                ui.spinner(ui::center({inner.x, content.y + tab_body_h - 64, inner.w, 64}, 20, 20), t.text_dim, 2);
                            }
                            break;
                        }
                        default:
                            if (&cur != &res) {
                                measure_prose(p, t, content.w - 32.f, a.sections, intro_wrapped_, intro_ends_);
                            }
                            draw_prose(ui, content.x + 16.f, content.y + 8.f, content.w - 32.f, a.sections, intro_wrapped_, intro_ends_);
                            break;
                    }
                    if (!cur.error.empty()) {
                        ui.label({content.x + 12.f, content.y + tab_body_h, content.w - 24.f, 32.f}, lyren::tr(cur.error), t.style(type::caption, t.danger));
                    }
                }
            }
        }

        ui.pop_clip();
        if (pinned > 0.01f) {
            p.raise(sticky_mark, sticky_end);
        } else if (morph.k < 1.f && cov_end > cov_mark) {
            p.raise(cov_mark, cov_end);
        }
        ui.end_scroll();

        if (near_end) {
            browser_.load_artist_tab(a.tab);
        }
        // Last: opening an album replaces the route this page draws from.
        if (clicked >= 0) {
            open_captured_card(a.albums.cards[static_cast<size_t>(clicked)]);
        }
    }

    // Each search starts its lists from the top; each platform's tabs keep their own places.
    ui::Id Pages::search_scroll_id(ui::Ui &ui, int tab) const {
        const auto &sk = browser_.search_source();
        const uint64_t source_hash = static_cast<uint64_t>(std::to_underlying(sk.source)) ^ (std::hash<std::string_view>{}(sk.instance) * 0x9e3779b97f4a7c15ull);
        return ui::sub_id(ui::sub_id(ui.id("search-results"), browser_.search_serial()), source_hash * 5 + static_cast<uint64_t>(tab));
    }

    void Pages::search_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        const auto &entries = env_.providers.entries();
        SourceKey sk = browser_.search_source();
        if (!env_.providers.contains(sk.source, sk.instance)) {
            sk = browser_.active_key();
        }
        const auto &search_provider = env_.provider(sk.source, sk.instance);
        const std::string_view source_short = source_short_label(env_.providers, sk.source, sk.instance);
        const std::array<std::string_view, 5> tabs = {lyren::tr("Tracks"), lyren::tr("Albums"), lyren::tr("Artists"), lyren::tr("Playlists"), lyren::tr("Users")};
        const std::array kinds = {lyren::tr("songs"), lyren::tr("albums"), lyren::tr("artists"), lyren::tr("playlists"), lyren::tr("users")};

        std::inplace_vector<const SourceEntry *, 16> searchable;
        int active_src_idx = 0;
        for (const auto &entry : entries) {
            if (std::ranges::any_of(entry.provider->capabilities.search, std::identity{})) {
                if (entry.source == sk.source && entry.instance == sk.instance) {
                    active_src_idx = static_cast<int>(searchable.size());
                }
                if (searchable.size() < searchable.capacity()) {
                    searchable.push_back(&entry);
                }
            }
        }

        const std::string heading = '"' + browser_.searched() + '"';
        int &tab = browser_.search_tab();
        const auto tab_enabled = search_provider.capabilities.search;
        const ui::Id scroll = search_scroll_id(ui, tab);
        Listing &shown = browser_.results(tab);

        // Native proportional Lyren segmented switcher aligned with the page title; collapses to a native chip menu when narrow.
        float title_max_w = body.w;
        if (searchable.size() > 1) {
            const auto sw_st = t.style(type::label, {}, text::medium);
            const float sw_y = r.y + metrics::page_top + (38.f - control::medium) / 2;
            std::inplace_vector<std::string_view, 16> labels;
            float inline_w = 0.f;
            for (const auto *entry : searchable) {
                const std::string_view lbl = lyren::tr(entry->short_name);
                labels.push_back(lbl);
                inline_w += std::ceil(p.measure(lbl, sw_st)) + 24.f;
            }
            const float title_natural = std::ceil(p.measure(heading, t.style(type::display, {}, text::semibold)));
            const float min_title_w = std::min(title_natural + 16.f, 220.f);
            const bool inline_switcher = searchable.size() <= 6 && inline_w + min_title_w + 24.f <= body.w;
            if (inline_switcher) {
                const float sw_x = body.right() - inline_w;
                int picked_src = active_src_idx;
                if (ui.segmented(ui.id("search-source"), {sw_x, sw_y, inline_w, control::medium}, labels, picked_src, true)) {
                    const auto *entry = searchable[static_cast<size_t>(picked_src)];
                    browser_.switch_search_source(entry->source, entry->instance);
                }
                title_max_w = std::max(100.f, sw_x - body.x - 20.f);
            } else {
                const float cw = std::min(ui.chip_width(source_short, true, true), std::max(84.f, body.w - 140.f));
                const Rect pill{body.right() - cw, sw_y + (control::medium - 30.f) / 2, cw, 30.f};
                if (ui.chip(ui.id("search-source"), pill, source_short, true, "chevron-down", platform(sk.source).logo)) {
                    std::vector<ui::MenuItem> menu;
                    menu.reserve(searchable.size());
                    for (size_t i = 0; i < searchable.size(); ++i) {
                        const auto *entry = searchable[i];
                        menu.push_back({.icon = std::string(platform(entry->source).logo),
                                        .label = std::string(lyren::tr(entry->name)),
                                        .action =
                                            [this, source = entry->source, inst = entry->instance] {
                                                browser_.switch_search_source(source, inst);
                                            },
                                        .checked = static_cast<int>(i) == active_src_idx});
                    }
                    ui.open_menu(pill.x, pill.bottom() + 6, std::move(menu));
                }
                title_max_w = std::max(100.f, pill.x - body.x - 16.f);
            }
        }

        ui.label({body.x, r.y + 28, title_max_w, 38}, heading, t.style(type::display, t.text, text::semibold));
        const std::string sub_text = shown.loaded                             ? lyren::trf("{}{} {} found", shown.more() ? lyren::tr("About ") : "", shown.total, kinds[tab])
                                     : !shown.loading && !shown.error.empty() ? lyren::trf("Could not search {}", source_short)
                                                                              : lyren::trf("Searching {}", source_short);
        ui.label({body.x, r.y + 70, body.w, 20}, sub_text, t.style(type::label, t.text_dim));

        const Rect tab_bar{body.x, r.y + 96.f, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());
        constexpr float tab_act_h = 30.f;
        const float action_w = shown.error.empty() ? tab_act_h : ui.button_width(lyren::tr("Retry"), true);
        const Rect action_r{tab_bar.right() - action_w, tab_bar.y + (tab_bar.h - tab_act_h) / 2, action_w, tab_act_h};
        auto reload = [&] {
            if (shown.error.empty()) {
                shown = {};
                browser_.reset_selection();
                ui.scroll_to(scroll, 0);
            }
            browser_.load_results(tab, true);
        };
        if (shown.loading) {
            ui.spinner(ui::center({tab_bar.right() - tab_act_h, action_r.y, tab_act_h, tab_act_h}, 16, 16), t.text_dim, 2);
        } else if (shown.error.empty()) {
            if (ui.icon_button(ui.id("search-refresh"), action_r, "refresh-cw", 16, false, lyren::tr("Refresh"))) {
                reload();
            }
        } else if (ui.button(ui.id("search-refresh"), action_r, lyren::tr("Retry"), ui::ButtonKind::secondary, "refresh-cw")) {
            reload();
        }
        if (page_tabs(ui, ui.id("search-tabs"), {tab_bar.x, tab_bar.y, std::max(0.f, action_r.x - 10 - tab_bar.x), tab_bar.h}, tabs, tab, tab_enabled)) {
            browser_.ensure();
        }

        // Tab content slides toward the tab or platform that was picked.
        Rect content{body.x - 12, tab_bar.bottom() + 10, body.w + 24, r.bottom() - tab_bar.bottom() - 18};
        Fade fade(p, tab_enter(ui, content));
        const double since = std::max({browser_.entered, browser_.tab_since, shown.since});
        const bool is_empty = shown.size() == 0;
        if (is_empty && shown.more() && shown.error.empty()) {
            browser_.load_results(tab);
        }
        const std::array looks{Placeholder::rows, Placeholder::cards, Placeholder::faces, Placeholder::cards, Placeholder::faces};
        if (is_empty && page_status(ui, tab ? content.inset(12, 12) : content, shown.loading, shown.error, false, looks[static_cast<size_t>(tab)])) {
            return;
        }
        if (is_empty && shown.loaded && !shown.more()) {
            return empty(ui, content, "search", lyren::tr("No results found"));
        }
        if (!shown.error.empty()) {
            ui.label(ui::cut_bottom(content, 32).inset(12, 0), lyren::tr(shown.error), t.style(type::caption, t.danger));
        }
        if (tab == 0) {
            if (shell_.tracks.list(ui, content, scroll, shown.tracks, since)) {
                browser_.load_results(0);
            }
            return;
        }
        bool near_end;
        const int i = grid_view(ui, content, scroll, shown.cards, tab == 2 || tab == 4, since, shown.loading, near_end);
        if (near_end) {
            browser_.load_results(tab);
        }
        if (i >= 0) {
            open_captured_card(shown.cards[static_cast<size_t>(i)]);
        }
    }

    void Pages::local_page(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect body = page_frame(r);
        static const std::vector<Track> no_tracks;
        static const std::vector<Card> no_cards;
        static const std::vector<std::string> no_folders;
        const bool has_local = local_ != nullptr;
        const bool scanning = has_local && local_->scanning();
        const auto &tracks = has_local ? local_->all_tracks() : no_tracks;
        const auto &albums = has_local ? local_->all_albums() : no_cards;
        const auto &artists = has_local ? local_->all_artists() : no_cards;
        const auto &folders = has_local ? local_->folders() : no_folders;

        std::string sub;
        if (scanning) {
            sub = std::string(lyren::tr("Scanning folders..."));
        } else if (folders.empty() && tracks.empty()) {
            sub = std::string(lyren::tr("Audio files on this device"));
        } else {
            sub = lyren::trf("{} songs, {} albums, {} artists", tracks.size(), albums.size(), artists.size());
        }
        page_title(ui, body, r.y + 28, lyren::tr("Local library"), sub);

        const Rect tab_bar{body.x, r.y + 96, body.w, 38};
        p.rect({tab_bar.x, tab_bar.bottom() - 1, tab_bar.w, 1}, t.line());

        float right = tab_bar.right();
        constexpr float local_act_h = 30.f;
        const Rect scan_r{right - local_act_h, tab_bar.y + (tab_bar.h - local_act_h) / 2, local_act_h, local_act_h};
        if (scanning) {
            ui.spinner(ui::center(scan_r, 16, 16), t.text_dim, 2);
        } else if (has_local && ui.icon_button(ui.id("local-rescan"), scan_r, "refresh-cw", 16, false, lyren::tr("Rescan"))) {
            local_->rescan();
        }
        right = scan_r.x - 8;

        const auto folders_lbl = lyren::tr("Folders");
        const float local_ck = ui.spring(ui.id("local-compact"), r.w < 640 ? 1.f : 0.f, 240.f);
        const float folders_full = ui.button_width(folders_lbl, true);
        const float fw = std::round(std::lerp(folders_full, local_act_h, local_ck));
        const Rect folders_r{right - fw, tab_bar.y + (tab_bar.h - local_act_h) / 2, fw, local_act_h};
        if (morph_button(ui, ui.id("local-folders"), folders_r, folders_lbl, ui::ButtonKind::secondary, "folder", local_ck, folders_full)) {
            shell_.dialogs.manage_local_folders(ui);
        }
        right = folders_r.x - 10;

        const std::array<std::string_view, 3> tabs = {lyren::tr("Songs"), lyren::tr("Albums"), lyren::tr("Artists")};
        page_tabs(ui, ui.id("local-tabs"), {tab_bar.x, tab_bar.y, std::max(0.f, right - tab_bar.x), tab_bar.h}, tabs, local_tab_);

        if (folders.empty() && tracks.empty()) {
            const Rect area{body.x, tab_bar.bottom() + 12, body.w, std::max(0.f, r.bottom() - tab_bar.bottom() - 24)};
            const Rect box = ui::center(area, std::min(area.w, 380.f), 172);
            empty(ui, {box.x, box.y, box.w, 118}, "folder", lyren::tr("No music folders configured"), lyren::tr("Add folders to scan your local audio library"));
            const auto add_lbl = lyren::tr("Add music folder");
            const float bw = ui.button_width(add_lbl, true);
            if (ui.button(ui.id("local-add-folder"), {box.x + (box.w - bw) / 2, box.bottom() - control::large, bw, control::large}, add_lbl, ui::ButtonKind::primary,
                          "folder-plus")) {
                shell_.dialogs.manage_local_folders(ui);
            }
            return;
        }

        if (tracks.empty() && scanning) {
            page_status(ui, {body.x, tab_bar.bottom() + 16, body.w, std::max(0.f, r.bottom() - tab_bar.bottom() - 24)}, true, "", false,
                        local_tab_ == 0   ? Placeholder::rows
                        : local_tab_ == 1 ? Placeholder::cards
                                          : Placeholder::faces);
            return;
        }

        Rect content{body.x - 12, tab_bar.bottom() + 10, body.w + 24, std::max(0.f, r.bottom() - tab_bar.bottom() - 18)};
        Fade fade(p, tab_enter(ui, content));
        const double since = std::max(browser_.entered, browser_.tab_since);
        if (local_tab_ == 0) {
            if (tracks.empty()) {
                return empty(ui, content, "music", lyren::tr("No audio files found"), lyren::tr("Supported formats: MP3, FLAC, OGG, Opus, M4A, WAV"));
            }
            const Rect bar = ui::cut_top(content, control::medium + 10);
            play_buttons(ui, bar.x + 12, bar.y + 2, tracks, control::medium, local_ck);
            shell_.tracks.list(ui, content, ui::sub_id(scroll_id(ui, "local-songs"), 0), tracks, since);
            return;
        }
        const auto &cards = local_tab_ == 1 ? albums : artists;
        if (cards.empty()) {
            return empty(ui, content, local_tab_ == 1 ? "disc-album" : "mic-vocal", lyren::tr(local_tab_ == 1 ? "No albums found" : "No artists found"));
        }
        bool near_end = false;
        const int clicked = grid_view(ui, content, ui::sub_id(scroll_id(ui, "local-grid"), static_cast<uint64_t>(local_tab_)), cards, local_tab_ == 2, since, false, near_end);
        if (clicked >= 0) {
            open_captured_card(cards[static_cast<size_t>(clicked)]);
        }
    }

    int Pages::grid_view(ui::Ui &ui, Rect r, ui::Id id, const std::vector<Card> &cards, bool round, double since, bool loading, bool &near_end) {
        const Rect inner = r.inset(12, 0);
        const CardGrid g(ui, id, inner.w, round ? 130 : 150);
        const float h = 12 + g.height(cards.size()) + (loading ? 64 : 20);
        const float off = ui.begin_scroll(id, r, h);
        const Rect grid_r{inner.x, r.y + 12 - off, inner.w, 0};
        const int i = card_grid(ui, grid_r, id, cards, round, since);
        if (i >= 0) {
            capture_grid_card(ui, grid_r, id, cards, i, round);
        }
        near_end = r.y + h - off < r.bottom() + 400;
        if (loading) {
            ui.spinner(ui::center({inner.x, r.y + h - off - 64, inner.w, 64}, 20, 20), ui.theme().text_dim, 2);
        }
        ui.end_scroll();
        return i;
    }

    void Pages::list_page(ui::Ui &ui, Rect r, const std::vector<Track> &tracks, bool loading, std::string_view list_error, double since) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Card &c = browser_.route().card;
        const Page page = browser_.route().page;
        const auto &list = browser_.route().list;
        const auto *playlist = list ? list->playlist.get() : nullptr;

        struct ActionSpec {
            std::string_view id;
            std::string_view icon;
            std::string_view label;
            std::move_only_function<void(Rect)> run;
            ui::ButtonKind kind = ui::ButtonKind::secondary;
            float full_w = 0.f; // > 0 => morph_button; 0 => square icon button
            bool has_submenu = false;
            bool defer = false;

            float width(float height, float ck) const {
                return full_w > 0.f ? std::round(std::lerp(full_w, height, ck)) : height;
            }
        };

        std::inplace_vector<ActionSpec, 6> actions;
        auto add_pin = [&](std::string_view id, const Card &card_ref) {
            const bool pinned = pins_.is_list_pinned(card_ref);
            actions.push_back({id, pinned ? "pin-off" : "pin", lyren::tr(pinned ? "Remove offline cache" : "Cache offline"),
                               [this, card = card_ref, list](Rect) {
                                   if (list) {
                                       pins_.toggle_pin_list(card, list->tracks);
                                   }
                               },
                               pinned ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
        };
        auto add_refresh = [&](std::string_view id, Page target_page) {
            actions.push_back({id, "refresh-cw", lyren::tr("Refresh"), [this, list, c, target_page](Rect) {
                                   if (list) {
                                       spawn(browser_.load_list(list, target_page, c));
                                   }
                               }});
        };
        bool album_collect = false;
        float album_collect_full = 0.f;
        bool has_recent_tabs = false;
        float recent_tabs_w = 0.f;
        bool has_builtin_more = false;
        std::string_view more_id = "list-more";

        if (page == Page::album) {
            if (list && list->loaded) {
                if (provider(c).capabilities.collect_albums) {
                    album_collect = true;
                    album_collect_full = std::max(ui.button_width(lyren::tr("Saved"), true), ui.button_width(lyren::tr("Save"), true));
                }
                if (!list->tracks.empty()) {
                    add_pin("album-pin", c);
                }
                if (provider(c).capabilities.comments[1]) {
                    const bool active = shell_.comments_open(c.source, Subject::album, list->album.thread);
                    actions.push_back({"album-comments", "message-square", lyren::tr("Comments"),
                                       [this, c, thread = list->album.thread](Rect) {
                                           shell_.toggle_comments(c.source, Subject::album, thread, c.title, c.cover);
                                       },
                                       active ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
                }
            }
        } else if (page == Page::radar) {
            if (list && !list->loading) {
                add_refresh("radar-refresh", Page::radar);
            }
        } else if (page == Page::liked) {
            const auto &liked_card = shelf().liked;
            const auto &caps = provider().capabilities;
            if (provider().features.heartbeat && signed_in() && !liked_card.id.empty() && list && !list->tracks.empty()) {
                actions.push_back({"heartbeat", "heart-pulse", lyren::tr("Heartbeat"),
                                   [this, list](Rect) {
                                       if (!list || list->tracks.empty()) {
                                           return;
                                       }
                                       const auto &v = list->tracks;
                                       const size_t seed = browser_.selection().selected >= 0 && browser_.selection().selected < static_cast<int>(v.size())
                                                               ? static_cast<size_t>(browser_.selection().selected)
                                                               : playback_.random() % v.size();
                                       spawn(playback_.heartbeat(v[seed], library_.shelf(v[seed].source, v[seed].instance).liked.id));
                                   },
                                   ui::ButtonKind::tonal, ui.button_width(lyren::tr("Heartbeat"), true)});
            }
            if (signed_in() && caps.comments[2] && liked_card.commentable && !(liked_card.thread.empty() && liked_card.id.empty())) {
                const std::string &thread = liked_card.thread.empty() ? liked_card.id : liked_card.thread;
                const std::string art = playlist && !playlist->cover.empty() ? playlist->cover : liked_card.cover;
                const bool active = shell_.comments_open(c.source, Subject::playlist, thread);
                actions.push_back({"liked-comments", "message-square", lyren::tr("Comments"),
                                   [this, src = c.source, thread, art](Rect) {
                                       shell_.toggle_comments(src, Subject::playlist, thread, std::string(lyren::tr("Liked songs")), art);
                                   },
                                   active ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
            }
            if (signed_in() && !liked_card.id.empty() && list && !list->tracks.empty()) {
                add_pin("liked-pin", liked_card);
            }
            if (signed_in() && list && !list->loading) {
                add_refresh("liked-refresh", Page::liked);
            }
            has_builtin_more = signed_in() && ((playlist && !playlist->about.empty()) || (list && !list->tracks.empty()));
            more_id = "liked-more";
        } else if (page == Page::cloud) {
            if (signed_in() && list && !list->loading) {
                add_refresh("cloud-refresh", Page::cloud);
            }
        } else if (page == Page::recent) {
            has_recent_tabs = provider().features.recent_plays && signed_in();
            if (has_recent_tabs) {
                const auto seg_st = t.style(type::label, {}, text::medium);
                recent_tabs_w = std::max(160.f, std::ceil(p.measure(lyren::tr("This device"), seg_st)) + std::ceil(p.measure(lyren::tr("Cloud"), seg_st)) + 48.f);
                if (shelf().recent_tab == 1 && !shelf().recent_plays.loading) {
                    actions.push_back({"recent-refresh", "refresh-cw", lyren::tr("Refresh"), [this, src = browser_.active()](Rect) {
                                           spawn(library_.load_recent_plays(src, true));
                                       }});
                }
            }
            const auto stats_lbl = lyren::tr("Listening stats");
            actions.push_back({"open-stats", "bar-chart", stats_lbl,
                               [this](Rect) {
                                   browser_.open(Page::stats);
                               },
                               ui::ButtonKind::secondary, ui.button_width(stats_lbl, true), false, true});
        } else if (page == Page::local_playlist) {
            if (!local_pl_tracks_.empty()) {
                actions.push_back({"local-pl-export", "download", lyren::tr("Export"),
                                   [this, &ui, title = c.title, id = c.id](Rect anchor) {
                                       shell_.dialogs.export_playlist_menu(ui, anchor.x, anchor.bottom() + 6.f, title,
                                                                           local_pl_id_ == id ? local_pl_tracks_ : local_playlists_.tracks(id));
                                   },
                                   ui::ButtonKind::secondary, 0.f, true});
                actions.push_back({"local-pl-migrate", "arrow-left-right", lyren::tr("Migrate to platform"), [this, &ui, title = c.title, id = c.id](Rect) {
                                       shell_.dialogs.migrate_playlist(ui, title, local_pl_id_ == id ? local_pl_tracks_ : local_playlists_.tracks(id));
                                   }});
            }
            has_builtin_more = true;
            more_id = "local-pl-more";
        } else if (page == Page::playlist) {
            const auto &caps = provider(c).capabilities;
            const bool editable = c.owned && caps.playlist_edit;
            if (caps.collect_playlists && c.collectable && !c.owned && list) {
                const bool collected = library_.kept({c.source, c.instance}, Library::Preference::playlist, c.id, playlist ? playlist->collected : std::nullopt).value_or(false);
                const float w = std::max(ui.button_width(lyren::tr("Saved"), true), ui.button_width(lyren::tr("Save"), true));
                actions.push_back({"collect-playlist", collected ? "star-fill" : "star", collected ? lyren::tr("Saved") : lyren::tr("Save"),
                                   [this, c, collected](Rect) {
                                       library_.set_collected(c, !collected);
                                   },
                                   ui::ButtonKind::secondary, w});
            }
            if (caps.comments[2] && c.commentable) {
                const std::string thread = c.thread.empty() ? c.id : c.thread;
                const bool active = shell_.comments_open(c.source, Subject::playlist, thread);
                actions.push_back({"playlist-comments", "message-square", lyren::tr("Comments"),
                                   [this, c, thread](Rect) {
                                       shell_.toggle_comments(c.source, Subject::playlist, thread, c.title, c.cover);
                                   },
                                   active ? ui::ButtonKind::tonal : ui::ButtonKind::secondary});
            }
            if (list && !list->tracks.empty()) {
                add_pin("playlist-pin", c);
            }
            if (!editable && list && !list->loading) {
                add_refresh("playlist-refresh", Page::playlist);
            }
            has_builtin_more = editable || (list && !list->tracks.empty()) || (playlist && !playlist->about.empty());
            more_id = "playlist-more";
        }

        const float play_w = ui.button_width(lyren::tr("Play all"), true);
        const float shuffle_full = ui.button_width(lyren::tr("Shuffle"), true);
        const bool recent_reserve_refresh = has_recent_tabs && (shelf().recent_tab != 1 || shelf().recent_plays.loading);
        auto measure_actions = [&](float h, float ck, float gap) {
            float w = play_w + gap + std::round(std::lerp(shuffle_full, h, ck));
            if (album_collect) {
                w += gap + std::round(std::lerp(album_collect_full, h, ck));
            }
            if (has_recent_tabs) {
                w += gap + recent_tabs_w;
            }
            for (const auto &a : actions) {
                w += gap + a.width(h, ck);
            }
            if (recent_reserve_refresh) {
                w += gap + h;
            }
            if (has_builtin_more) {
                w += gap + h;
            }
            return w;
        };
        const float wide_actions_w = measure_actions(control::large, 0.f, 10.f);
        const float compact_actions_w = measure_actions(control::medium, 1.f, 8.f);

        const Rect frame = page_frame(r);
        const uint64_t visit = browser_.route().serial;
        const HeaderLayout lay =
            resolve_header(ui, r, frame, wide_actions_w, compact_actions_w, visit, list_visit_, list_compact_, list_stacked_, ui.id("list-compact"), ui.id("list-stacked"));
        if (lay.new_visit) {
            list_was_loading_ = false;
            list_art_prev_.clear();
        }
        latch_margin(list_recent_wrap_, lay.new_visit, has_recent_tabs ? (frame.w - compact_actions_w) : 1.f);
        const float rwk = has_recent_tabs ? ui.spring(ui::sub_id(ui.id("list-recent-wrap"), visit), list_recent_wrap_ ? 1.f : 0.f, 260.f) : 0.f;
        const float rw_y = smooth01(rwk / 0.55f);
        const float rw_x = smooth01((rwk - 0.40f) / 0.60f);

        const bool sticky_detail = page == Page::playlist || page == Page::local_playlist || page == Page::album;
        const bool built_in = page == Page::daily || page == Page::radar || page == Page::cloud || page == Page::liked || page == Page::recent || page == Page::pinned;
        const std::string_view display_title = built_in                                                                  ? lyren::tr(c.title)
                                               : !c.title.empty()                                                        ? std::string_view(c.title)
                                               : page == Page::album && !tracks.empty() && !tracks.front().album.empty() ? std::string_view(tracks.front().album)
                                               : page == Page::album                                                     ? lyren::tr("Album")
                                                                                                                         : lyren::tr("Playlist");
        const std::string_view detail_art = !c.cover.empty() ? std::string_view(c.cover) : !tracks.empty() ? std::string_view(tracks.front().cover) : std::string_view{};
        const std::string_view detail_placeholder = page == Page::album ? "disc-album" : "list-music";
        // When playlist metadata arrives with a different CDN cover URL, keep showing the previous ready cover until
        // the new one finishes decoding instead of flashing back to a blank skeleton.
        bool next_art_ready = false;
        if (!detail_art.empty()) {
            const uint32_t art_px = static_cast<uint32_t>(Images::tier(lay.art_d * p.scale()));
            const auto &next_art = images_.get(detail_art, art_px);
            next_art_ready = next_art.ready;
            if (next_art.ready && (list_art_prev_.empty() || list_art_prev_ == detail_art || ui.progress(next_art.ready_at, 320, ease::standard) >= 1.f)) {
                list_art_prev_ = detail_art;
            }
        }
        const ui::Id tracks_scroll = scroll_id(ui, "tracks");
        const float hero_bottom_rel = std::max(28.f + lay.art_d, (lay.action_y - r.y) + lay.btn_h + (has_recent_tabs ? std::round((lay.btn_h + 10.f) * rw_y) : 0.f));
        const float body_top_rel = hero_bottom_rel + 24.f;
        const float err_banner_h = (!tracks.empty() && !list_error.empty()) ? 40.f : 0.f;

        float tracks_h = 0.f;
        float total_h = r.h;
        float off = 0.f;
        float pinned = 0.f;
        Rect scroll_clip = ui.clip();
        size_t sticky_mark = 0, sticky_end = 0;
        if (sticky_detail) {
            if (!tracks.empty()) {
                const size_t shown_n = shell_.tracks.prepare_count(tracks_scroll, tracks);
                tracks_h = 42.f + (shown_n > 0 ? static_cast<float>(shown_n) * 56.f + 16.f : 188.f);
                total_h = std::max(r.h, body_top_rel + err_banner_h + tracks_h);
            }
            off = ui.begin_scroll(tracks_scroll, r, total_h);
            scroll_clip = ui.clip();
            pinned = !tracks.empty() ? smooth01((off - (hero_bottom_rel - 44.f)) / 44.f) : 0.f;
            sticky_mark = p.mark();
            const std::string_view sticky_art = (!detail_art.empty() && !next_art_ready && !list_art_prev_.empty()) ? std::string_view(list_art_prev_) : detail_art;
            draw_detail_sticky_bar(ui, r, frame, scroll_clip, pinned, sticky_art, false, detail_placeholder, display_title, tracks);
            sticky_end = p.mark();
        }

        const Rect head{frame.x, r.y + 28.f - off, frame.w, lay.art_d};
        const Rect cov{head.x, head.y, lay.art_d, lay.art_d};
        const float action_y = lay.action_y - off;
        const CoverMorph morph = resolve_cover_morph(ui, page, cov, t.radius_l());
        size_t cov_mark = 0, cov_end = 0;
        std::move_only_function<void()> deferred_nav;
        const float head_a = sticky_detail ? (1.f - smooth01((off - (hero_bottom_rel - 64.f)) / 44.f)) : 1.f;
        if (head_a > 0.005f) {
            Fade head_fade(p, head_a);
            ui::Enabled head_live(ui, head_a > 0.35f, 1.f);
            switch (page) {
                case Page::liked: {
                    const std::string_view art_url = playlist && !playlist->cover.empty() ? std::string_view(playlist->cover)
                                                     : !shelf().liked.cover.empty()       ? std::string_view(shelf().liked.cover)
                                                     : !tracks.empty()                    ? std::string_view(tracks.front().cover)
                                                                                          : std::string_view{};
                    if (!art_url.empty()) {
                        cover(ui, cov, art_url, t.radius_l(), "heart-fill");
                        const auto it = ui.interact(ui.id("list-link"), cov);
                        if (it.hovered) {
                            ui.cursor = wl::Cursor::pointer;
                        }
                        if (it.right_clicked && !shelf().liked.id.empty() && !share_url(shelf().liked).empty()) {
                            shell_.dialogs.link_menu(ui, it.px, it.py, shelf().liked);
                        } else if (it.clicked) {
                            shell_.dialogs.show_picture(ui, std::string(art_url), 1);
                        }
                    } else {
                        built_in_art(p, t, cov, special_hue(Page::liked), t.radius_l(), "heart-fill");
                    }
                    break;
                }
                case Page::recent:
                    built_in_art(p, t, cov, special_hue(Page::recent), t.radius_l(), "history");
                    break;
                case Page::pinned:
                    built_in_art(p, t, cov, special_hue(Page::pinned), t.radius_l(), "pin");
                    break;
                case Page::cloud:
                    built_in_art(p, t, cov, special_hue(Page::cloud), t.radius_l(), "cloud");
                    break;
                case Page::radar:
                    built_in_art(p, t, cov, 0.78f, t.radius_l(), "radio");
                    break;
                case Page::daily: {
                    built_in_art(p, t, cov, 0.98f, t.radius_l(), "");
                    const float day_fs = std::round(std::lerp(std::lerp(type::numeral + 8, 42.f, lay.ck), 32.f, lay.sk));
                    ui.label(cov, small_format<8>("{:02}", static_cast<unsigned>(browser_.today().day())), t.style(day_fs, white, text::semibold | text::tabular_nums),
                             Align::center);
                    break;
                }
                default: {
                    cov_mark = p.mark();
                    {
                        const float saved_a = p.alpha();
                        if (morph.k < 1.f) {
                            p.set_alpha(std::lerp(shell_.page_alpha() * head_a, saved_a, morph.k));
                        }
                        if (!detail_art.empty() && !list_art_prev_.empty() && list_art_prev_ != detail_art) {
                            // Keep showing the previous ready cover while a new URL loads, then cross-dissolve.
                            cover(ui, morph.rect, list_art_prev_, morph.radius, detail_placeholder);
                            const auto &next_art = images_.get(detail_art, static_cast<uint32_t>(Images::tier(morph.rect.w * p.scale())));
                            if (next_art.ready) {
                                Fade swap(p, ui.progress(next_art.ready_at, 320, ease::standard));
                                p.image(morph.rect, next_art.tex, morph.radius);
                                p.rect(morph.rect, {}, morph.radius, t.surface_edge(0.85f), 1);
                            }
                        } else {
                            cover(ui, morph.rect, detail_art, morph.radius, detail_placeholder);
                        }
                        p.set_alpha(saved_a);
                    }
                    cov_end = p.mark();

                    const auto it = ui.interact(ui.id("list-link"), cov);
                    if (it.hovered && !detail_art.empty()) {
                        ui.cursor = wl::Cursor::pointer;
                    }
                    if (it.right_clicked && (page == Page::playlist || page == Page::album)) {
                        shell_.dialogs.link_menu(ui, it.px, it.py, c);
                    } else if (it.clicked && !detail_art.empty()) {
                        shell_.dialogs.show_picture(ui, std::string(detail_art), 1);
                    }
                    break;
                }
            }

            {
                Fade text_fade(p, std::lerp(0.65f, 1.f, morph.text_in));
                const float text_shift = (1.f - morph.text_in) * 6.f;
                const float tx = lay.tx, tw = lay.tw;
                const TextStyle sub = t.style(type::label, t.text_dim);
                const auto *album = page == Page::album && list && list->loaded && !list->album.artist.empty() ? &list->album : nullptr;
                const bool rich_meta = album || (playlist && (!playlist->creator.empty() || !playlist->about.empty() || !playlist->tags.empty() || playlist->play_count >= 0 ||
                                                              playlist->subscribed_count >= 0));
                const bool has_about = rich_meta && (album ? album->about : playlist->about).find_first_not_of(" \t\r\n") != std::string::npos;
                const float about_a = has_about ? smooth01((0.5f - lay.ck) / 0.5f) : 0.f;
                const float title_y_inline = head.y + std::round(std::lerp(has_about ? 4.f : 12.f, 6.f, lay.ck));
                const float title_y = std::round(std::lerp(title_y_inline, head.y + 13.f, lay.sk)) + text_shift;
                const float title_h = std::round(std::lerp(38.f, 30.f, lay.ck));
                ui.label({tx, title_y, tw, title_h}, display_title, t.style(lay.ck > 0.5f ? type::title : type::display, t.text, text::semibold));
                const float sub_y = title_y + title_h + 6.f;
                if (rich_meta) {
                    const auto &author = album ? album->artist : playlist->creator;
                    const auto &id = album ? album->artist_id : playlist->creator_id;
                    const auto &about = album ? album->about : playlist->about;
                    const TextStyle author_st = t.style(type::label, t.text.mix(t.text_dim, 0.15f), text::medium);
                    const TextStyle stat_st = t.style(type::label, t.text_dim, text::tabular_nums);
                    const float right = tx + tw;
                    float mx = tx;
                    if (!author.empty()) {
                        const float aw = std::min(std::ceil(p.measure(author, author_st)) + 1.f, tw);
                        const Rect author_rect{mx, sub_y, aw, 22};
                        if (!id.empty() && (album || provider(c).capabilities.profiles)) {
                            if (ui.link(ui.id(album ? "album-artist" : "playlist-creator"), author_rect, author, author_st)) {
                                if (album) {
                                    const Card target{
                                        .kind = CardKind::artist, .source = c.source, .instance = c.instance, .id = id, .title = author.substr(0, author.find(" / "))};
                                    deferred_nav = [this, target] {
                                        browser_.open(Page::artist, target);
                                    };
                                } else {
                                    deferred_nav = [this, src = c.source, uid = id, name = author] {
                                        browser_.open_profile(src, uid, name, "");
                                    };
                                }
                            }
                        } else {
                            ui.label(author_rect, author, author_st);
                        }
                        mx += aw;
                    }
                    const bool has_stats = album ? (!album->date.empty() || !album->company.empty()) : true;
                    if (!author.empty() && has_stats && mx + 24 < right) {
                        mx += 10.f;
                        p.rect({std::round(mx), std::round(sub_y + 6.f), 1.f, 10.f}, t.line(1.4f));
                        mx += 11.f;
                    }
                    auto put_meta = [&](std::string_view text) {
                        if (text.empty() || mx >= right - 16) {
                            return;
                        }
                        const float w = std::ceil(p.measure(text, stat_st)) + 1.f;
                        const float rem = right - mx;
                        if (w <= rem) {
                            ui.label({mx, sub_y, w, 22}, text, stat_st);
                            mx += w + 12.f;
                        } else if (rem > 32) {
                            ui.label({mx, sub_y, rem, 22}, text, stat_st);
                            mx = right;
                        }
                    };
                    if (album) {
                        put_meta(album->date);
                        put_meta(album->company);
                    } else {
                        const int count = page == Page::liked && list && list->loaded ? static_cast<int>(tracks.size())
                                          : playlist->count >= 0                      ? playlist->count
                                                                                      : static_cast<int>(tracks.size());
                        if (!caption_playlist_.owner_equal(list->playlist) || caption_language_ != language() || caption_count_ != count) {
                            caption_playlist_ = list->playlist;
                            caption_language_ = language();
                            caption_count_ = count;
                            playlist_songs_ = lyren::trf("{} songs", count);
                            playlist_plays_ = playlist->play_count > 0 ? lyren::trf("{} plays", short_number(playlist->play_count)) : std::string{};
                            playlist_saves_ = playlist->subscribed_count > 0 ? lyren::trf("{} saves", short_number(playlist->subscribed_count)) : std::string{};
                            playlist_preview_ = collapse_summary(about);
                        }
                        put_meta(playlist_songs_);
                        put_meta(playlist_plays_);
                        put_meta(playlist_saves_);
                        const TextStyle tag_st = t.style(type::micro, t.text_dim);
                        const bool is_private = playlist->hidden.value_or(c.hidden.value_or(false));
                        if (is_private) {
                            const auto priv_sv = lyren::tr("Private");
                            const float pill_w = std::ceil(p.measure(priv_sv, tag_st)) + 16.f;
                            if (mx + pill_w <= right) {
                                const Rect pill{mx, std::round(sub_y + 1.f), pill_w, 20.f};
                                p.rect(pill, t.fill(1.1f), t.round(pill.h));
                                ui.label(pill, priv_sv, tag_st, Align::center);
                                mx += pill_w + 6.f;
                            }
                        }
                        for (const auto &tag : playlist->tags | std::views::take(3)) {
                            if (tag.empty()) {
                                continue;
                            }
                            const float pill_w = std::ceil(p.measure(tag, tag_st)) + 16.f;
                            if (mx + pill_w > right) {
                                break;
                            }
                            const Rect pill{mx, std::round(sub_y + 1.f), pill_w, 20.f};
                            p.rect(pill, t.fill(0.95f), t.round(pill.h));
                            ui.label(pill, tag, tag_st, Align::center);
                            mx += pill_w + 6.f;
                        }
                    }
                    if (about_a > 0.01f) {
                        Fade about_fade(p, about_a);
                        ui::Enabled about_live(ui, about_a >= 0.5f, 1.f);
                        if (album && !caption_album_.owner_equal(list)) {
                            caption_album_ = list;
                            album_preview_ = collapse_summary(about);
                        }
                        const std::string_view preview = album ? std::string_view(album_preview_) : std::string_view(playlist_preview_);
                        if (!preview.empty() &&
                            ui.link(ui.id(album ? "album-about" : "playlist-about"), {tx, sub_y + 26.f, tw, 20.f}, preview, t.style(type::caption, t.faint()))) {
                            show_notes(ui, album ? std::string_view(c.title) : display_title, about);
                        }
                    }
                } else {
                    subtitle_.clear();
                    auto caption = [&](std::string_view fmt, const auto &...args) {
                        std::vformat_to(std::back_inserter(subtitle_), lyren::tr(fmt), std::make_format_args(args...));
                    };
                    if (page == Page::daily) {
                        caption("{}, made for your taste", std::string_view(date_label(browser_.today())));
                    } else if (page == Page::recent) {
                        caption(shelf().recent_tab == 0 || !signed_in() ? "{} songs, on this device" : "{} songs, from all your devices", tracks.size());
                    } else if (page == Page::liked && list) {
                        caption("{} songs", tracks.size());
                    } else if (page == Page::pinned) {
                        const bool caching = pins_.caching();
                        if (!pinned_cache_pending_ &&
                            (pinned_cache_checked_ < 0 || ui.now - pinned_cache_checked_ >= 5.0 || pinned_cache_count_ != tracks.size() || pinned_was_caching_ != caching)) {
                            pinned_cache_pending_ = true;
                            pinned_cache_checked_ = ui.now;
                            pinned_cache_count_ = tracks.size();
                            pinned_was_caching_ = caching;
                            audio::Spool::query_cache_stats([this, gate = cache_gate_](audio::Spool::CacheStats stats) {
                                gate->post([this, stats] {
                                    pinned_cache_pending_ = false;
                                    if (pinned_cache_bytes_ != stats.pinned) {
                                        pinned_cache_bytes_ = stats.pinned;
                                        env_.redraw();
                                    }
                                });
                            });
                        }
                        caption("{} songs, {}", tracks.size(), std::string_view(format_bytes(pinned_cache_bytes_)));
                        if (caching) {
                            std::format_to(std::back_inserter(subtitle_), ", {}", lyren::tr("Caching..."));
                        }
                    } else if (page == Page::cloud && list) {
                        if (list->cloud_total > 0) {
                            caption("Cloud uploads ({} songs, {} / {})", tracks.size(), std::string_view(format_bytes(list->cloud_used)),
                                    std::string_view(format_bytes(list->cloud_total)));
                        } else {
                            caption("Cloud uploads ({} songs)", tracks.size());
                        }
                    } else if (page == Page::local_playlist) {
                        caption("{} songs, drag to reorder", tracks.size());
                    } else if (built_in) {
                        subtitle_ = lyren::tr(c.subtitle);
                    } else {
                        subtitle_ = card_subtitle(c);
                    }
                    ui.label({tx, sub_y, tw, 20}, subtitle_, sub);
                }
            }

            {
                Fade act_fade(p, std::lerp(0.65f, 1.f, morph.act_in));
                const float ay = action_y + (1.f - morph.act_in) * 6.f;
                // Action row: Play all + Shuffle, page-specific controls, and automatic overflow into the More menu when tight.
                const float gap = std::lerp(10.f, 8.f, lay.ck);
                float ax = play_buttons(ui, lay.action_x, ay, tracks, lay.btn_h, lay.ck);
                if (album_collect) {
                    ax += collection_button(ui, ax, ay, lay.btn_h, lay.ck) + gap;
                }
                if (has_recent_tabs) {
                    const std::array<std::string_view, 2> tabs = {lyren::tr("This device"), lyren::tr("Cloud")};
                    const float seg_w = std::min(recent_tabs_w, frame.w);
                    const float seg_x = std::round(std::lerp(ax, frame.x, rw_x));
                    const float seg_y = std::round(std::lerp(ay, ay + lay.btn_h + 10.f, rw_y));
                    const int prev_tab = shelf().recent_tab;
                    if (ui.segmented(ui.id("recent-tabs"), {seg_x, seg_y, seg_w, lay.btn_h}, tabs, shelf().recent_tab, true)) {
                        browser_.tab_direction = shelf().recent_tab > prev_tab ? 1 : -1;
                        browser_.tab_since = ui.now;
                        browser_.reset_selection();
                        ui.scroll_to(tracks_scroll, 0);
                        browser_.ensure();
                    }
                    ax += std::round(std::lerp(seg_w + gap, 0.f, rw_x));
                }

                // Decide overflow against settled target widths so buttons never flicker in/out mid-spring.
                const float target_h = list_compact_ ? control::medium : control::large;
                const float target_ck = list_compact_ ? 1.f : 0.f;
                const float target_gap = list_compact_ ? 8.f : 10.f;
                const float row_budget = list_stacked_ ? frame.w : list_compact_ ? lay.compact_tw : lay.wide_tw;
                float used_w = play_w + target_gap + std::round(std::lerp(shuffle_full, target_h, target_ck));
                if (album_collect) {
                    used_w += target_gap + std::round(std::lerp(album_collect_full, target_h, target_ck));
                }
                if (has_recent_tabs && !list_recent_wrap_) {
                    used_w += target_gap + std::min(recent_tabs_w, frame.w);
                }
                float extra_w = has_builtin_more ? (target_gap + target_h) : 0.f;
                for (const auto &a : actions) {
                    extra_w += target_gap + a.width(target_h, target_ck);
                }
                size_t visible_n = actions.size();
                bool show_more = has_builtin_more;
                if (used_w + extra_w > row_budget + 0.5f) {
                    show_more = true;
                    const float limit = row_budget - (target_gap + target_h) + 0.5f;
                    visible_n = 0;
                    float cur = used_w;
                    for (size_t i = 0; i < actions.size(); ++i) {
                        const float bw = actions[i].width(target_h, target_ck);
                        if (cur + target_gap + bw <= limit) {
                            cur += target_gap + bw;
                            visible_n = i + 1;
                        } else {
                            break;
                        }
                    }
                }

                for (size_t i = 0; i < visible_n; ++i) {
                    auto &a = actions[i];
                    const float bw = a.width(lay.btn_h, lay.ck);
                    const Rect br{ax, ay, bw, lay.btn_h};
                    const bool clicked =
                        a.full_w > 0.f ? morph_button(ui, ui.id(a.id), br, a.label, a.kind, a.icon, lay.ck, a.full_w) : ui.button(ui.id(a.id), br, "", a.kind, a.icon, a.label);
                    if (clicked && a.run) {
                        if (a.defer) {
                            deferred_nav = [fn = std::move(a.run), br]() mutable {
                                fn(br);
                            };
                        } else {
                            a.run(br);
                        }
                    }
                    ax += bw + gap;
                }
                if (show_more) {
                    const Rect more_r{ax, ay, lay.btn_h, lay.btn_h};
                    if (ui.button(ui.id(more_id), more_r, "", ui::ButtonKind::secondary, "ellipsis", lyren::tr("More"))) {
                        std::vector<ui::MenuItem> items;
                        for (size_t i = visible_n; i < actions.size(); ++i) {
                            auto &a = actions[i];
                            items.push_back({std::string(a.icon), std::string(a.label),
                                             [fn = std::move(a.run), more_r]() mutable {
                                                 if (fn) {
                                                     fn(more_r);
                                                 }
                                             },
                                             false, a.has_submenu});
                        }
                        const size_t overflow_n = items.size();
                        auto append_sep = [&] {
                            if (overflow_n > 0 && items.size() == overflow_n) {
                                items.push_back({});
                            }
                        };
                        if (has_builtin_more && page == Page::liked) {
                            const std::string title(lyren::tr("Liked songs"));
                            if (playlist && !playlist->about.empty()) {
                                append_sep();
                                items.push_back({"info", std::string(lyren::tr("About")), [&ui, title, info = list->playlist] {
                                                     show_notes(ui, title, info->about);
                                                 }});
                            }
                            if (list && !list->tracks.empty()) {
                                append_sep();
                                const float mx = more_r.x, my = more_r.bottom() + 6.f;
                                items.push_back({"download", std::string(lyren::tr("Export")),
                                                 [this, &ui, mx, my, title, list] {
                                                     shell_.dialogs.export_playlist_menu(ui, mx, my, title, list->tracks);
                                                 },
                                                 false, true});
                                items.push_back({"arrow-left-right", std::string(lyren::tr("Migrate to platform")), [this, &ui, title, list] {
                                                     shell_.dialogs.migrate_playlist(ui, title, list->tracks);
                                                 }});
                            }
                        } else if (has_builtin_more && page == Page::local_playlist) {
                            append_sep();
                            items.push_back({"upload", std::string(lyren::tr("Import playlist")), [this, &ui] {
                                                 shell_.dialogs.import_playlist(ui);
                                             }});
                            items.push_back({"pencil", std::string(lyren::tr("Rename")), [this, &ui, c] {
                                                 shell_.dialogs.edit_local_playlist(ui, c);
                                             }});
                            items.push_back({"trash", std::string(lyren::tr("Delete playlist")),
                                             [this, &ui, c] {
                                                 shell_.dialogs.confirm_delete(ui, c);
                                             },
                                             true});
                        } else if (has_builtin_more && page == Page::playlist) {
                            const bool saving = c.owned && library_.shelf(c.source, c.instance).playlist_writes.contains(c.id);
                            if (saving && overflow_n == 0) {
                                env_.notify(std::string(lyren::tr("The playlist is still saving")), "list-music");
                            } else if (!saving) {
                                const auto &caps = provider(c).capabilities;
                                const bool editable = c.owned && caps.playlist_edit;
                                if (playlist && !playlist->about.empty()) {
                                    append_sep();
                                    items.push_back({"info", std::string(lyren::tr("About")), [&ui, title = c.title, info = list->playlist] {
                                                         show_notes(ui, title.empty() ? lyren::tr("Playlist") : std::string_view(title), info->about);
                                                     }});
                                }
                                if (editable && caps.playlist_order && list && !list->loading) {
                                    append_sep();
                                    items.push_back({"list-ordered", std::string(lyren::tr(list->ordering ? "Done reordering" : "Reorder songs")), [this, c, list] {
                                                         if (!provider(c).logged_in()) {
                                                             return env_.notify(
                                                                 lyren::trf("Sign in to {} to reorder this playlist", lyren::tr(env_.source_name(c.source, c.instance))), "user");
                                                         }
                                                         list->ordering = !list->ordering;
                                                         if (list->ordering && list->refreshing) {
                                                             ++list->gen;
                                                             list->refreshing = false;
                                                         }
                                                         browser_.reset_selection();
                                                         if (list->ordering) {
                                                             env_.notify(std::string(lyren::tr("Drag rows or use the arrows to move songs")), "list-ordered");
                                                         }
                                                     }});
                                }
                                if (editable && list && !list->loading && !list->saving_order) {
                                    append_sep();
                                    items.push_back({"refresh-cw", std::string(lyren::tr("Refresh")), [this, c, list] {
                                                         spawn(browser_.load_list(list, Page::playlist, c));
                                                         spawn(library_.load({c.source, c.instance}));
                                                     }});
                                }
                                if (list && !list->tracks.empty()) {
                                    append_sep();
                                    const float mx = more_r.x, my = more_r.bottom() + 6.f;
                                    items.push_back({"download", std::string(lyren::tr("Export")),
                                                     [this, &ui, mx, my, title = c.title, list] {
                                                         shell_.dialogs.export_playlist_menu(ui, mx, my, title, list->tracks);
                                                     },
                                                     false, true});
                                    items.push_back({"arrow-left-right", std::string(lyren::tr("Migrate to platform")), [this, &ui, title = c.title, list] {
                                                         shell_.dialogs.migrate_playlist(ui, title, list->tracks);
                                                     }});
                                }
                                if (auto link = share_url(c); !link.empty()) {
                                    append_sep();
                                    items.push_back({"copy", std::string(lyren::tr("Copy link")), [&ui, link = std::move(link)] {
                                                         ui.copy = link;
                                                         ui.toast(std::string(lyren::tr("Link copied")), "copy");
                                                     }});
                                }
                                if (c.owned && caps.playlist_edit) {
                                    if (!items.empty()) {
                                        items.push_back({});
                                    }
                                    Card edit_card = c;
                                    if (playlist && playlist->hidden.has_value()) {
                                        edit_card.hidden = playlist->hidden;
                                    }
                                    const std::string edit_about = playlist ? playlist->about : std::string{};
                                    const bool has_info = playlist != nullptr;
                                    items.push_back({"pencil", std::string(lyren::tr("Edit playlist")), [this, &ui, edit_card, edit_about, has_info] {
                                                         shell_.dialogs.edit_playlist(ui, edit_card, {}, edit_about, has_info);
                                                     }});
                                    items.push_back({"trash", std::string(lyren::tr("Delete playlist")),
                                                     [this, &ui, c] {
                                                         shell_.dialogs.confirm_delete(ui, c);
                                                     },
                                                     true});
                                }
                            }
                        }
                        if (!items.empty()) {
                            ui.open_menu(more_r.x, more_r.bottom() + 6.f, std::move(items));
                        }
                    }
                }
            }
        }

        if (sticky_detail) {
            const float cut_y = pinned > 0.01f ? std::lerp(scroll_clip.y, r.y + sticky_bar_h, smooth01(pinned / 0.35f)) : scroll_clip.y;
            ui.push_clip({scroll_clip.x, cut_y, scroll_clip.w, std::max(0.f, scroll_clip.bottom() - cut_y)});
        }

        Rect body{head.x - 12, r.y + body_top_rel - off, head.w + 24, r.bottom() - (r.y + body_top_rel) - 8};
        {
            Fade tab_fade(p, page == Page::recent ? tab_enter(ui, body) : 1.f);
            const bool login = Browser::needs_login(page) && !signed_in();
            if (tracks.empty() && page_status(ui, body, loading, list_error, login, Placeholder::rows)) {
                list_was_loading_ = loading && !login;
                if (!loading && !login && !list_error.empty()) {
                    const auto centre = ui::center(body, std::min(body.w, 360.f), 156);
                    const float rw = ui.button_width(lyren::tr("Retry"), true);
                    if (ui.button(ui.id("list-retry"), {centre.x + (centre.w - rw) / 2, centre.y + 112, rw, control::medium}, lyren::tr("Retry"), ui::ButtonKind::secondary,
                                  "refresh-cw")) {
                        browser_.reload_list();
                    }
                }
            } else if (tracks.empty()) {
                list_was_loading_ = false;
                if (page == Page::pinned) {
                    empty(ui, body, "pin", lyren::tr("No offline songs yet"), lyren::tr("Cache songs or playlists to keep them available offline"));
                } else if (page == Page::local_playlist) {
                    empty(ui, body, "list-music", lyren::tr("No songs here yet"), lyren::tr("Add songs from any platform or import a playlist"));
                } else {
                    empty(ui, body, "music", lyren::tr(page == Page::similar ? "No similar songs found" : "No songs here yet"));
                }
            } else {
                if (!list_error.empty()) {
                    const Rect retry = ui::cut_top(body, 40).inset(12, 0);
                    const float w = ui.button_width(lyren::tr("Retry"), true);
                    ui.label({retry.x, retry.y, retry.w - w - 12, 32}, lyren::tr(list_error), t.style(type::caption, t.danger));
                    if (ui.button(ui.id("list-retry"), {retry.right() - w, retry.y, w, control::small + 4}, lyren::tr("Retry"), ui::ButtonKind::secondary, "refresh-cw")) {
                        browser_.reload_list();
                        if (c.owned) {
                            spawn(library_.load({c.source, c.instance}));
                        }
                    }
                }
                const double row_since = std::max(browser_.entered + 0.04, since);
                if (list_was_loading_) {
                    // Dissolve the loading skeleton smoothly underneath the cascading rows instead of flashing blank.
                    const float arrive = ui.progress(row_since, 180.f, ease::standard);
                    if (arrive < 1.f) {
                        Fade skel_fade(p, 1.f - arrive);
                        page_status(ui, body, true, "", false, Placeholder::rows);
                    } else {
                        list_was_loading_ = false;
                    }
                }
                if (sticky_detail) {
                    const Tracks::ScrollHost host{
                        .scroll_id = tracks_scroll,
                        .viewport = r,
                        .offset = off,
                        .list_top_rel = body_top_rel + err_banner_h,
                        .sticky_top = pinned > 0.01f ? sticky_bar_h : 0.f,
                    };
                    shell_.tracks.list(ui, {body.x, body.y, body.w, tracks_h}, tracks_scroll, tracks, row_since, &host);
                } else {
                    shell_.tracks.list(ui, body, tracks_scroll, tracks, row_since);
                }
            }
        }

        if (sticky_detail) {
            ui.pop_clip();
            if (pinned > 0.01f) {
                p.raise(sticky_mark, sticky_end);
            } else if (morph.k < 1.f && cov_end > cov_mark) {
                p.raise(cov_mark, cov_end);
            }
            ui.end_scroll();
        }
        if (deferred_nav) {
            deferred_nav();
        }
    }

    void Pages::categories_modal(ui::Ui &ui, Rect r) {
        auto &lib = shelf();
        auto &p = ui.painter();
        const auto &t = ui.theme();
        ui.resize_modal(std::min(680.f, ui.width - 40), std::min(620.f, ui.height - 40));
        dialog_title(ui, r, lyren::tr("All categories"));
        const Rect viewport{r.x, r.y + 46, r.w, r.h - 46};
        const Category *picked = nullptr;
        auto layout = [&](float y, bool draw) {
            const Rect clip = ui.clip();
            bool first_group = true;
            for (const auto &[heading, categories] : lib.categories.groups) {
                if (!first_group && draw && y - 14 >= clip.y && y - 14 <= clip.bottom()) {
                    p.rect({r.x, y - 14, r.w - 8, 1}, t.line());
                }
                first_group = false;
                if (draw && y + 22 >= clip.y && y <= clip.bottom()) {
                    ui.label({r.x, y, r.w, 22}, heading, t.style(type::label, t.text_dim, text::semibold));
                }
                y += 30;
                float x = r.x;
                for (const auto &category : categories) {
                    const float w = std::min(ui.chip_width(category.name), r.w - 8);
                    if (x + w > r.right() - 8) {
                        x = r.x;
                        y += 38;
                    }
                    if (draw && y + 30 >= clip.y && y <= clip.bottom()) {
                        if (ui.chip(ui.id(category.id), {x, y, w, 30}, category.name, category.id == lib.category.id)) {
                            picked = &category;
                        }
                    }
                    x += w + 8;
                }
                y += 56;
            }
            return y;
        };
        ui.push_id(ui.id("all-categories"));
        const float offset = ui.begin_scroll(ui.id("scroll"), viewport, layout(0, false));
        layout(viewport.y - offset, true);
        ui.end_scroll();
        ui.pop_id();
        if (picked) {
            library_.set_category(browser_.active_key(), *picked);
            ui.close_modal();
        }
    }

} // namespace lyren
