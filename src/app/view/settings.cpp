#include "app/view/settings.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <inplace_vector>
#include <numbers>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;
    namespace control = ui::control;

    namespace {
        // Lyric colours that read over a wallpaper.
        constexpr std::array<std::string_view, 5> sung_colors{"#ffffff", "#ffd166", "#ff8fab", "#7ee0e6", "#9be9a8"};
        constexpr std::array<std::string_view, 4> rest_colors{"#ffffff", "#c9c9d2", "#ffe7ad", "#cdeaff"};
        constexpr std::string_view outline_on = "\"#000000a0\"", outline_off = "\"#00000000\"";
        constexpr std::array<double, 4> text_sizes{13, 14, 15, 16};
        constexpr std::array<double, 3> motions{0, 1, 1.5};
        constexpr std::array<int, 6> frame_rates{0, 30, 60, 90, 120, 144};
        constexpr std::array<int, 5> crossfade_seconds{0, 2, 4, 6, 8};
        constexpr std::array<double, 6> playback_speeds{0.5, 0.75, 1.0, 1.25, 1.5, 2.0};

        struct Category {
            std::string_view icon, title;
        };
        constexpr std::array<Category, 5> categories{{
            {"layout-grid", "Appearance"},
            {"headphones", "Playback"},
            {"captions", "Lyrics"},
            {"music", "Services"},
            {"settings", "General"},
        }};

        struct QualitySpec {
            std::string_view name, badge, detail;
        };
        constexpr std::array<QualitySpec, 6> quality_specs{{
            {"Standard", "128 kbps", "Compact stream for everyday listening"},
            {"High", "192 kbps", "Balanced clarity with modest bandwidth"},
            {"Very high", "320 kbps", "Crisp high-bitrate stereo detail"},
            {"Lossless", "FLAC 16-bit", "CD-quality lossless audio when available"},
            {"Hi-Res", "FLAC 24-bit", "Studio master depth and extended harmonics"},
            {"Master", "FLAC 24-bit / 192 kHz", "Original studio master or AI-restored master stream"},
        }};

        bool same_color(std::string_view a, std::string_view b) {
            auto x = ui::parse_color(a), y = ui::parse_color(b);
            return x && y && *x == *y;
        }
    } // namespace

    // Layout builder for grouped setting cards shared across all five tabs.
    struct SettingsPage::Rows {
        SettingsPage &page;
        ui::Ui &ui;
        float x, y, w, radius;
        double entered_at;
        ui::Color card_fill;
        int card_index = 0;
        float card_dy = 0;
        float extra_dy = 0;

        bool visible(Rect rr) const {
            const Rect clip = ui.clip();
            return rr.bottom() >= clip.y && rr.y <= clip.bottom();
        }

        Rect row(float h, bool first, bool last) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            if (first) {
                if (card_index > 0) {
                    y += 16;
                }
                const float c_in = ui.cascade(entered_at, card_index++, pace::arrive);
                card_dy = (1 - c_in) * 8;
            }
            const Rect rr{x, y + card_dy + extra_dy, w, h};
            if (visible(rr)) {
                p.rect(rr, card_fill, {first ? radius : 0, first ? radius : 0, last ? radius : 0, last ? radius : 0});
                if (!first) {
                    p.rect({x + 20, rr.y, w - 40, 1}, t.line(0.65f));
                }
            }
            y += h;
            return rr;
        }

        void caption(Rect rr, std::string_view title, std::string_view hint, float control_w, float alpha = 1) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const float tw = std::max(0.f, rr.w - 40 - control_w - (control_w > 0 ? 16.f : 0.f));
            if (hint.empty()) {
                ui.label({rr.x + 20, rr.y, tw, rr.h}, title, t.style(type::body, t.text.with_alpha(alpha)));
                return;
            }
            const auto [b1, b2] = two_line_baselines(p, rr, t.fs(type::body), t.fs(type::caption), 4.f);
            p.text(rr.x + 20, b1, title, t.style(type::body, t.text.with_alpha(alpha)), tw);
            p.text(rr.x + 20, b2, hint, t.style(type::caption, t.text_dim.with_alpha(alpha)), tw);
        }

        bool toggle(std::string_view id, std::string_view title, std::string_view hint, bool &on, bool first, bool last, bool enabled = true) {
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            if (!visible(rr)) {
                return false;
            }
            const ui::Id tid = ui.id(id);
            const float a = ui.anim(ui::sub_id(tid, 0xe1), enabled ? 1 : 0.4f, pace::steady);
            caption(rr, title, hint, 44, a);
            Fade dim(ui.painter(), a);
            ui::Enabled live(ui, enabled, 1);
            return ui.toggle(tid, {rr.right() - 64, rr.y + (rr.h - 24) / 2, 44, 24}, on);
        }

        void bool_setting(std::string_view id, std::string_view title, std::string_view hint, bool current, std::string_view section, std::string_view key, bool first, bool last,
                          bool enabled = true) {
            bool on = current;
            if (toggle(id, title, hint, on, first, last, enabled)) {
                page.shell_.set_setting(section, key, on ? "true" : "false");
            }
        }

        bool segmented(std::string_view id, std::string_view title, std::string_view hint, std::span<const std::string_view> labels, int &selected, bool first, bool last) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            float widest = 0;
            for (auto l : labels) {
                widest = std::max(widest, p.measure(l, t.style(type::label, {}, text::medium)));
            }
            const float ideal = (widest + 28) * static_cast<float>(labels.size());
            const float label_w = std::max(p.measure(title, t.style(type::body, {})), p.measure(hint, t.style(type::caption, {})));
            const bool stacked = w - 40 - ideal - 20 < std::min(label_w, 180.f);
            if (stacked) {
                const float head_h = hint.empty() ? 42.f : 56.f;
                const Rect rr = row(head_h + 48, first, last);
                if (!visible(rr)) {
                    return false;
                }
                caption({rr.x, rr.y + 4, rr.w, head_h}, title, hint, 0);
                return ui.segmented(ui.id(id), {rr.x + 20, rr.y + head_h + 4, rr.w - 40, 32}, labels, selected);
            }
            const float cw = std::min(ideal, w * 0.62f);
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            if (!visible(rr)) {
                return false;
            }
            caption(rr, title, hint, cw);
            return ui.segmented(ui.id(id), {rr.right() - 20 - cw, rr.y + (rr.h - 32) / 2, cw, 32}, labels, selected);
        }

        struct Noop {
            void operator()(auto &&...) const {}
        };

        template <class Display, class OnChange = Noop, class OnCommit = Noop>
        void slider(std::string_view id, std::string_view title, std::string_view hint, double current, double low, double high, double step, Display &&display,
                    std::string_view section, std::string_view key, bool first, bool last, float alpha = 1.f, bool enabled = true, float label_w = 46.f, OnChange &&on_change = {},
                    OnCommit &&on_commit = {}) {
            const auto &t = ui.theme();
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            const ui::Id slider_id = ui.id(id);
            const bool active_or_draft = ui.is_active(slider_id) || page.sliders_.contains(id);
            if (!visible(rr) && !active_or_draft) {
                return;
            }
            const float cw = std::min(260.f, w * 0.48f);
            caption(rr, title, hint, cw, alpha);
            Fade dim(ui.painter(), alpha);
            ui::Enabled live(ui, enabled, 1);
            auto draft = page.sliders_.find(id);
            float value = draft == page.sliders_.end() ? static_cast<float>((current - low) / (high - low)) : draft->second;
            const bool changed = ui.slider(slider_id, {rr.right() - 20 - cw, rr.y + (rr.h - 18) / 2, cw - label_w - 6.f, 18}, value);
            const double result = std::round((low + static_cast<double>(value) * (high - low)) / step) * step;
            if (changed) {
                page.sliders_[id] = value;
                on_change(result);
            }
            ui.label({rr.right() - 20 - label_w, rr.y, label_w, rr.h}, display(result), t.style(type::label, t.text_dim, text::tabular_nums), Align::right);
            if (!ui.is_active(slider_id) && page.sliders_.contains(id)) {
                page.shell_.set_setting(section, key, step >= 0.5 ? std::format("{:.1f}", result) : std::format("{:.2f}", result));
                page.sliders_.erase(id);
                on_commit();
            }
        }

        bool button(std::string_view id, std::string_view title, std::string_view hint, std::string_view label, std::string_view icon, bool first, bool last) {
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            if (!visible(rr)) {
                return false;
            }
            const float bw = ui.button_width(label, !icon.empty());
            caption(rr, title, hint, bw);
            return ui.button(ui.id(id), {rr.right() - 20 - bw, rr.y + (rr.h - control::medium) / 2, bw, control::medium}, label, ui::ButtonKind::secondary, icon);
        }

        std::optional<Rect> picker(std::string_view id, std::string_view title, std::string_view hint, std::string_view value, bool first, bool last, float max_cw = 200.f,
                                   uint8_t value_features = text::medium) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const float cw = std::min(max_cw, w * 0.42f);
            const Rect rr = row(hint.empty() ? 56 : 68, first, last);
            if (!visible(rr)) {
                return std::nullopt;
            }
            caption(rr, title, hint, cw);
            const Rect pill{rr.right() - 20 - cw, rr.y + (rr.h - control::medium) / 2, cw, control::medium};
            const ui::Id pid = ui.id(id);
            const auto it = ui.interact(pid, pill);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [hot, down] = ui.feel(pid, it, pace::quick);
            const Rect box = pill.inset(down);
            p.rect(box, t.fill(1 + 0.75f * hot), t.round(box.h));
            ui.label({box.x + 14, box.y, box.w - 38, box.h}, value, t.style(type::label, t.text, value_features));
            p.icon("chevron-down", {box.right() - 24, box.y + (box.h - 12) / 2, 12, 12}, t.text_dim.mix(t.text, hot));
            return it.clicked ? std::optional{pill} : std::nullopt;
        }

        template <class Paint>
        int swatches(std::string_view id, std::string_view title, std::string_view hint, size_t count, int chosen, bool first, bool last, Paint &&paint,
                     std::span<const std::string_view> tips = {}) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const float n = static_cast<float>(count);
            const float label_w = std::max(p.measure(title, t.style(type::body, {})), p.measure(hint, t.style(type::caption, {})));
            const bool stacked = w - 40 - std::min(label_w, w * 0.4f) - 24 < n * 22 + (n - 1) * 6;
            const float head_h = hint.empty() ? 42.f : 56.f;
            const Rect rr = row(stacked ? head_h + 44 : (hint.empty() ? 56 : 68), first, last);
            if (!visible(rr)) {
                return -1;
            }
            const float avail = rr.w - 40 - (stacked ? 0 : std::min(label_w, rr.w * 0.42f) + 24);
            const float d = std::clamp((avail - 6 * (n - 1)) / n, 18.f, 24.f);
            const float gap = std::clamp((avail - d * n) / std::max(n - 1, 1.f), 6.f, 12.f);
            const float span = d * n + gap * (n - 1);
            const float x0 = stacked ? rr.x + 20 : rr.right() - 20 - span;
            const float cy = rr.y + (stacked ? head_h + 18 : rr.h / 2);
            caption(stacked ? Rect{rr.x, rr.y + 4, rr.w, head_h} : rr, title, hint, stacked ? 0 : span);
            int clicked = -1;
            ui.push_id(ui.id(id));
            const float ring_x = x0 + ui.spring(ui.id("ring-x"), static_cast<float>(std::max(chosen, 0)), pace::glide, 0.18f) * (d + gap);
            const float ring_a = ui.anim(ui.id("ring-a"), chosen >= 0 ? 1 : 0, pace::quick);
            for (size_t i = 0; i < count; ++i) {
                const Rect s{x0 + static_cast<float>(i) * (d + gap), cy - d / 2, d, d};
                const ui::Id sid = ui.id(static_cast<uint64_t>(i));
                const auto it = ui.interact(sid, s.inset(-3));
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                    if (!it.held && i < tips.size() && !tips[i].empty()) {
                        ui.tooltip(sid, s, tips[i]);
                    }
                }
                const auto [hot, down] = ui.feel(sid, it, pace::quick);
                const Rect face = s.inset(-1.8f * hot + 1.2f * down);
                paint(i, face);
                p.rect(face, {}, face.w / 2, t.text.with_alpha(0.16f + 0.14f * hot), 1);
                if (it.clicked) {
                    clicked = static_cast<int>(i);
                }
            }
            if (ring_a > 0) {
                p.rect({ring_x - 4, cy - d / 2 - 4, d + 8, d + 8}, {}, d / 2 + 4, t.text.with_alpha(0.88f * ring_a), 2);
            }
            ui.pop_id();
            return clicked;
        }

        bool preview(ui::Id id, Rect tile, bool selected, Rect label, std::string_view name, auto paint) {
            auto &p = ui.painter();
            const auto &t = ui.theme();
            const auto it = ui.interact(id, tile);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            const auto [hot, down] = ui.feel(id, it, pace::steady);
            const float lit = ui.anim(ui::sub_id(id, 1), selected ? 1 : 0, pace::steady);
            const Rect lifted = Rect{tile.x, tile.y - 2.5f * hot, tile.w, tile.h}.inset(down * 1.2f);
            paint(lifted);
            p.rect(lifted.inset(-3), {}, 14, t.accent.with_alpha(lit), 2);
            if (lit > 0.01f) {
                const float pop = ui.spring(ui::sub_id(id, 0xbb), lit > 0.5f ? 1.f : 0.4f, 240, 0.35f);
                const float sz = 20 * std::clamp(pop, 0.4f, 1.15f);
                const Rect badge = ui::center({lifted.right() - 28, lifted.y + 8, 20, 20}, sz, sz);
                Fade fade(p, lit);
                p.rect(badge, t.accent, sz / 2);
                p.icon("check", ui::center(badge, sz * 0.56f, sz * 0.56f), t.on_accent());
            }
            ui.label(label, name, t.style(type::label, t.text_dim.mix(t.text, std::max(lit, 0.5f * hot)), selected ? text::medium : 0), Align::center);
            return it.clicked;
        }
    };

    struct SettingsPage::FontSlot {
        enum class Kind : uint8_t {
            latin,
            cjk,
            numeric,
            lyrics
        };
        Kind kind;
        std::string_view row_id, title, hint, key, fallback, sample;
        std::string text::FontSpec::*member;
        std::inplace_vector<std::string_view, 4> filters;
    };

    void SettingsPage::open_font_picker(ui::Ui &ui, const FontSlot &spec) {
        if (!system_fonts_) {
            if (font_scan_thread_.joinable()) {
                font_scan_thread_.join();
                system_fonts_ = std::move(scanned_fonts_);
            } else {
                system_fonts_ = text::list_system_fonts();
            }
        }
        auto matches_tag = [](const text::FontInfo &f, std::string_view tag) {
            return tag == "All" || (tag == "CJK" && f.cjk) || (tag == "Mono" && f.mono) || (tag == "Serif" && f.serif) || (tag == "Sans" && !f.serif && !f.mono);
        };
        const std::string &initial = env_.config.theme.fonts.*(spec.member);
        int init_filter = 0;
        if (!initial.empty()) {
            if (auto it = std::ranges::find(*system_fonts_, initial, &text::FontInfo::family); it != system_fonts_->end() && !matches_tag(*it, spec.filters[0])) {
                if (auto all = std::ranges::find(spec.filters, std::string_view("All")); all != spec.filters.end()) {
                    init_filter = static_cast<int>(all - spec.filters.begin());
                }
            }
        }
        struct State {
            std::string draft;
            std::string query, cached_query;
            std::vector<const text::FontInfo *> matches;
            int filter = 0, cached_filter = -1;
            int kbd_idx = -1;
            float last_px = -1.f, last_py = -1.f;
            bool focus_search = true;
            bool scroll_to_current = true;
        };
        const float init_w = ui.width >= 720 ? std::min(680.f, ui.width - 40) : std::min(460.f, ui.width - 40);
        const float init_h = std::min(536.f, ui.height - 64);
        ui.open_modal(init_w, init_h, [this, &spec, matches_tag, st = State{.draft = initial, .filter = init_filter}](ui::Ui &u, Rect r) mutable {
            auto &p = u.painter();
            const auto &t = u.theme();
            const std::string &current = env_.config.theme.fonts.*(spec.member);
            const std::string_view default_label = lyren::tr(spec.fallback);

            auto stage = [&](std::string_view fam) {
                if (st.draft == fam) {
                    return;
                }
                st.draft.assign(fam);
                if (st.draft == current) {
                    shell_.preview_fonts(std::nullopt);
                } else {
                    text::FontSpec next = env_.config.theme.fonts;
                    next.*(spec.member) = st.draft;
                    shell_.preview_fonts(std::move(next));
                }
            };
            auto commit = [&] {
                if (st.draft != current) {
                    shell_.set_setting("theme.fonts", spec.key, toml_quote(st.draft));
                }
                u.close_modal();
            };

            const bool wide_modal = u.width >= 720;
            u.resize_modal(wide_modal ? std::min(680.f, u.width - 40) : std::min(460.f, u.width - 40), std::min(536.f, u.height - 64));

            dialog_title(u, r, lyren::tr(spec.title), lyren::tr(spec.hint));
            p.rect({r.x, r.y + 58, r.w, 1}, t.line(0.75f));

            constexpr float header_h = 68.f, footer_h = 46.f;
            Rect body{r.x, r.y + header_h, r.w, std::max(140.f, r.h - header_h - footer_h - 10.f)};
            const bool split = body.w >= 520.f;
            Rect list_col, preview_col;
            if (split) {
                list_col = ui::cut_left(body, std::round(body.w * 0.54f));
                ui::cut_left(body, 18.f);
                preview_col = body;
            } else {
                preview_col = ui::cut_top(body, 74.f);
                ui::cut_top(body, 12.f);
                list_col = body;
            }

            // Intercept Escape and Enter before text_box so Esc closes/reverts in one press and Enter works even after clicking list/filter controls.
            bool enter_pressed = false;
            if (u.modal_open()) {
                auto &keys = u.input().keys;
                for (auto it = keys.begin(); it != keys.end();) {
                    if (it->keysym == XKB_KEY_Escape) {
                        it = keys.erase(it);
                        u.close_modal();
                        continue;
                    }
                    if (it->keysym == XKB_KEY_Return || it->keysym == XKB_KEY_KP_Enter) {
                        it = keys.erase(it);
                        enter_pressed = true;
                        continue;
                    }
                    ++it;
                }
            }

            const ui::Id search_id = u.id("font-search"), list_id = u.id("font-list");
            if (std::exchange(st.focus_search, false)) {
                u.keep_focus(search_id);
            }
            const bool submitted = enter_pressed | u.text_box(search_id, {list_col.x, list_col.y, list_col.w, 34.f}, st.query, lyren::tr("Search fonts"), "search");

            const float filter_y = list_col.y + 42.f;
            float seg_w = 0;
            {
                std::inplace_vector<std::string_view, 4> labels;
                float ideal_seg = 0;
                const auto seg_st = t.style(type::label, {}, text::medium);
                for (std::string_view f : spec.filters) {
                    const std::string_view lbl = lyren::tr(f);
                    labels.push_back(lbl);
                    ideal_seg += std::ceil(p.measure(lbl, seg_st)) + 24.f;
                }
                seg_w = std::min(ideal_seg, std::max(120.f, list_col.w - 38.f));
                u.segmented(u.id("font-filter"), {list_col.x, filter_y, seg_w, 28.f}, labels, st.filter, true);
            }

            const std::string_view q = trim(st.query);
            if (st.cached_filter != st.filter || st.cached_query != q) {
                const std::string_view tag = spec.filters[static_cast<size_t>(st.filter)];
                st.matches.clear();
                if (q.empty()) {
                    st.matches.push_back(nullptr); // use the default family
                }
                for (const auto &f : *system_fonts_) {
                    if (contains_ci(f.family, q) && matches_tag(f, tag)) {
                        st.matches.push_back(&f);
                    }
                }
                if (st.cached_filter >= 0) {
                    u.scroll_to(list_id, 0);
                }
                st.kbd_idx = -1;
                st.cached_filter = st.filter;
                st.cached_query = q;
            }

            const bool has_default = !st.matches.empty() && st.matches.front() == nullptr;
            const size_t font_count = st.matches.size() - (has_default ? 1uz : 0uz);
            {
                const auto count_txt = int_text(static_cast<int64_t>(font_count));
                u.label({list_col.x + seg_w + 6.f, filter_y, std::max(0.f, list_col.right() - list_col.x - seg_w - 6.f), 28.f}, count_txt,
                        t.style(type::micro, t.faint(), text::tabular_nums), Align::right);
            }

            const float list_top = filter_y + 38.f;
            const Rect list_box{list_col.x, list_top, list_col.w, std::max(80.f, list_col.bottom() - list_top)};
            p.rect(list_box, t.fill(0.45f), t.radius, t.surface_edge(1.1f), 1);

            const Rect view = list_box.inset(4, 4);
            constexpr float row_h = 38.f, default_sep_h = 9.f;
            const size_t total_rows = st.matches.size();
            const bool has_default_sep = has_default && total_rows > 1;
            auto row_y_at = [&](size_t i) {
                return static_cast<float>(i) * row_h + (has_default_sep && i > 0 ? default_sep_h : 0.f);
            };
            const float content_h = static_cast<float>(total_rows) * row_h + (has_default_sep ? default_sep_h : 0.f);

            auto find_selected_idx = [&]() -> int {
                for (size_t i = 0; i < total_rows; ++i) {
                    const std::string_view fam = st.matches[i] ? std::string_view(st.matches[i]->family) : std::string_view{};
                    if (fam == st.draft) {
                        return static_cast<int>(i);
                    }
                }
                return -1;
            };

            const bool ptr_moved = st.last_px >= 0.f && (std::abs(u.input().x - st.last_px) > 0.5f || std::abs(u.input().y - st.last_py) > 0.5f);
            st.last_px = u.input().x;
            st.last_py = u.input().y;
            if (ptr_moved) {
                st.kbd_idx = -1;
            }

            float off = u.begin_scroll(list_id, view, content_h);
            if (std::exchange(st.scroll_to_current, false)) {
                float target = 0.f;
                if (!st.draft.empty()) {
                    if (const int sel = find_selected_idx(); sel > 0) {
                        const float sy = row_y_at(static_cast<size_t>(sel));
                        if (sy + row_h > view.h) {
                            target = std::max(0.f, sy - (view.h - row_h) * 0.5f);
                        }
                    }
                }
                u.scroll_to(list_id, target);
                off = u.scroll_offset(list_id);
            }

            // Up/Down arrows step through the filtered list regardless of search box focus.
            if (u.modal_open() && total_rows > 0) {
                auto &keys = u.input().keys;
                for (auto it = keys.begin(); it != keys.end();) {
                    const bool up = it->keysym == XKB_KEY_Up || it->keysym == XKB_KEY_KP_Up;
                    const bool down = it->keysym == XKB_KEY_Down || it->keysym == XKB_KEY_KP_Down;
                    if (!up && !down) {
                        ++it;
                        continue;
                    }
                    int base = st.kbd_idx >= 0 ? st.kbd_idx : find_selected_idx();
                    if (base < 0) {
                        base = down ? -1 : static_cast<int>(total_rows);
                    }
                    st.kbd_idx = std::clamp(base + (down ? 1 : -1), 0, static_cast<int>(total_rows) - 1);
                    const float ry = row_y_at(static_cast<size_t>(st.kbd_idx));
                    const float cur_off = u.scroll_offset(list_id);
                    if (ry < cur_off) {
                        u.scroll_to(list_id, ry, true);
                        off = u.scroll_offset(list_id);
                    } else if (ry + row_h > cur_off + view.h) {
                        u.scroll_to(list_id, ry + row_h - view.h, true);
                        off = u.scroll_offset(list_id);
                    }
                    it = keys.erase(it);
                    u.redraw();
                }
            }

            const bool scrolls = content_h > view.h;
            const float right_pad = scrolls ? 16.f : 10.f;

            std::optional<std::string_view> picked;
            bool commit_now = false;
            if (submitted && u.modal_open()) {
                if (total_rows > 0) {
                    const int idx = (st.kbd_idx >= 0 && st.kbd_idx < static_cast<int>(total_rows)) ? st.kbd_idx : (!q.empty() ? 0 : -1);
                    if (idx >= 0) {
                        const auto *info = st.matches[static_cast<size_t>(idx)];
                        picked = info ? std::string_view(info->family) : std::string_view{};
                        commit_now = true;
                    }
                }
                if (!commit_now && st.draft != current) {
                    commit_now = true;
                }
            }

            int hovered_now = -1;
            u.push_id(u.id("font-items"));
            const size_t first_row = off < row_h ? 0uz : static_cast<size_t>(std::max(0.f, std::floor((off - (has_default_sep ? default_sep_h : 0.f)) / row_h)));
            const size_t last_row = std::min(total_rows, static_cast<size_t>(std::ceil((off + view.h) / row_h)) + 1);
            for (size_t row_i = first_row; row_i < last_row; ++row_i) {
                const auto *info = st.matches[row_i];
                const std::string_view family = info ? std::string_view(info->family) : std::string_view{};
                const bool selected = family == st.draft;
                const bool kbd_focus = st.kbd_idx == static_cast<int>(row_i);
                const Rect row{view.x, view.y - off + row_y_at(row_i), view.w, row_h};
                const ui::Id rid = u.id(family);
                const auto it = u.interact(rid, row);
                if (it.hovered) {
                    u.cursor = wl::Cursor::pointer;
                    hovered_now = static_cast<int>(row_i);
                }
                const float hot = u.anim(rid, (st.kbd_idx >= 0 ? kbd_focus : it.hovered) ? 1.f : 0.f, pace::quick);
                if (selected) {
                    p.rect(row.inset(1), t.accent.with_alpha(0.12f + 0.05f * hot), t.radius_s());
                } else if (hot > 0) {
                    p.rect(row.inset(1), t.fill(hot), t.radius_s());
                }
                float right = row.right() - right_pad;
                if (selected) {
                    p.icon("check", {right - 14.f, row.y + (row.h - 14.f) / 2, 14.f, 14.f}, t.accent);
                    right -= 20.f;
                }
                if (info) {
                    const std::string_view tag = info->mono ? "Mono" : info->serif ? "Serif" : std::string_view{};
                    if (!tag.empty()) {
                        const auto tag_st = t.style(type::micro, t.faint());
                        const float tw = std::ceil(p.measure(tag, tag_st)) + 2.f;
                        u.label({right - tw, row.y, tw, row.h}, tag, tag_st, Align::right);
                        right -= tw + 8.f;
                    }
                }
                const uint16_t pf = info ? p.preview_face(info->path, info->index) : text::no_face;
                ui::TextStyle name_st = t.style(type::body, selected ? t.accent : t.text, selected ? text::medium : 0);
                name_st.face = pf;
                u.label({row.x + 12.f, row.y, std::max(0.f, right - row.x - 12.f), row.h}, info ? family : default_label, name_st);
                if (it.double_clicked && u.modal_open()) {
                    picked = family;
                    commit_now = true;
                    st.kbd_idx = -1;
                } else if (it.clicked && u.modal_open()) {
                    picked = family;
                    st.kbd_idx = -1;
                }
            }
            if (has_default_sep && off < row_h + default_sep_h) {
                p.rect({view.x + 10.f, view.y - off + row_h + 4.f, std::max(0.f, view.w - 20.f), 1}, t.line(0.55f));
            }
            if (total_rows == 0) {
                u.label({view.x, view.y + 40.f, view.w, 28.f}, lyren::tr("No matching fonts"), t.style(type::label, t.faint()), Align::center);
            }
            u.pop_id();
            const ui::Color list_bg = t.elevated.mix(t.text, (t.dark ? 0.06f : 0.045f) * 0.45f);
            scroll_fade(p, view, list_bg, off, 12.f, 0.95f);
            scroll_fade(p, view, list_bg, content_h - (off + view.h), 12.f, 0.95f, true);
            u.end_scroll();

            // Resolve which font to showcase in the live specimen card: keyboard > hovered > staged draft.
            const text::FontInfo *draft_info = nullptr;
            if (!st.draft.empty()) {
                if (auto it = std::ranges::find(*system_fonts_, st.draft, &text::FontInfo::family); it != system_fonts_->end()) {
                    draft_info = &*it;
                }
            }
            const int preview_row = (st.kbd_idx >= 0 && st.kbd_idx < static_cast<int>(total_rows)) ? st.kbd_idx : hovered_now;
            const bool has_preview_override = preview_row >= 0;
            const text::FontInfo *shown_info = has_preview_override ? st.matches[static_cast<size_t>(preview_row)] : draft_info;
            const std::string_view shown_family = shown_info ? std::string_view(shown_info->family) : std::string_view{};
            const bool previewing_other = has_preview_override && shown_family != st.draft;
            const bool dirty = st.draft != current;
            const uint16_t preview_pf = shown_info ? p.preview_face(shown_info->path, shown_info->index) : text::no_face;

            // Live specimen panel.
            p.rect(preview_col, t.fill(0.52f), t.radius, t.surface_edge(1.1f), 1);
            auto face_style = [&](float sz, ui::Color col, uint8_t feats = 0) {
                ui::TextStyle st_out = t.style(sz, col, feats);
                st_out.face = preview_pf;
                return st_out;
            };
            const std::string_view status_lbl = previewing_other ? lyren::tr_ctx("font", "Preview") : dirty ? lyren::tr("Selected") : lyren::tr("Active");
            const ui::Color status_col = (previewing_other || dirty) ? t.accent : t.faint();
            if (split) {
                const Rect inner = preview_col.inset(18, 16);
                u.label({inner.x, inner.y, 90.f, 20.f}, status_lbl, t.style(type::micro, status_col, text::medium));
                // Subtle attribute badges for the previewed font.
                std::inplace_vector<std::string_view, 2> badges;
                if (!shown_info) {
                    badges.push_back(lyren::tr("Default"));
                } else {
                    if (shown_info->cjk) {
                        badges.push_back("CJK");
                    }
                    badges.push_back(shown_info->mono ? "Mono" : shown_info->serif ? "Serif" : "Sans");
                }
                float bx = inner.right();
                const auto badge_st = t.style(type::micro, t.text_dim);
                for (auto b : badges | std::views::reverse) {
                    const float bw = std::ceil(p.measure(b, badge_st)) + 14.f;
                    bx -= bw;
                    const Rect pill{bx, inner.y, bw, 20.f};
                    p.rect(pill, t.fill(0.95f), t.round(pill.h));
                    u.label(pill, b, badge_st, Align::center);
                    bx -= 6.f;
                }

                constexpr float meta_h = 42.f;
                const Rect spec_area{inner.x, inner.y + 30.f, inner.w, std::max(80.f, inner.h - 30.f - meta_h - 10.f)};
                u.push_clip(spec_area);
                float y = spec_area.y;
                const uint8_t num_feat = shown_info ? text::tabular_nums : 0;
                switch (spec.kind) {
                    case FontSlot::Kind::latin: {
                        const auto hero = face_style(30, t.text);
                        u.label({spec_area.x, y, spec_area.w, 42.f}, "Aa Bb", hero);
                        y += 48.f;
                        p.rect({spec_area.x, y, spec_area.w, 1}, t.line(0.55f));
                        y += 14.f;
                        u.label({spec_area.x, y, spec_area.w, 24.f}, "Faded Light", face_style(type::heading, t.text, text::semibold));
                        y += 23.f;
                        u.label({spec_area.x, y, spec_area.w, 19.f}, "PYLOT · Solai", face_style(type::label, t.text_dim));
                        y += 30.f;
                        const auto prose = face_style(type::label, t.text.with_alpha(0.86f));
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "The quick brown fox jumps", prose);
                        y += 20.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "over the lazy dog.", prose);
                        y += 28.f;
                        const auto chars = face_style(type::caption, t.text_dim);
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "ABCDEFGHIJKLM", chars);
                        y += 18.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "0123456789  ()[]-:/", chars);
                        break;
                    }
                    case FontSlot::Kind::cjk: {
                        u.label({spec_area.x, y, spec_area.w, 42.f}, "弦间旋律", face_style(28, t.text));
                        y += 48.f;
                        p.rect({spec_area.x, y, spec_area.w, 1}, t.line(0.55f));
                        y += 14.f;
                        u.label({spec_area.x, y, spec_area.w, 24.f}, "夜航星", face_style(type::heading, t.text, text::semibold));
                        y += 23.f;
                        u.label({spec_area.x, y, spec_area.w, 19.f}, "雨夜霓虹与温柔节拍", face_style(type::label, t.text_dim));
                        y += 30.f;
                        const auto prose = face_style(type::label, t.text.with_alpha(0.86f));
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "风穿过城市与灯火,", prose);
                        y += 20.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "把未说出口的旋律留在耳边.", prose);
                        y += 28.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "无损音质 (FLAC), 共 12 首", face_style(type::caption, t.text_dim));
                        break;
                    }
                    case FontSlot::Kind::numeric: {
                        u.label({spec_area.x, y, spec_area.w, 44.f}, "03:42", face_style(32, t.text, num_feat));
                        y += 50.f;
                        p.rect({spec_area.x, y, spec_area.w, 1}, t.line(0.55f));
                        y += 16.f;
                        // Mini playback progress mock.
                        const auto tm_st = face_style(type::micro, t.text_dim, num_feat);
                        u.label({spec_area.x, y, 48.f, 16.f}, "01:28", tm_st);
                        u.label({spec_area.right() - 48.f, y, 48.f, 16.f}, "04:15", tm_st, Align::right);
                        y += 20.f;
                        p.rect({spec_area.x, y, spec_area.w, 3.f}, t.text.with_alpha(0.14f), 1.5f);
                        p.rect({spec_area.x, y, spec_area.w * 0.36f, 3.f}, t.accent, 1.5f);
                        y += 22.f;
                        const auto spec_st = face_style(type::label, t.text.with_alpha(0.86f), num_feat);
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "FLAC 24-bit  96.0 kHz", spec_st);
                        y += 22.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "1,411 kbps  +1.25 dB", face_style(type::caption, t.text_dim, num_feat));
                        y += 32.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "0 1 2 3 4 5 6 7 8 9", face_style(type::lead, t.text_dim, num_feat));
                        y += 22.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "12,345  99.8%  : / -", face_style(type::caption, t.faint(), num_feat));
                        break;
                    }
                    case FontSlot::Kind::lyrics: {
                        const ui::Color stage_bg = t.dark ? t.bg.with_alpha(0.65f) : ui::Color{0.09f, 0.09f, 0.11f, 1.f};
                        const Rect box{spec_area.x, y, spec_area.w, 140.f};
                        p.rect(box, stage_bg, t.radius_s(), t.surface_edge(1.1f), 1);
                        const Rect in_box = box.inset(14, 14);
                        float ly = in_box.y;
                        u.label({in_box.x, ly, in_box.w, 20.f}, "风吹过雨夜霓虹", face_style(type::label, white.with_alpha(0.36f)));
                        ly += 26.f;
                        u.label({in_box.x, ly, in_box.w, 28.f}, "把旋律留在耳边", face_style(20, white, text::semibold));
                        ly += 29.f;
                        u.label({in_box.x, ly, in_box.w, 20.f}, "Neon rain across the street", face_style(type::caption, white.with_alpha(0.68f)));
                        ly += 27.f;
                        u.label({in_box.x, ly, in_box.w, 20.f}, "灯火尽头是黎明", face_style(type::label, white.with_alpha(0.42f)));
                        y = box.bottom() + 18.f;
                        u.label({spec_area.x, y, spec_area.w, 20.f}, "Faded Light · 弦间旋律", face_style(type::label, t.text.with_alpha(0.84f)));
                        y += 22.f;
                        u.label({spec_area.x, y, spec_area.w, 18.f}, "03:42  PYLOT · Solai", face_style(type::caption, t.text_dim));
                        break;
                    }
                }
                u.pop_clip();

                const float meta_y = inner.bottom() - meta_h;
                p.rect({inner.x, meta_y - 6.f, inner.w, 1}, t.line(0.55f));
                u.label({inner.x, meta_y, inner.w, 20.f}, shown_info ? shown_family : default_label, t.style(type::label, t.text, text::medium));
                const std::string_view sub_note = previewing_other ? lyren::tr("Click to select") : lyren::tr(spec.hint);
                u.label({inner.x, meta_y + 20.f, inner.w, 18.f}, sub_note, t.style(type::micro, t.faint()));
            } else {
                const Rect inner = preview_col.inset(14, 10);
                const float badge_w = std::ceil(p.measure(status_lbl, t.style(type::micro, {}, text::medium))) + 4.f;
                u.label({inner.x, inner.y, std::max(0.f, inner.w - badge_w - 8.f), 18.f}, shown_info ? shown_family : default_label,
                        t.style(type::caption, t.text_dim, text::medium));
                u.label({inner.right() - badge_w, inner.y, badge_w, 18.f}, status_lbl, t.style(type::micro, status_col, text::medium), Align::right);
                u.label({inner.x, inner.y + 22.f, inner.w, 30.f}, spec.sample,
                        face_style(type::title, t.text, spec.kind == FontSlot::Kind::numeric && shown_info ? text::tabular_nums : 0));
            }

            // Footer: optional Reset on the left, Cancel + Apply on the right.
            p.rect({r.x, r.bottom() - footer_h, r.w, 1}, t.line(0.75f));
            const float btn_y = r.bottom() - control::medium;
            if (!st.draft.empty()) {
                const auto reset_lbl = lyren::tr("Reset");
                const float reset_w = u.button_width(reset_lbl, true);
                if (u.button(u.id("font-reset"), {r.x, btn_y, reset_w, control::medium}, reset_lbl, ui::ButtonKind::ghost, "rotate-ccw") && u.modal_open()) {
                    picked = std::string_view{};
                    st.kbd_idx = -1;
                    if (has_default) {
                        u.scroll_to(list_id, 0, true);
                    }
                }
            }
            const auto apply_lbl = lyren::tr("Apply"), cancel_lbl = lyren::tr("Cancel");
            const float apply_w = std::max(76.f, u.button_width(apply_lbl));
            const float cancel_w = std::max(72.f, u.button_width(cancel_lbl));
            const Rect apply_r{r.right() - apply_w, btn_y, apply_w, control::medium};
            const Rect cancel_r{apply_r.x - cancel_w - 8.f, btn_y, cancel_w, control::medium};
            if (u.button(u.id("font-cancel"), cancel_r, cancel_lbl, ui::ButtonKind::ghost) && u.modal_open()) {
                u.close_modal();
            }
            {
                ui::Enabled can_apply(u, dirty);
                if (u.button(u.id("font-apply"), apply_r, apply_lbl, ui::ButtonKind::primary) && u.modal_open()) {
                    commit_now = true;
                }
            }
            if (picked) {
                stage(*picked);
            }
            if (commit_now) {
                commit();
            }
        });
        ui.on_modal_close([this] {
            shell_.preview_fonts(std::nullopt);
        });
    }

    void SettingsPage::draw(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();

        // A small dead band keeps resizing near the breakpoint from flipping between the side rail and top tabs.
        if (r.w >= 872) {
            rail_ = true;
        } else if (r.w < 848) {
            rail_ = false;
        }

        const std::array<std::string_view, 5> tab_labels{lyren::tr(categories[0].title), lyren::tr(categories[1].title), lyren::tr(categories[2].title),
                                                         lyren::tr(categories[3].title), lyren::tr(categories[4].title)};

        auto select_tab = [&](int next) {
            if (next == tab_) {
                return;
            }
            tab_dir_ = next > tab_ ? 1 : -1;
            tab_ = next;
            tab_since_ = ui.now;
            ui.scroll_to(ui::sub_id(ui.id("settings-pane"), static_cast<uint64_t>(tab_)), 0);
        };

        const ui::Id pane_scroll = ui::sub_id(ui.id("settings-pane"), static_cast<uint64_t>(tab_));

        // Compute both wide (left rail) and narrow (top tabs) layouts so resizing morphs smoothly between them.
        const float rail_k = ui.spring(ui.id("settings-rail-k"), rail_ ? 1.f : 0.f, 300);

        constexpr float rail_w = 204, rail_gap = 36;
        const float wide_canvas = std::min(r.w - 64.f, 980.f);
        const float wide_left = r.x + std::round((r.w - wide_canvas) / 2);
        const Rect wide_title{wide_left + 14, r.y + metrics::page_top, rail_w - 14, 38};
        const float wide_cx = wide_left + rail_w + rail_gap;
        const float wide_cw = std::max(280.f, wide_canvas - rail_w - rail_gap);
        const Rect wide_vp{wide_cx - 10, r.y, wide_cw + 20, r.h};

        const float narrow_pad = r.w < 680 ? 20.f : 32.f;
        const float narrow_cw = std::min(r.w - 2 * narrow_pad, 740.f);
        const float narrow_cx = r.x + std::round((r.w - narrow_cw) / 2);
        const Rect narrow_title{narrow_cx, r.y + metrics::page_top, narrow_cw, 38};
        constexpr float bar_y = 78, bar_h = 38;
        const Rect narrow_vp{narrow_cx - 10, r.y + bar_y + bar_h, narrow_cw + 20, std::max(0.f, r.h - bar_y - bar_h)};

        // Shared-element "Settings" title glides seamlessly between left rail and top header across the breakpoint.
        const Rect title_r = title_slot_.resolve(ui, rail_ ? wide_title : narrow_title, rail_ ? 1 : 0, 320);
        ui.label(title_r, lyren::tr("Settings"), t.style(type::display, t.text, text::semibold));

        if (rail_k > 0.01f) {
            Fade fade(p, rail_k);
            ui::Enabled live(ui, rail_, 1);
            const Rect nav{wide_left - (1 - rail_k) * 16.f, r.y + 28, rail_w, r.h - 56};
            constexpr float nav_top = 56, item_h = 40, step = 44;
            const float target_y = nav_top + static_cast<float>(tab_) * step;
            const float pill_y = ui.spring(ui.id("settings-rail-sel"), target_y, 240);
            p.rect({nav.x, nav.y + pill_y, nav.w, item_h}, t.fill(1.4f), t.radius_s());

            for (size_t i = 0; i < categories.size(); ++i) {
                const Rect item{nav.x, nav.y + nav_top + static_cast<float>(i) * step, nav.w, item_h};
                const ui::Id id = ui::sub_id(ui.id("settings-nav"), i);
                const auto it = ui.interact(id, item);
                if (it.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                const auto [hot, down] = ui.feel(id, it, pace::quick);
                const bool on = static_cast<int>(i) == tab_;
                const float active_k = ui.anim(ui::sub_id(id, 0xa1), on ? 1 : 0, pace::steady);
                if (hot > 0 && active_k < 1.f) {
                    p.rect(item.inset(down), t.fill(hot * (1.f - active_k)), t.radius_s());
                }
                p.icon(categories[i].icon, {item.x + 14, item.y + (item.h - 16) / 2, 16, 16}, t.text_dim.mix(t.text, hot * 0.7f).mix(t.accent, active_k));
                const ui::Color ink_color = t.text_dim.mix(t.text, 0.45f + 0.55f * std::max(hot, active_k));
                const bool show_dot = i == 4 && shell_.updates.has_update();
                ui.label({item.x + 40, item.y, item.w - (show_dot ? 62 : 48), item.h}, tab_labels[i], t.style(type::body, ink_color, on ? text::medium : 0));
                if (show_dot) {
                    p.rect({item.right() - 18, item.y + (item.h - 6) / 2, 6, 6}, t.accent, 3);
                }
                if (it.clicked) {
                    select_tab(static_cast<int>(i));
                }
            }
            p.rect({nav.right() + rail_gap / 2, r.y + 28, 1, r.h - 56}, t.line(0.55f));
        }

        if (rail_k < 0.99f) {
            const float top_k = 1 - rail_k;
            Fade fade(p, top_k);
            ui::Enabled live(ui, !rail_, 1);
            const float ty = r.y + bar_y - rail_k * 10.f;
            int picked = tab_;
            if (ui.tabs(ui.id("settings-tabs"), {narrow_cx, ty, narrow_cw, bar_h}, tab_labels, picked)) {
                select_tab(picked);
            }
            p.rect({narrow_cx, ty + bar_h - 1, narrow_cw, 1}, t.line(0.85f));
        }

        const float content_x = std::lerp(narrow_cx, wide_cx, rail_k);
        const float content_w = std::lerp(narrow_cw, wide_cw, rail_k);
        const Rect viewport = mix(narrow_vp, wide_vp, rail_k);

        const float known_h = heights_[static_cast<size_t>(tab_)];
        const float off = ui.begin_scroll(pane_scroll, viewport, std::max(known_h, viewport.h));
        const double entered_at = std::max(browser_.entered, tab_since_);
        const float enter = ui.progress(entered_at, pace::arrive);

        // Directional slide on category change, paired with per-card cascade.
        const float slide_x = (1 - enter) * 14.f * static_cast<float>(tab_dir_);
        const float top_pad = std::lerp(20.f, 28.f, rail_k);
        const float start_y = viewport.y + top_pad - off + (1 - enter) * 6;
        Rows rows{
            .page = *this,
            .ui = ui,
            .x = content_x + slide_x,
            .y = start_y,
            .w = content_w,
            .radius = t.radius_sheet(),
            .entered_at = entered_at,
            .card_fill = t.dark ? t.surface.mix(t.elevated, 0.55f) : t.bg.mix(t.surface, 0.35f),
        };
        const float page_alpha = p.alpha();
        Fade tab_fade(p, enter);

        if (rail_k > 0.01f) {
            Fade fade(p, rail_k);
            ui.label({rows.x, rows.y, rows.w, 38}, lyren::tr(categories[static_cast<size_t>(tab_)].title), t.style(type::title, t.text, text::semibold));
            rows.y += 56.f * rail_k;
        }

        bool moving = false;
        switch (tab_) {
            case 0:
                appearance_tab(ui, rows, moving);
                break;
            case 1:
                playback_tab(ui, rows);
                break;
            case 2:
                lyrics_tab(ui, rows);
                break;
            case 3:
                services_tab(ui, rows);
                break;
            default:
                general_tab(ui, rows);
                break;
        }

        if (moving) {
            ui.keep_animating();
        }
        p.set_alpha(page_alpha);
        const float total_h = (rows.y - start_y) + top_pad + 36;
        if (float &stored = heights_[static_cast<size_t>(tab_)]; std::abs(stored - total_h) > 0.5f) {
            stored = total_h;
            ui.redraw();
        }
        scroll_fade(p, viewport, t.surface, off, 14.f, 0.95f);
        ui.end_scroll();
    }

    void SettingsPage::appearance_tab(ui::Ui &ui, Rows &rows, bool &moving) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &theme_cfg = env_.config.theme;

        // Pre-warm Fontconfig enumeration off the UI thread so opening a font picker does not stall.
        if (!system_fonts_) {
            if (font_scan_ready_.load(std::memory_order_acquire)) {
                if (font_scan_thread_.joinable()) {
                    font_scan_thread_.join();
                }
                system_fonts_ = std::move(scanned_fonts_);
            } else if (!font_scan_started_) {
                font_scan_started_ = true;
                font_scan_thread_ = std::jthread([this] {
                    scanned_fonts_ = text::list_system_fonts();
                    font_scan_ready_.store(true, std::memory_order_release);
                });
            }
        }

        // Card 1: Theme polarity (System / Dark / Light) and complete color scheme presets.
        {
            const std::array<std::string_view, 3> modes{lyren::tr("System"), lyren::tr("Dark"), lyren::tr("Light")};
            int mode = theme_cfg.mode == ThemeMode::system ? 0 : theme_cfg.mode == ThemeMode::dark ? 1 : 2;
            const std::string_view hint = theme_cfg.mode == ThemeMode::system ? lyren::tr(t.dark ? "Follows system (dark)" : "Follows system (light)") : std::string_view{};
            if (rows.segmented("theme-mode", lyren::tr("Theme"), hint, modes, mode, true, false)) {
                static constexpr std::array<std::string_view, 3> values{"\"system\"", "\"dark\"", "\"light\""};
                shell_.set_setting("theme", "mode", values[static_cast<size_t>(mode)]);
            }
        }
        const auto &active = shell_.theme_env.selected(theme_cfg, t.dark);
        const ui::Color live_auto_accent = t.auto_accent ? t.accent : shell_.accent(ui.now, t.dark, moving, active.accent);

        {
            auto schemes = shell_.theme_env.schemes(t.dark);
            const auto num_rows = (std::ranges::distance(schemes) + 1) / 2;
            constexpr float pad = 20.f, gap = 16.f, label_h = 34.f;
            const float tw = (rows.w - 2 * pad - gap) / 2;
            const float tile_h = std::round(std::clamp(tw * 0.54f, 108.f, 154.f)), cell_h = tile_h + label_h;
            const Rect rr = rows.row(pad + static_cast<float>(num_rows) * cell_h + static_cast<float>(num_rows - 1) * 12.f + 10.f, false, true);
            ui.push_id(ui.id(t.dark ? "schemes-dark" : "schemes-light"));
            for (const auto &[i, s] : std::views::enumerate(schemes)) {
                const Rect tile{rr.x + pad + static_cast<float>(i % 2) * (tw + gap), rr.y + pad + static_cast<float>(i / 2) * (cell_h + 12.f), tw, tile_h};
                if (tile.y - 6 > ui.clip().bottom()) {
                    break;
                }
                if (tile.bottom() + label_h < ui.clip().y) {
                    continue;
                }
                const bool on = &s == &active;
                const std::string_view name = s.custom ? std::string_view(s.name) : lyren::tr(s.name);
                if (rows.preview(ui.id(s.id), tile, on, {tile.x, tile.bottom() + 8, tile.w, 22}, name,
                                 [&](Rect lifted) {
                                     const ui::Color accent = t.neutral_accent ? (s.dark ? s.text.mix(s.bg, 0.08f) : s.text.mix(s.surface, 0.10f))
                                                              : t.auto_accent  ? (playback_.current() ? live_auto_accent : s.accent)
                                                                               : t.accent;
                                     theme_mock(ui, lifted, s, accent, t.neutral_accent);
                                     p.rect(lifted, {}, 12, s.border.with_alpha(0.75f), 1);
                                 }) &&
                    !on) {
                    shell_.set_setting("theme", t.dark ? "dark_scheme" : "light_scheme", toml_quote(s.id));
                }
            }
            ui.pop_id();
        }

        // Card 2: Accent color (auto / neutral / tuned presets), text size, motion, progress bar.
        {
            const auto presets = ui::accent_presets();
            int chosen = theme_cfg.accent == "auto" ? 0 : theme_cfg.accent == "neutral" ? 1 : -1;
            std::inplace_vector<std::string_view, 12> tips{lyren::tr("Follows the album cover"), lyren::tr("Monochrome highlights")};
            for (size_t i = 0; i < presets.size(); ++i) {
                tips.push_back(lyren::tr(presets[i].name));
                if (theme_cfg.accent == presets[i].id) {
                    chosen = static_cast<int>(i + 2);
                }
            }
            const std::string_view hint = chosen >= 0 ? tips[static_cast<size_t>(chosen)] : std::string_view(theme_cfg.accent);
            const int picked = rows.swatches(
                "accent", lyren::tr("Accent color"), hint, presets.size() + 2, chosen, true, false,
                [&](size_t i, Rect s) {
                    if (i == 0) {
                        p.rect(s, live_auto_accent, s.w / 2);
                        if (const Track *track = playback_.current()) {
                            cover(ui, s, track->cover, s.w / 2, "");
                        } else {
                            p.icon("image", ui::center(s, 12, 12), ui::Theme{.accent = live_auto_accent}.on_accent());
                        }
                        return;
                    }
                    if (i == 1) {
                        p.rect(s, t.dark ? ui::Color{0.84f, 0.84f, 0.88f, 1} : ui::Color{0.20f, 0.20f, 0.24f, 1}, s.w / 2);
                        p.rect(ui::center(s, s.w * 0.42f, s.w * 0.42f), t.dark ? ui::Color{0.18f, 0.18f, 0.22f, 1} : ui::Color{0.92f, 0.92f, 0.95f, 1}, s.w * 0.21f);
                        return;
                    }
                    p.rect(s, presets[i - 2].for_mode(t.dark), s.w / 2);
                },
                tips);
            if (picked >= 0 && picked != chosen) {
                shell_.set_setting("theme", "accent", picked == 0 ? "\"auto\"" : picked == 1 ? "\"neutral\"" : toml_quote(presets[static_cast<size_t>(picked - 2)].id));
            }
        }
        {
            const std::array sizes{lyren::tr("Small"), lyren::tr("Default"), lyren::tr("Large"), lyren::tr("Larger")};
            int size = static_cast<int>(std::ranges::find(text_sizes, theme_cfg.font_size) - text_sizes.begin());
            size = size < static_cast<int>(text_sizes.size()) ? size : -1;
            if (rows.segmented("text-size", lyren::tr("Text size"), {}, sizes, size, false, false)) {
                shell_.set_setting("theme", "font_size", std::to_string(text_sizes[static_cast<size_t>(size)]));
            }
        }
        {
            const std::array labels{lyren::tr("Reduced"), lyren::tr("Standard"), lyren::tr("Relaxed")};
            int motion = static_cast<int>(std::ranges::find(motions, theme_cfg.motion) - motions.begin());
            motion = motion < static_cast<int>(motions.size()) ? motion : -1;
            if (rows.segmented("motion", lyren::tr("Motion"), {}, labels, motion, false, false)) {
                shell_.set_setting("theme", "motion", std::format("{:.1f}", motions[static_cast<size_t>(motion)]));
            }
        }
        {
            const std::array fills{lyren::tr("Wave"), lyren::tr("Line")};
            int fill = env_.config.interface.progress == ProgressStyle::wave ? 0 : 1;
            if (rows.segmented("progress-fill", lyren::tr("Progress bar"), {}, fills, fill, false, true)) {
                shell_.set_setting("interface", "progress", fill == 0 ? "\"wave\"" : "\"line\"");
            }
        }

        static const std::array<FontSlot, 4> font_slot_specs{{
            {FontSlot::Kind::latin,
             "font-latin",
             "Latin font",
             "English text and symbols",
             "latin",
             "System default",
             "Aa Bb 123",
             &text::FontSpec::latin,
             {"All", "Sans", "Serif", "Mono"}},
            {FontSlot::Kind::cjk, "font-cjk", "Chinese font", "Chinese text and punctuation", "cjk", "System default", "弦间旋律", &text::FontSpec::cjk, {"CJK", "All"}},
            {FontSlot::Kind::numeric,
             "font-numeric",
             "Numeric font",
             "Timers, counts and audio specs",
             "numeric",
             "Follow UI font",
             "03:42 / 04:18",
             &text::FontSpec::numeric,
             {"Mono", "All"}},
            {FontSlot::Kind::lyrics,
             "font-lyrics",
             "Lyrics font",
             "Now playing and desktop lyrics",
             "lyrics",
             "Follow UI font",
             "把旋律留在耳边",
             &text::FontSpec::lyrics,
             {"All", "CJK", "Serif"}},
        }};
        for (size_t i = 0; i < font_slot_specs.size(); ++i) {
            const auto &spec = font_slot_specs[i];
            const std::string &val = theme_cfg.fonts.*(spec.member);
            const std::string_view shown = val.empty() ? lyren::tr(spec.fallback) : std::string_view(val);
            const uint8_t feats = (spec.member == &text::FontSpec::lyrics && !val.empty()) ? text::lyrics : text::medium;
            if (rows.picker(spec.row_id, lyren::tr(spec.title), lyren::tr(spec.hint), shown, i == 0, i + 1 == font_slot_specs.size(), 200.f, feats)) {
                open_font_picker(ui, spec);
            }
        }

        if (rows.button("reset", lyren::tr("Reset appearance"), lyren::tr("Theme colors, fonts, text size, accent and motion"), lyren::tr("Reset"), "rotate-ccw", true, true)) {
            static constexpr std::array<SettingChange, 17> defaults{{
                {"theme", "dark_scheme", "\"obsidian\""},
                {"theme", "light_scheme", "\"paper\""},
                {"theme", "accent", "\"auto\""},
                {"theme", "font_size", "14"},
                {"theme", "radius", "10"},
                {"theme", "motion", "1.0"},
                {"theme.fonts", "latin", "\"\""},
                {"theme.fonts", "cjk", "\"\""},
                {"theme.fonts", "numeric", "\"\""},
                {"theme.fonts", "lyrics", "\"\""},
                {"theme.colors", "bg", {}},
                {"theme.colors", "surface", {}},
                {"theme.colors", "elevated", {}},
                {"theme.colors", "border", {}},
                {"theme.colors", "text", {}},
                {"theme.colors", "text_dim", {}},
                {"theme.colors", "danger", {}},
            }};
            shell_.set_settings(defaults);
            ui.toast(std::string(lyren::tr("Appearance reset")), "rotate-ccw");
        }
    }

    void SettingsPage::playback_tab(ui::Ui &ui, Rows &rows) {
        // Playback: audio quality summary + selector, output & timing controls, equalizer, and listening behavior.
        const std::array<std::string_view, 6> names{lyren::tr("Standard"), lyren::tr("High"), lyren::tr("Very high"), lyren::tr("Lossless"), "Hi-Res", lyren::tr("Master")};
        const std::array<std::string_view, 6> values{"standard", "higher", "exhigh", "lossless", "hires", "master"};
        int quality = static_cast<int>(env_.config.playback.quality);
        const bool skip_now = env_.config.playback.trial == TrialMode::skip;
        const bool norm_now = env_.config.playback.normalize;

        const Rect head_row = rows.row(72, true, false);
        if (head_row.bottom() >= ui.clip().y && head_row.y <= ui.clip().bottom()) {
            quality_header(ui, head_row.inset(20, 14), quality);
        }

        if (rows.segmented("quality", lyren::tr("Audio quality"), {}, names, quality, false, true)) {
            shell_.set_setting("playback", "quality", std::format("\"{}\"", values[static_cast<size_t>(quality)]));
        }

        // Output device, sample-rate passthrough, crossfade, and playback speed.
        {
            const auto &devices = playback_.audio_devices();
            const std::string &current_dev = env_.config.playback.output_device;
            const auto device = std::ranges::find(devices, current_dev, &audio::AudioDevice::name);
            std::string unavailable;
            std::string_view display_dev = lyren::tr("System default");
            if (device != devices.end()) {
                display_dev = device->description;
            } else if (!current_dev.empty()) {
                unavailable = lyren::trf("{} (unavailable)", current_dev);
                display_dev = unavailable;
            }
            if (auto pill = rows.picker("audio-output", lyren::tr("Output device"), lyren::tr("PipeWire audio playback sink"), display_dev, true, false, 220.f)) {
                std::vector<ui::MenuItem> menu;
                menu.push_back({.label = std::string(lyren::tr("System default")),
                                .action =
                                    [this] {
                                        shell_.set_setting("playback", "output_device", "\"\"");
                                    },
                                .checked = current_dev.empty()});
                for (const auto &d : devices) {
                    menu.push_back({.label = d.description,
                                    .action =
                                        [this, name = d.name] {
                                            shell_.set_setting("playback", "output_device", toml_quote(name));
                                        },
                                    .checked = current_dev == d.name});
                }
                ui.open_menu(pill->x, pill->bottom() + 6, std::move(menu));
            }
        }
        const bool exclusive_now = env_.config.playback.exclusive;
        rows.bool_setting("exclusive-mode", lyren::tr("Exclusive mode"), lyren::tr("Use the output sink exclusively while playing; releases on pause"), exclusive_now, "playback",
                          "exclusive", false, false);
        rows.bool_setting("rate-passthrough", lyren::tr("Match track sample rate"),
                          exclusive_now ? lyren::tr("Included with exclusive mode") : lyren::tr("Request PipeWire to follow each track's sample rate"),
                          exclusive_now || env_.config.playback.rate_passthrough, "playback", "rate_passthrough", false, false, !exclusive_now);
        {
            const std::array<std::string_view, 5> cf_labels{lyren::tr("Off"), "2s", "4s", "6s", "8s"};
            int cf_idx = static_cast<int>(std::ranges::find(crossfade_seconds, env_.config.playback.crossfade) - crossfade_seconds.begin());
            cf_idx = cf_idx < static_cast<int>(crossfade_seconds.size()) ? cf_idx : -1;
            if (rows.segmented("crossfade", lyren::tr("Crossfade"), lyren::tr("Blend between tracks; keeps consecutive album tracks gapless"), cf_labels, cf_idx, false, false)) {
                shell_.set_setting("playback", "crossfade", std::to_string(crossfade_seconds[static_cast<size_t>(cf_idx)]));
            }
        }
        {
            static constexpr std::array<std::string_view, 6> spd_labels{"0.5x", "0.75x", "1x", "1.25x", "1.5x", "2x"};
            int spd_idx = -1;
            const double cur_speed = playback_.speed();
            for (size_t i = 0; i < playback_speeds.size(); ++i) {
                if (std::abs(playback_speeds[i] - cur_speed) < 0.01) {
                    spd_idx = static_cast<int>(i);
                    break;
                }
            }
            if (rows.segmented("playback-speed", lyren::tr("Playback speed"), {}, spd_labels, spd_idx, false, true)) {
                const double spd = playback_speeds[static_cast<size_t>(spd_idx)];
                playback_.set_speed(static_cast<float>(spd));
                shell_.set_setting("playback", "speed", std::format("{:.2f}", spd));
            }
        }

        eq_card(ui, rows);

        bool skip = skip_now;
        if (rows.toggle("trial", lyren::tr("Skip previews"), lyren::tr("Pass over songs that only play a short clip"), skip, true, false)) {
            shell_.set_setting("playback", "trial", skip ? "\"skip\"" : "\"play\"");
        }
        rows.bool_setting("auto-fallback", lyren::tr("Auto source fallback"), lyren::tr("Match and play from another platform when a song is unavailable"),
                          env_.config.playback.auto_fallback, "playback", "auto_fallback", false, false);
        rows.bool_setting("lyric-fallback", lyren::tr("Cross-platform lyrics fallback"), lyren::tr("Look up lyrics or word timing on other platforms when missing"),
                          env_.config.playback.lyric_fallback, "playback", "lyric_fallback", false, false);
        const bool has_dislikes = browser_.supports(Page::dislikes, browser_.active(), browser_.active_key().instance);
        rows.bool_setting("normalize", lyren::tr("Volume normalization"), lyren::tr("Even out loudness between songs"), norm_now, "playback", "normalize", false, !has_dislikes);
        if (has_dislikes &&
            rows.button("open-dislikes", lyren::tr("Disliked"), lyren::tr("Manage what you hear in recommendations"), lyren::tr("Open"), "thumbs-down", false, true)) {
            browser_.open(Page::dislikes);
        }
    }

    void SettingsPage::eq_card(ui::Ui &ui, Rows &rows) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &eq_cfg = env_.config.playback.eq;
        audio::EqSettings active_eq = eq_draft_ ? *eq_draft_ : eq_cfg.to_settings();

        bool enabled = eq_cfg.enabled;
        if (rows.toggle("eq-enabled", lyren::tr("Equalizer"), lyren::tr("10-band biquad equalizer"), enabled, true, false)) {
            eq_draft_.reset();
            eq_drag_band_ = -1;
            eq_reset_band_ = -1;
            shell_.set_setting("playback.eq", "enabled", enabled ? "true" : "false");
        }

        const float body_a = ui.anim(ui.id("eq-body-a"), eq_cfg.enabled ? 1.f : 0.42f, pace::steady);
        const auto *matched = audio::match_eq_preset(active_eq.bands);
        const std::string_view preset_label = matched ? lyren::tr(matched->name) : lyren::tr("Custom");

        {
            Fade dim(p, body_a);
            ui::Enabled live(ui, eq_cfg.enabled, 1);
            if (auto pill = rows.picker("eq-preset", lyren::tr("Preset"), {}, preset_label, false, false, 180.f)) {
                std::vector<ui::MenuItem> menu;
                for (const auto &preset : audio::eq_presets()) {
                    const bool on = matched && matched->id == preset.id;
                    menu.push_back({.label = std::string(lyren::tr(preset.name)),
                                    .action =
                                        [this, id = preset.id, bands = preset.bands] {
                                            eq_draft_.reset();
                                            eq_drag_band_ = -1;
                                            eq_reset_band_ = -1;
                                            const std::string qid = toml_quote(id);
                                            const std::string arr = std::format("{::.1f}", bands);
                                            std::inplace_vector<SettingChange, 3> changes{{"playback.eq", "preset", qid}, {"playback.eq", "bands", arr}};
                                            if (id == "flat") {
                                                changes.push_back({"playback.eq", "preamp", "0.0"});
                                            }
                                            shell_.set_settings(changes);
                                        },
                                    .checked = on});
                }
                ui.open_menu(pill->x, pill->bottom() + 6, std::move(menu));
            }
        }

        // 10-band vertical fader bank.
        {
            const Rect rr = rows.row(172, false, false);
            Fade dim(p, body_a);
            ui::Enabled live(ui, eq_cfg.enabled, 1);

            constexpr float pad_x = 20.f, top_y = 26.f, bottom_h = 26.f;
            const auto scale_st = t.style(type::micro, t.faint(), text::tabular_nums);
            const float scale_w = std::max(28.f, std::ceil(std::max(p.measure("+12", scale_st), p.measure("-12", scale_st))) + 6.f);
            const float rail_top = rr.y + top_y;
            const float rail_h = rr.h - top_y - bottom_h;
            const float mid_y = rail_top + rail_h * 0.5f;
            const float plot_x = rr.x + pad_x + scale_w;
            const float plot_w = std::max(100.f, rr.w - 2 * pad_x - scale_w);
            const float col_w = plot_w / static_cast<float>(audio::eq_band_count);

            ui.label({rr.x + pad_x, rail_top - 7, scale_w - 4, 14}, "+12", scale_st, Align::right);
            ui.label({rr.x + pad_x, mid_y - 7, scale_w - 4, 14}, "0", scale_st, Align::right);
            ui.label({rr.x + pad_x, rail_top + rail_h - 7, scale_w - 4, 14}, "-12", scale_st, Align::right);
            p.rect({plot_x + 4, std::round(mid_y), plot_w - 8, 1}, t.line(0.55f));

            bool commit_bands = false;
            ui.push_id(ui.id("eq-bands"));
            for (size_t i = 0; i < audio::eq_band_count; ++i) {
                const float cx = plot_x + (static_cast<float>(i) + 0.5f) * col_w;
                const Rect hit{plot_x + static_cast<float>(i) * col_w, rail_top - 8, col_w, rail_h + 16};
                const ui::Id bid = ui.id(static_cast<uint64_t>(i));
                const auto it = ui.interact(bid, hit);
                if (it.hovered || it.held) {
                    ui.cursor = wl::Cursor::pointer;
                }
                if (it.double_clicked) {
                    active_eq.bands[i] = 0.f;
                    eq_draft_ = active_eq;
                    eq_drag_band_ = -1;
                    eq_reset_band_ = static_cast<int>(i);
                    playback_.preview_eq(active_eq);
                    commit_bands = true;
                } else if (eq_reset_band_ == static_cast<int>(i)) {
                    if (!it.held && !ui.is_active(bid)) {
                        eq_reset_band_ = -1;
                    }
                } else if (it.pressed || it.held || it.released) {
                    const float norm = std::clamp(1.f - (it.drag_y - rail_top) / rail_h, 0.f, 1.f);
                    const float db = std::round((audio::eq_min_db + norm * (audio::eq_max_db - audio::eq_min_db)) * 2.f) * 0.5f;
                    if (active_eq.bands[i] != db) {
                        active_eq.bands[i] = db;
                        eq_draft_ = active_eq;
                        playback_.preview_eq(active_eq);
                    }
                    eq_drag_band_ = static_cast<int>(i);
                }
                if (eq_drag_band_ == static_cast<int>(i) && !ui.is_active(bid)) {
                    eq_drag_band_ = -1;
                    commit_bands = true;
                }

                const float hot = ui.anim(bid, (it.hovered || it.held) ? 1.f : 0.f, pace::quick);
                const bool dragging = !it.pressed && (it.held || it.released);
                const float val = active_eq.bands[i];
                const float shown_val = ui.spring(ui::sub_id(bid, 1), val, dragging ? 0.f : 220.f);
                const float norm = std::clamp((shown_val - audio::eq_min_db) / (audio::eq_max_db - audio::eq_min_db), 0.f, 1.f);
                const float knob_y = rail_top + (1.f - norm) * rail_h;

                p.rect({cx - 2.f, rail_top, 4.f, rail_h}, t.text.with_alpha(0.14f), 2.f);
                const float fill_top = std::min(mid_y, knob_y);
                const float fill_h = std::abs(knob_y - mid_y);
                if (fill_h > 0.5f) {
                    p.rect({cx - 2.f, fill_top, 4.f, fill_h}, t.accent.with_alpha(0.72f + 0.28f * hot), 2.f);
                }
                const float r_knob = 4.8f + 1.4f * hot;
                p.rect({cx - r_knob, knob_y - r_knob, r_knob * 2.f, r_knob * 2.f}, t.accent.mix(white, 0.25f * hot), r_knob);

                if (const float db_a = ui.anim(ui::sub_id(bid, 2), (it.hovered || it.held || std::abs(val) >= 0.05f) ? 1.f : 0.f, pace::quick); db_a > 0.01f) {
                    const auto db_txt = small_format<12>("{:+.1f}", val);
                    ui.label({hit.x, rr.y + 4, hit.w, 16}, db_txt, t.style(type::micro, t.text_dim.mix(t.text, hot).with_alpha(db_a), text::tabular_nums), Align::center);
                }
                ui.label({hit.x, rail_top + rail_h + 6, hit.w, 16}, audio::eq_band_labels[i], t.style(type::micro, t.faint().mix(t.text, hot), text::tabular_nums), Align::center);
            }
            ui.pop_id();

            if (commit_bands) {
                const auto *preset = audio::match_eq_preset(active_eq.bands);
                const std::string qid = toml_quote(preset ? preset->id : std::string_view("custom"));
                const std::string arr = std::format("{::.1f}", active_eq.bands);
                const std::array<SettingChange, 2> changes{{
                    {"playback.eq", "preset", qid},
                    {"playback.eq", "bands", arr},
                }};
                shell_.set_settings(changes);
                eq_draft_.reset();
                // Re-apply committed config so audio reverts immediately if writing the config file failed.
                playback_.preview_eq(env_.config.playback.eq.to_settings());
            }
        }

        // Preamp slider (live preview while dragging, commits on release).
        rows.slider(
            "eq-preamp", lyren::tr("Preamp"), lyren::tr("Adjust overall level before equalization"), active_eq.preamp, audio::eq_min_db, audio::eq_max_db, 0.5,
            [](double v) {
                return small_format<24>("{:+.1f} dB", v);
            },
            "playback.eq", "preamp", false, true, body_a, eq_cfg.enabled, 54.f,
            [&](double v) {
                active_eq.preamp = static_cast<float>(v);
                playback_.preview_eq(active_eq);
            },
            [&] {
                playback_.preview_eq(env_.config.playback.eq.to_settings());
            });
    }

    void SettingsPage::lyrics_tab(ui::Ui &ui, Rows &rows) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        // Lyrics: style chooser (visibility belongs to the player bar and D shortcut),
        // followed by a single focused live preview & settings card for the active style.
        {
            const Rect head = rows.row(68, true, false);
            rows.caption(head, lyren::tr("Display style"), lyren::tr("Toggle in player bar or with D"), 0);
        }
        const float tw = (rows.w - 40 - 16) / 2;
        const float tile_h = std::round(std::clamp(tw * 0.46f, 96.f, 134.f));
        const Rect rr = rows.row(tile_h + 62, false, true);
        for (size_t i = 0; i < 2; ++i) {
            const bool island = i == 1;
            const Rect tile{rr.x + 20 + static_cast<float>(i) * (tw + 16), rr.y + 16, tw, tile_h};
            const ui::Id id = ui.id(island ? "mode-island" : "mode-floating");
            const auto name = island ? lyren::tr("Dynamic Island") : lyren::tr("Floating lyrics");
            if (rows.preview(id, tile, shell_.desktop.is_island() == island, {tile.x, tile.bottom() + 10, tile.w, 24}, name, [&](Rect lifted) {
                    desktop_mock(ui, lifted, island);
                })) {
                shell_.desktop.set_island(island);
            }
        }

        const int mode = shell_.desktop.is_island() ? 1 : 0;
        if (lyrics_mode_ != mode) {
            if (lyrics_mode_ >= 0) {
                lyrics_mode_since_ = ui.now;
            }
            lyrics_mode_ = mode;
        }
        const float mode_in = ui.progress(lyrics_mode_since_, pace::arrive);
        Fade mode_fade(p, mode_in);
        rows.extra_dy = (1 - mode_in) * 8;

        if (mode == 0) {
            const auto &lyric_opts = env_.config.desktop_lyrics;
            const float size = t.lyric_size, sub = std::round(size * 0.58f);
            const auto aux = shell_.stage.aux();
            const int aux_rows = (wants_translation(aux) && playback_.has_translation() ? 1 : 0) + (wants_romanization(aux) && playback_.has_romanization() ? 1 : 0);
            const float row_height = std::round(size * 1.35f) + static_cast<float>(aux_rows) * std::round(sub * 1.35f) + 10;
            const float target_stage_h = (lyric_opts.lines == 1 ? 1.f : 2.f) * row_height + 2 * std::round(size * 0.24f) + 28;
            const Rect stage_r = rows.row(std::round(ui.spring(ui.id("lyric-preview-h"), target_stage_h, 240.f)), true, false);
            const Rect wall = stage_r.inset(14);
            if (wall.bottom() >= ui.clip().y && wall.y <= ui.clip().bottom()) {
                wallpaper(ui, wall, rows.radius - 4);
                ui.push_clip(wall);
                {
                    UseTheme on_desktop(ui, shell_.stage_theme());
                    shell_.desktop.floating(ui, wall, false);
                }
                ui.pop_clip();
            }

            {
                const std::array line_labels{lyren::tr("One line"), lyren::tr("Two lines")};
                int line_choice = lyric_opts.lines == 1 ? 0 : 1;
                if (rows.segmented("lyric-lines", lyren::tr("Lines"), {}, line_labels, line_choice, false, false)) {
                    shell_.set_setting("desktop_lyrics", "lines", line_choice == 0 ? "1" : "2");
                }
            }
            {
                const std::array align_labels{lyren::tr("Center"), lyren::tr("Left")};
                int align_choice = lyric_opts.align == LyricAlign::left ? 1 : 0;
                if (rows.segmented("lyric-align", lyren::tr("Alignment"), {}, align_labels, align_choice, false, false)) {
                    shell_.set_setting("desktop_lyrics", "align", align_choice == 1 ? "\"left\"" : "\"center\"");
                }
            }
            rows.slider(
                "lyric-size", lyren::tr("Text size"), {}, lyric_opts.font_size, 16, 72, 1,
                [](double v) {
                    return std::format("{:.0f}", v);
                },
                "desktop_lyrics", "font_size", false, false);
            {
                const bool follows = lyric_opts.highlight == "accent";
                int chosen = follows ? 0 : -1;
                for (size_t i = 0; i < sung_colors.size(); ++i) {
                    if (same_color(lyric_opts.highlight, sung_colors[i])) {
                        chosen = static_cast<int>(i + 1);
                    }
                }
                const int picked = rows.swatches("sung", lyren::tr("Sung words"), {}, sung_colors.size() + 1, chosen, false, false, [&](size_t i, Rect s) {
                    p.rect(s, i == 0 ? shell_.stage_theme().accent : *ui::parse_color(sung_colors[i - 1]), s.w / 2);
                    if (i == 0) {
                        p.icon("image", ui::center(s, 12, 12), white.with_alpha(0.9f));
                    }
                });
                if (picked >= 0 && picked != chosen) {
                    shell_.set_setting("desktop_lyrics", "highlight", picked == 0 ? "\"accent\"" : '"' + std::string(sung_colors[static_cast<size_t>(picked - 1)]) + '"');
                }
            }
            {
                int chosen = -1;
                for (size_t i = 0; i < rest_colors.size(); ++i) {
                    if (same_color(lyric_opts.color, rest_colors[i])) {
                        chosen = static_cast<int>(i);
                    }
                }
                const int picked = rows.swatches("rest", lyren::tr("Other words"), {}, rest_colors.size(), chosen, false, false, [&](size_t i, Rect s) {
                    p.rect(s, *ui::parse_color(rest_colors[i]), s.w / 2);
                });
                if (picked >= 0 && picked != chosen) {
                    shell_.set_setting("desktop_lyrics", "color", '"' + std::string(rest_colors[static_cast<size_t>(picked)]) + '"');
                }
            }
            bool outlined = t.lyric_outline.a > 0;
            if (rows.toggle("outline", lyren::tr("Outline"), lyren::tr("Keeps the words readable over bright wallpapers"), outlined, false, false)) {
                shell_.set_setting("desktop_lyrics", "outline", outlined ? outline_on : outline_off);
            }
            rows.bool_setting("lyric-auto-hide", lyren::tr("Auto-hide"), lyren::tr("Fade out when paused or without lyrics"), lyric_opts.auto_hide, "desktop_lyrics", "auto_hide",
                              false, true);
        } else {
            ui.push_id(ui.id("island-preview"));
            const float open = std::clamp(ui.spring_value(ui.id("island-open"), 0), 0.f, 1.2f);
            const auto &island_options = env_.config.desktop_lyrics.island;
            const float expanded_h = island_options.translation && playback_.has_translation() ? 296.f : 272.f;
            const Rect stage_r = rows.row(std::lerp(100.f, expanded_h, open), true, false);
            const Rect wall = stage_r.inset(14);
            if (wall.bottom() >= ui.clip().y && wall.y <= ui.clip().bottom()) {
                wallpaper(ui, wall, rows.radius - 4);
                ui.push_clip(wall);
                {
                    UseTheme on_desktop(ui, shell_.stage_theme());
                    shell_.desktop.island(ui, wall.x + wall.w / 2, wall.y + 18, false);
                }
                ui.pop_clip();
            }
            ui.pop_id();

            rows.bool_setting("island-cover", lyren::tr("Cover"), lyren::tr("The album cover at the start of the island"), island_options.cover, "desktop_lyrics.island", "cover",
                              false, false);
            rows.bool_setting("island-ring", lyren::tr("Progress ring"), island_options.cover ? lyren::tr("Playback progress around the cover") : lyren::tr("Needs the cover"),
                              island_options.cover && island_options.progress, "desktop_lyrics.island", "progress", false, false, island_options.cover);
            rows.bool_setting("island-translation", lyren::tr("Translation"), lyren::tr("Show translation when expanded"), island_options.translation, "desktop_lyrics.island",
                              "translation", false, true);
        }

        // Shared desktop lyrics settings: opacity and target display output.
        rows.slider(
            "lyric-opacity", lyren::tr("Opacity"), lyren::tr("Transparency of the desktop lyrics overlay"), env_.config.desktop_lyrics.opacity, 0.2, 1.0, 0.05,
            [](double v) {
                return std::format("{:.0f}%", v * 100.0);
            },
            "desktop_lyrics", "opacity", true, false);
        {
            if (ui.now - outputs_checked_ >= 1.0) {
                cached_outputs_ = shell_.list_outputs();
                outputs_checked_ = ui.now;
            }
            const std::string &current_out = env_.config.desktop_lyrics.output;
            auto output_label = [](const std::string &name, const std::string &desc) {
                return desc.empty() ? name : std::format("{} ({})", name, desc);
            };
            std::string display_label = current_out.empty() ? std::string(lyren::tr("Auto")) : current_out;
            for (const auto &[name, desc] : cached_outputs_) {
                if (name == current_out) {
                    display_label = output_label(name, desc);
                    break;
                }
            }
            if (auto pill = rows.picker("lyric-output", lyren::tr("Display"), lyren::tr("Monitor where desktop lyrics appear"), display_label, false, true, 180.f)) {
                cached_outputs_ = shell_.list_outputs();
                outputs_checked_ = ui.now;
                std::vector<ui::MenuItem> menu;
                menu.push_back({.label = std::string(lyren::tr("Auto")),
                                .action =
                                    [this] {
                                        shell_.set_setting("desktop_lyrics", "output", "\"\"");
                                    },
                                .checked = current_out.empty()});
                for (const auto &[name, desc] : cached_outputs_) {
                    menu.push_back({.label = output_label(name, desc),
                                    .action =
                                        [this, name] {
                                            shell_.set_setting("desktop_lyrics", "output", toml_quote(name));
                                        },
                                    .checked = current_out == name});
                }
                ui.open_menu(pill->x, pill->bottom() + 6, std::move(menu));
            }
        }
    }

    void SettingsPage::release_cache() {
        system_fonts_.reset();
        if (font_scan_ready_.load(std::memory_order_acquire)) {
            if (font_scan_thread_.joinable()) {
                font_scan_thread_.join();
            }
            scanned_fonts_.reset();
            font_scan_started_ = false;
            font_scan_ready_.store(false, std::memory_order_relaxed);
        }
        cached_outputs_.clear();
        cached_outputs_.shrink_to_fit();
        outputs_checked_ = -100;
    }

    void SettingsPage::services_tab(ui::Ui &ui, Rows &rows) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &entries = env_.providers.entries();
        int connected_count = 0, account_sources = 0;
        for (const auto &entry : entries) {
            if (entry.provider->capabilities.accounts) {
                ++account_sources;
                if (env_.signed_in(entry.source, entry.instance)) {
                    ++connected_count;
                }
            }
        }
        {
            const auto count_str = lyren::trf("{}/{} connected", connected_count, account_sources);
            const auto note_st = t.style(type::caption, t.text_dim);
            const float cw = std::ceil(p.measure(count_str, note_st)) + 1;
            ui.label({rows.x + 4, rows.y, cw, 20}, count_str, note_st);
            if (rows.w - cw > 180) {
                p.icon("lock", {rows.x + 4 + cw + 14, rows.y + 4, 12, 12}, t.faint());
                ui.label({rows.x + 4 + cw + 30, rows.y, rows.w - cw - 34, 20}, lyren::tr("Sign-ins are encrypted on this device"), t.style(type::caption, t.faint()));
            }
            rows.y += 28;
        }

        std::optional<SourceKey> open_profile_of, sign_in_of, sign_out_of, switch_to;
        std::optional<std::pair<std::string, std::string>> remove_subsonic;
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto &entry = entries[i];
            const auto &caps = entry.provider->capabilities;
            const auto &account = library_.shelf(entry.source, entry.instance).account;
            const bool has_acct = caps.accounts;
            const bool is_subsonic = entry.source == Source::subsonic;
            const bool in = has_acct && env_.signed_in(entry.source, entry.instance);
            const bool active = entry.source == browser_.active() && entry.instance == browser_.active_key().instance;
            const bool qr = caps.qr_login;
            const bool signer_only = has_acct && accounts_.signer_connected(entry.source, entry.instance);
            const Rect rr = rows.row(68, i == 0, i + 1 == entries.size());
            const ui::Id rid = ui::sub_id(ui.id("svc-row"), i);

            const Rect face{rr.x + 20, rr.y + (rr.h - 40) / 2, 40, 40};
            if (active) {
                p.rect(face.inset(-2.5f), {}, 22.5f, t.accent.with_alpha(0.85f), 1.5f);
            }
            const bool is_local = entry.source == Source::local;
            source_face(ui, face, entry.source, account ? std::optional<std::string_view>(account->avatar) : std::nullopt);

            // Right-aligned actions.
            float right = rr.right() - 20;
            if (is_local) {
                const Rect scan_r{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                if (local_ && local_->scanning()) {
                    ui.spinner(ui::center(scan_r, 16, 16), t.text_dim, 2);
                } else if (local_ && ui.icon_button(ui::sub_id(rid, 6), scan_r, "refresh-cw", 15, false, lyren::tr("Rescan"))) {
                    local_->rescan();
                }
                right = scan_r.x - 8;
                const auto flbl = lyren::tr("Folders");
                const float fw = ui.button_width(flbl, true);
                const Rect fr{right - fw, rr.y + (rr.h - control::medium) / 2, fw, control::medium};
                if (ui.button(ui::sub_id(rid, 7), fr, flbl, ui::ButtonKind::secondary, "folder")) {
                    shell_.dialogs.manage_local_folders(ui);
                }
                right = fr.x - 10;
            } else if (has_acct) {
                if (is_subsonic && accounts_.on_remove_subsonic) {
                    const Rect del_r{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui::sub_id(rid, 8), del_r, "trash", 15, false, lyren::tr("Remove server"))) {
                        remove_subsonic = {entry.instance, entry.name};
                    }
                    right = del_r.x - 8;
                }
                if (in) {
                    const Rect out_r{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui::sub_id(rid, 3), out_r, "log-out", 16, false, lyren::tr("Sign out"))) {
                        sign_out_of = SourceKey{entry.source, entry.instance};
                    }
                    right = out_r.x - 8;
                    if (caps.session_import) {
                        const Rect edit_r{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                        if (ui.icon_button(ui::sub_id(rid, 4), edit_r, "pencil", 15, false, lyren::tr("Edit connection"))) {
                            sign_in_of = SourceKey{entry.source, entry.instance};
                        }
                        right = edit_r.x - 8;
                    }
                    if (account) {
                        const auto prof_lbl = rr.w < 540 ? std::string_view{} : lyren::tr("My profile");
                        const float pw = prof_lbl.empty() ? control::medium + 4 : ui.button_width(prof_lbl, true);
                        const Rect prof_r{right - pw, rr.y + (rr.h - control::medium) / 2, pw, control::medium};
                        if (ui.button(ui::sub_id(rid, 2), prof_r, prof_lbl, active ? ui::ButtonKind::tonal : ui::ButtonKind::secondary, "user",
                                      prof_lbl.empty() ? lyren::tr("My profile") : std::string_view{})) {
                            open_profile_of = SourceKey{entry.source, entry.instance};
                        }
                        right = prof_r.x - 10;
                    }
                } else {
                    if (signer_only) {
                        const Rect disc_r{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                        if (ui.icon_button(ui::sub_id(rid, 5), disc_r, "log-out", 16, false, lyren::tr("Disconnect signing service"))) {
                            sign_out_of = SourceKey{entry.source, entry.instance};
                        }
                        right = disc_r.x - 8;
                    }
                    const auto label = lyren::tr(qr ? "Scan to sign in" : is_subsonic ? "Connect server" : "Connect account");
                    const float bw = ui.button_width(label, true);
                    const Rect btn{right - bw, rr.y + (rr.h - control::medium) / 2, bw, control::medium};
                    if (ui.button(ui::sub_id(rid, 1), btn, label, ui::ButtonKind::tonal, qr ? "qr-code" : "link")) {
                        sign_in_of = SourceKey{entry.source, entry.instance};
                    }
                    right = btn.x - 10;
                }
            }

            const float tx = face.right() + 14, text_w = std::max(0.f, right - tx);
            const auto name_style = t.style(type::body, t.text, text::semibold);
            const auto name_sv = lyren::tr(entry.name);
            const float nw = std::min(std::ceil(p.measure(name_sv, name_style)) + 1, text_w);
            ui.label({tx, rr.y + 13, nw, 22}, name_sv, name_style);
            float bx = tx + nw + 8;
            if (active && bx + 48 < tx + text_w) {
                const auto badge_sv = lyren::tr("Active");
                const auto badge_st = t.style(type::micro, t.accent, text::medium);
                const float bw = std::ceil(p.measure(badge_sv, badge_st)) + 12;
                const Rect pill{bx, rr.y + 15, bw, 18};
                p.rect(pill, t.accent.with_alpha(0.14f), 9);
                ui.label(pill, badge_sv, badge_st, Align::center);
                bx += bw + 6;
            }
            if (account && account->vip) {
                const auto vip_st = t.style(type::micro, t.accent, text::semibold);
                const float vw = std::ceil(p.measure("VIP", vip_st)) + 10;
                if (bx + vw <= tx + text_w) {
                    const Rect pill{bx, rr.y + 15, vw, 18};
                    p.rect(pill, t.accent.with_alpha(0.14f), 9);
                    ui.label(pill, "VIP", vip_st, Align::center);
                }
            }

            std::string local_status;
            if (is_local && local_) {
                if (local_->scanning()) {
                    local_status = std::string(lyren::tr("Scanning folders..."));
                } else if (local_->folders().empty()) {
                    local_status = std::string(lyren::tr("No folders added"));
                } else {
                    local_status = lyren::trf("{} songs, {} folders", local_->all_tracks().size(), local_->folders().size());
                }
            }
            const std::string_view status = is_local && local_    ? std::string_view(local_status)
                                            : !has_acct           ? lyren::tr("No sign-in required")
                                            : account             ? std::string_view(account->name)
                                            : in                  ? lyren::tr("Loading account")
                                            : is_subsonic         ? lyren::tr("Not connected")
                                            : signer_only         ? lyren::tr("Signing service connected, not signed in")
                                            : caps.session_import ? lyren::tr("Not signed in, anonymous playback ready")
                                                                  : lyren::tr("Not signed in");
            ui.label({tx, rr.y + 37, text_w, 18}, status, t.style(type::caption, (!has_acct || account || signer_only) ? t.text_dim : t.faint()));

            // Clicking the info area switches to that platform.
            if (const auto hit = ui.interact(rid, {rr.x + 12, rr.y + 6, std::max(0.f, right - rr.x - 16), rr.h - 12}); !active) {
                if (hit.hovered) {
                    ui.cursor = wl::Cursor::pointer;
                }
                if (hit.clicked) {
                    switch_to = SourceKey{entry.source, entry.instance};
                }
            }
        }
        bool add_subsonic = false;
        if (accounts_.on_upsert_subsonic) {
            add_subsonic = rows.button("add-subsonic", lyren::tr("Self-hosted server"), lyren::tr("Connect Navidrome, Gonic, or another OpenSubsonic server"),
                                       lyren::tr("Add server"), "plus", true, true);
        }
        if (remove_subsonic) {
            auto [inst, name] = std::move(*remove_subsonic);
            ui.confirm(std::string(lyren::tr("Remove Subsonic server")), lyren::trf("{} will be removed from Lyren.", name), std::string(lyren::tr("Remove")), "trash",
                       [this, inst = std::move(inst)] {
                           accounts_.remove_subsonic(inst);
                       });
        } else if (add_subsonic) {
            shell_.account.open(ui);
            accounts_.begin_add_subsonic();
        } else if (open_profile_of) {
            browser_.open_own_profile(std::move(*open_profile_of));
        } else if (switch_to) {
            browser_.switch_platform(switch_to->source, std::move(switch_to->instance));
        } else if (sign_in_of) {
            shell_.account.open(ui);
            accounts_.begin(std::move(*sign_in_of));
        } else if (sign_out_of) {
            accounts_.sign_out(std::move(*sign_out_of));
        }
    }

    void SettingsPage::general_tab(ui::Ui &ui, Rows &rows) {
        // General: language, frame rate, graphics, and config file.
        const std::array<std::string_view, 2> language_labels{"中文", "English"};
        int language = env_.config.interface.language == Language::zh ? 0 : 1;
        if (rows.segmented("language", lyren::tr("Language"), {}, language_labels, language, true, false)) {
            shell_.set_setting("interface", "language", language == 0 ? "\"zh\"" : "\"en\"");
        }
        {
            auto name = [](int fps) {
                return fps == 0 ? std::string(lyren::tr("Display rate")) : std::to_string(fps) + " fps";
            };
            if (auto pill =
                    rows.picker("frame-rate", lyren::tr("Animation frame rate"), lyren::tr("Lower rates save power"), name(env_.config.render.max_fps), false, false, 144.f)) {
                std::vector<ui::MenuItem> menu;
                for (int fps : frame_rates) {
                    menu.push_back({.label = name(fps),
                                    .action =
                                        [this, fps] {
                                            shell_.set_setting("render", "max_fps", std::to_string(fps));
                                        },
                                    .checked = env_.config.render.max_fps == fps});
                }
                ui.open_menu(pill->x, pill->bottom() + 6, std::move(menu));
            }
        }
        const std::array gpus{lyren::tr("Integrated"), lyren::tr("Dedicated")};
        int gpu = static_cast<int>(env_.config.gpu.device);
        if (rows.segmented("gpu", lyren::tr("Graphics"), lyren::tr("Takes effect after a restart"), gpus, gpu, false, false)) {
            shell_.set_setting("gpu", "device", gpu == 0 ? "\"integrated\"" : "\"discrete\"");
        }
        rows.bool_setting("close-to-background", lyren::tr("Close to background"), lyren::tr("Keep playing in the background when the window closes"),
                          env_.config.interface.close_to_background, "interface", "close_to_background", false, false);
        rows.bool_setting("track-notifications", lyren::tr("Track notifications"), lyren::tr("Silent desktop notification on track change when in the background"),
                          env_.config.interface.track_notifications, "interface", "track_notifications", false, false);
        rows.bool_setting("check-updates", lyren::tr("Automatic update checks"), lyren::tr("Check GitHub Releases for new versions on startup"),
                          env_.config.interface.check_updates, "interface", "check_updates", false, true);

        if (!cache_query_pending_ && (cache_checked_ < 0 || ui.now - cache_checked_ >= 5.0)) {
            cache_query_pending_ = true;
            cache_checked_ = ui.now;
            audio::Spool::query_cache_stats([this, gate = cache_gate_](audio::Spool::CacheStats stats) {
                gate->post([this, stats] {
                    cache_query_pending_ = false;
                    if (audio_cache_bytes_ != stats.total || pinned_cache_bytes_ != stats.pinned) {
                        audio_cache_bytes_ = stats.total;
                        pinned_cache_bytes_ = stats.pinned;
                        env_.redraw();
                    }
                });
            });
        }
        const size_t image_cache_bytes = images_.bytes() + images_.disk_bytes();
        const std::string cache_hint =
            pinned_cache_bytes_ > 0 ? lyren::trf("Audio {} (Offline {}), Images {}", std::string_view(format_bytes(audio_cache_bytes_)),
                                                 std::string_view(format_bytes(pinned_cache_bytes_)), std::string_view(format_bytes(image_cache_bytes)))
                                    : lyren::trf("Audio {}, Images {}", std::string_view(format_bytes(audio_cache_bytes_)), std::string_view(format_bytes(image_cache_bytes)));
        if (rows.button("clear-cache", lyren::tr("Cache"), cache_hint, lyren::tr("Clear"), "trash", true, false)) {
            audio::Spool::CacheStats remaining;
            audio::Spool::clear_cache(false, &remaining);
            images_.clear();
            audio_cache_bytes_ = remaining.total;
            pinned_cache_bytes_ = remaining.pinned;
            cache_checked_ = ui.now;
            ui.toast(std::string(lyren::tr(remaining.pinned > 0 ? "Cache cleared (offline songs kept)" : "Cache cleared")), "trash");
            ui.redraw();
        }
        if (rows.button("shortcuts", lyren::tr("Keyboard shortcuts"), lyren::tr("Customize bindings, single-key toggle, and CLI commands"), lyren::tr("Open"), "keyboard", false,
                        false)) {
            shell_.show_shortcuts(ui);
        }
        if (rows.button("config-file", lyren::tr("Config file"), lyren::tr("Corner radius and custom color overrides live here"), lyren::tr("Open"), "file-cog", false, true)) {
            shell_.open_config();
        }

        // About & version status card.
        {
            const Rect rr = rows.row(68, true, true);
            if (rows.visible(rr)) {
                auto &p = ui.painter();
                const auto &t = ui.theme();
                auto &upd = shell_.updates;
                const auto st = upd.status();

                float right = rr.right() - 20;
                if (st == Updates::Status::checking) {
                    const Rect spin{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                    ui.spinner(ui::center(spin, 16, 16), t.text_dim, 2);
                    right = spin.x - 10;
                } else if (st == Updates::Status::available) {
                    const Rect recheck{right - control::medium, rr.y + (rr.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui.id("update-recheck"), recheck, "refresh-cw", 15, false, lyren::tr("Check for updates"))) {
                        upd.check(false);
                    }
                    right = recheck.x - 8;
                    const auto view_lbl = lyren::tr("View release");
                    const float vw = ui.button_width(view_lbl, true);
                    const Rect vbtn{right - vw, rr.y + (rr.h - control::medium) / 2, vw, control::medium};
                    if (ui.button(ui.id("update-open"), vbtn, view_lbl, ui::ButtonKind::tonal, "download")) {
                        upd.open_release();
                    }
                    right = vbtn.x - 14;
                } else {
                    const auto check_lbl = lyren::tr("Check for updates");
                    const float cw = ui.button_width(check_lbl, true);
                    const Rect cbtn{right - cw, rr.y + (rr.h - control::medium) / 2, cw, control::medium};
                    if (ui.button(ui.id("update-check"), cbtn, check_lbl, ui::ButtonKind::secondary, "refresh-cw")) {
                        upd.check(false);
                    }
                    right = cbtn.x - 14;
                }

                const float tx = rr.x + 20, text_w = std::max(0.f, right - tx);
                const auto title_st = t.style(type::body, t.text, text::semibold);
                const auto [b1, b2] = two_line_baselines(p, rr, title_st.size, t.fs(type::caption), 4.f);
                const float name_w = std::min(std::ceil(p.measure("Lyren", title_st)) + 1, text_w);
                p.text(tx, b1, "Lyren", title_st, name_w);
                const auto ver_text = small_format<32>("v{}", upd.current());
                const auto ver_st = t.style(type::micro, t.text_dim, text::medium | text::tabular_nums);
                const float vw = std::ceil(p.measure(ver_text, ver_st)) + 14;
                if (name_w + 8 + vw <= text_w) {
                    const Rect pill{tx + name_w + 8, std::round(cap_center_y(b1, title_st.size) - 9.f), vw, 18};
                    p.rect(pill, t.fill(1.25f), 9);
                    ui.label(pill, ver_text, ver_st, Align::center);
                }

                std::string status_str;
                ui::Color status_col = t.text_dim;
                switch (st) {
                    case Updates::Status::idle:
                        status_str = "GitHub Releases";
                        break;
                    case Updates::Status::checking:
                        status_str = std::string(lyren::tr("Checking for updates..."));
                        break;
                    case Updates::Status::up_to_date:
                        status_str = std::string(lyren::tr("Up to date"));
                        break;
                    case Updates::Status::available:
                        status_str = lyren::trf("Update available: v{}", upd.latest());
                        status_col = t.accent;
                        break;
                    case Updates::Status::failed:
                        status_str = std::string(lyren::tr("Could not check for updates"));
                        break;
                }
                p.text(tx, b2, status_str, t.style(type::caption, status_col), text_w);
            }
        }
    }

    // Precision audio quality readout paired with a real-time multi-band acoustic spectrum driven by output levels.
    void SettingsPage::quality_header(ui::Ui &ui, Rect r, int quality) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto idx = std::min(static_cast<size_t>(std::max(quality, 0)), quality_specs.size() - 1);
        const auto &spec = quality_specs[idx];

        const float dt = meter_time_ > 0 ? static_cast<float>(ui.now - meter_time_) : 0.f;
        meter_.follow(playback_.player().levels(), dt);
        meter_time_ = ui.now;

        float right = r.right();
        if (r.w >= 380) {
            constexpr int bars = 14;
            constexpr float bw = 2.5f, gap = 3.f, max_h = 26.f;
            constexpr float meter_w = bars * bw + (bars - 1) * gap;
            const bool active = playback_.playing() && !playback_.player().buffering() && t.motion > 0;
            const float live = ui.anim(ui.id("audio-spectrum-live"), active ? 1.f : 0.f, 280);
            const float mx = right - meter_w, cy = r.y + r.h / 2;
            const float low = meter_.band(0), mid = meter_.band(1), high = meter_.band(2);
            constexpr float tau = 2 * std::numbers::pi_v<float>;
            for (int i = 0; i < bars; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(bars - 1);
                // Smoothly blend sub-bass/kick on the left, vocals/midrange in the centre, and air/transients on the right.
                const float band = u < 0.45f ? std::lerp(low, mid, u / 0.45f) : std::lerp(mid, high, (u - 0.45f) / 0.55f);
                const float arch = std::sin(std::numbers::pi_v<float> * (0.12f + 0.76f * u));
                const float ripple = 0.5f + 0.5f * std::sin(tau * static_cast<float>(std::fmod(ui.now * (1.5 + 0.19 * i), 1.0)) + static_cast<float>(i) * 0.85f);
                const float energy = std::clamp((0.84f * band + 0.16f * ripple * live) * (0.68f + 0.32f * arch), 0.f, 1.f);
                const float h = bw + (max_h - bw) * energy;
                const ui::Color bar_c = t.text.with_alpha(0.14f).mix(t.accent.with_alpha(0.65f + 0.35f * energy), std::clamp(energy * 1.35f + 0.18f * live, 0.f, 1.f));
                p.rect({mx + static_cast<float>(i) * (bw + gap), cy - h / 2, bw, h}, bar_c, bw / 2);
            }
            if (live > 0.005f || meter_.moving()) {
                ui.keep_animating();
            }
            right = mx - 14;

            const auto &player = playback_.player();
            const auto &stream_spec = playback_.stream_spec();
            const float info_a =
                ui.anim(ui.id("audio-live-info"),
                        playback_.current() && r.w >= 480 && (!player.codec().empty() || !stream_spec.format.empty() || !playback_.level().empty()) ? 1.f : 0.f, pace::steady);
            if (info_a > 0.01f) {
                Fade fade(p, info_a);
                const std::string_view tier_sv = quality_name(playback_.level());
                const std::string_view codec_sv = !player.codec().empty() ? player.codec() : std::string_view(stream_spec.format);
                const uint32_t rate_hz = player.format().rate > 0 ? player.format().rate : static_cast<uint32_t>(std::max(0, stream_spec.sample_rate));
                SmallText<64> tech;
                if (!codec_sv.empty() && (rate_hz > 0 || stream_spec.bit_depth > 0)) {
                    tech = audio_spec_label(codec_sv, stream_spec.bit_depth, rate_hz);
                }
                const float col_w = std::min(148.f, std::max(0.f, right - r.x - 180));
                if (col_w > 48) {
                    if (!tier_sv.empty() && tech.len != 0) {
                        ui.label({right - col_w, r.y + 3, col_w, 18}, tier_sv, t.style(type::caption, t.text, text::medium), Align::right);
                        ui.label({right - col_w, r.y + 22, col_w, 18}, tech, t.style(type::micro, t.faint(), text::tabular_nums), Align::right);
                    } else {
                        const std::string_view single = tech.len != 0 ? std::string_view(tech) : tier_sv;
                        ui.label({right - col_w, r.y + (r.h - 18) / 2, col_w, 18}, single, t.style(type::caption, t.text_dim, text::tabular_nums), Align::right);
                    }
                    right -= col_w + 12;
                }
            }
        }

        const float left_w = std::max(0.f, right - r.x);
        const auto title_st = t.style(type::lead, t.text, text::semibold);
        const auto title_sv = lyren::tr(spec.name);
        const float tw = std::min(std::ceil(p.measure(title_sv, title_st)) + 1, left_w);
        ui.label({r.x, r.y, tw, 22}, title_sv, title_st);

        const auto badge_st = t.style(type::micro, t.accent, text::medium | text::tabular_nums);
        const float bw = std::ceil(p.measure(spec.badge, badge_st)) + 14;
        if (tw + 10 + bw <= left_w) {
            const Rect badge{r.x + tw + 10, r.y + 1, bw, 20};
            p.rect(badge, t.accent.with_alpha(0.13f), 10);
            ui.label(badge, spec.badge, badge_st, Align::center);
        }
        ui.label({r.x, r.y + 25, left_w, 18}, lyren::tr(spec.detail), t.style(type::caption, t.text_dim));
    }

    // A window in miniature, in the colours of a theme: sidebar, page with covers, and a player bar.
    void SettingsPage::theme_mock(ui::Ui &ui, Rect m, const ui::ColorScheme &s, ui::Color accent, bool neutral) {
        auto &p = ui.painter();
        p.rect(m, s.bg, 12);
        const Rect side{m.x + 10, m.y + 14, m.w * 0.22f, m.h - 44};
        for (int i = 0; i < 4; ++i) {
            const float bw = side.w - 6 - static_cast<float>(i % 2) * 8;
            p.rect({side.x, side.y + static_cast<float>(i) * 12, bw, 6}, i == 0 ? accent.with_alpha(0.9f) : s.text.with_alpha(0.16f), 3);
        }
        const Rect page{side.right() + 8, m.y + 8, m.right() - side.right() - 16, m.h - 38};
        p.rect(page, s.surface, 7, s.border.with_alpha(0.55f), 1);
        const float mock_wash = neutral ? (s.dark ? 0.05f : 0.03f) : (s.dark ? 0.14f : 0.07f);
        p.gradient({page.x, page.y, page.w, page.h * 0.5f}, accent.with_alpha(mock_wash), accent.with_alpha(0), 7);
        p.rect({page.x + 10, page.y + 10, page.w * 0.34f, 7}, s.text.with_alpha(0.78f), 3.5f);
        const float cw = (page.w - 20 - 16) / 3;
        for (int i = 0; i < 3; ++i) {
            const Rect c{page.x + 10 + static_cast<float>(i) * (cw + 8), page.y + 26, cw, std::min(cw, page.h - 34)};
            if (i == 0 && playback_.current()) {
                cover(ui, c, playback_.current()->cover, 4, "");
            } else {
                const ui::Color tile_c = s.dark ? s.elevated.mix(accent, 0.24f - 0.07f * static_cast<float>(i)) : s.bg.mix(accent, 0.22f - 0.05f * static_cast<float>(i));
                p.rect(c, tile_c, 4);
            }
        }
        const Rect console{m.x + 8, m.bottom() - 24, m.w - 16, 18};
        p.rect(console, s.surface, 6, s.border.with_alpha(0.45f), 1);
        const float by = console.y + console.h / 2;
        p.rect({console.x + 6, by - 5, 10, 10}, s.text.with_alpha(0.22f), 2.5f);
        p.rect({console.x + 21, by - 2, m.w * 0.14f, 4}, s.text.with_alpha(0.3f), 2);
        const float rail_x = m.x + m.w * 0.42f, rail_w = m.w * 0.36f;
        const bool wave_on = env_.config.interface.progress == ProgressStyle::wave;
        constexpr float tau = 2 * std::numbers::pi_v<float>;
        const bool live = wave_on && playback_.playing() && ui.theme().motion > 0;
        const float speed = live ? 1.f / ui.theme().motion : 0.f;
        const float phase = live ? -static_cast<float>(std::fmod(ui.now * 1.1 * speed, 1.0)) * tau : 0.f;
        const float prog = live ? 0.42f + 0.14f * std::sin(static_cast<float>(ui.now) * 0.7f * speed) : 0.48f;
        if (live) {
            ui.keep_animating();
        }
        p.wave({rail_x, by - 1, rail_w, 2}, rail_w * prog, wave_on ? 1.4f : 0.f, 14, phase, accent, s.text.with_alpha(0.16f));
        p.rect({rail_x - 12, by - 4, 8, 8}, s.text.with_alpha(0.85f), 4);
    }

    // The current cover, blurred, standing in for a desktop wallpaper.
    void SettingsPage::wallpaper(ui::Ui &ui, Rect r, float radius) {
        auto &p = ui.painter();
        p.gradient(r, ui::hsl(0.62f, 0.35f, 0.42f), ui::hsl(0.7f, 0.3f, 0.2f), radius);
        if (const Track *track = playback_.current()) {
            const auto &e = images_.get(track->cover, 128, true);
            if (e.ready) {
                const Rect uv = cover_uv(1, r.w / r.h);
                Fade fade(p, ui.progress(e.ready_at, 400));
                p.image(r, e.tex, radius, white, uv);
            }
        }
        p.gradient(r, {0, 0, 0, 0.05f}, {0, 0, 0, 0.25f}, radius);
    }

    // A desktop in miniature with lyrics on it: a line near the bottom, or the island at the top.
    void SettingsPage::desktop_mock(ui::Ui &ui, Rect m, bool island) {
        auto &p = ui.painter();
        wallpaper(ui, m, 12);
        if (island) {
            const Rect pill{m.x + m.w * 0.3f, m.y + 8, m.w * 0.4f, 18};
            p.shadow({pill.x, pill.y + 2, pill.w, pill.h}, 9, 8, {0, 0, 0, 0.3f});
            p.rect(pill, ink, 9);
            if (env_.config.desktop_lyrics.island.cover) {
                p.rect({pill.x + 4, pill.y + 4, 10, 10}, white.with_alpha(0.75f), 5);
            }
            p.rect({pill.x + (env_.config.desktop_lyrics.island.cover ? 20.f : 10.f), pill.y + 7, pill.w * 0.5f, 4}, white.with_alpha(0.85f), 2);
            return;
        }
        const auto &opts = env_.config.desktop_lyrics;
        const bool two_lines = opts.lines != 1;
        const bool left_align = opts.align == LyricAlign::left;
        const float main_w = m.w * 0.56f, sub_w = m.w * 0.34f;
        const float x0 = left_align ? m.x + m.w * 0.12f : m.x + (m.w - main_w) / 2;
        const float x1 = left_align ? x0 : m.x + (m.w - sub_w) / 2;
        const float by = m.bottom() - (two_lines ? 26.f : 20.f);
        p.rect({x0 - 1.5f, by - 1.5f, main_w + 3, 9}, {0, 0, 0, 0.35f}, 4.5f);
        p.rect({x0, by, main_w, 6}, white.with_alpha(0.95f), 3);
        if (two_lines) {
            p.rect({x1, by + 12, sub_w, 4}, white.with_alpha(0.7f), 2);
        }
    }

} // namespace lyren
