#include <algorithm>
#include <cmath>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "core/utf8.hpp"
#include "ui/ui.hpp"

namespace lyren::ui {

    constexpr double blink_half = 0.53, blink_for = 10;

    // Populates text_input.surrounding with a UTF-8 aligned window under Wayland's 4000-byte limit.
    static void fill_surrounding(wl::TextInputState &dst, std::string_view text, size_t cursor, size_t anchor) {
        constexpr size_t max_bytes = 3800;
        if (text.size() <= max_bytes) {
            dst.surrounding.assign(text);
            dst.cursor = static_cast<int>(cursor);
            dst.anchor = static_cast<int>(anchor);
            return;
        }
        size_t start = cursor > max_bytes / 2 ? cursor - max_bytes / 2 : 0;
        if (start + max_bytes > text.size()) {
            start = text.size() - max_bytes;
        }
        while (start < text.size() && (static_cast<unsigned char>(text[start]) & 0xc0u) == 0x80u) {
            ++start;
        }
        size_t end = std::min(text.size(), start + max_bytes);
        while (end > start && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0u) == 0x80u) {
            --end;
        }
        dst.surrounding.assign(text.substr(start, end - start));
        dst.cursor = static_cast<int>(std::clamp(cursor, start, end) - start);
        dst.anchor = static_cast<int>(std::clamp(anchor, start, end) - start);
    }

    // Pen x (em) where the cluster containing byte b starts.
    static float x_at(const text::Shaped &sh, size_t size, size_t b) {
        const auto &gs = sh.glyphs;
        if (gs.size() >= 2 && gs.front().cluster > gs.back().cluster) {
            if (b == 0) {
                return sh.width;
            }
            if (b >= size) {
                return 0.f;
            }
            for (size_t i = 0; i < gs.size();) {
                size_t j = i + 1;
                while (j < gs.size() && gs[j].cluster == gs[i].cluster) {
                    ++j;
                }
                if (gs[i].cluster < b) {
                    return gs[i].x;
                }
                if (gs[i].cluster == b) {
                    return j < gs.size() ? gs[j].x : sh.width;
                }
                i = j;
            }
            return 0.f;
        }
        if (b >= size) {
            return sh.width;
        }
        for (auto &g : gs) {
            if (g.cluster >= b) {
                return g.x;
            }
        }
        return sh.width;
    }

    namespace {
        struct ComposedView {
            std::string composed;
            std::string_view shown;
            size_t caret = 0, pre_begin = 0, pre_end = 0;
            bool show_caret = false;
        };

        ComposedView compose_preedit(const std::string &text, size_t cursor, const std::string &preedit, int preedit_cursor, bool focused) {
            ComposedView out{.shown = text, .caret = cursor, .show_caret = focused};
            if (focused && !preedit.empty()) {
                out.composed = text.substr(0, cursor) + preedit + text.substr(cursor);
                out.shown = out.composed;
                out.pre_begin = cursor;
                out.pre_end = cursor + preedit.size();
                out.show_caret = preedit_cursor >= 0;
                out.caret = out.pre_begin + std::min(static_cast<size_t>(std::max(preedit_cursor, 0)), preedit.size());
            }
            return out;
        }
    } // namespace

    // Cluster boundary nearest to x (em).
    static size_t offset_at(const text::Shaped &sh, size_t size, float x) {
        auto &gs = sh.glyphs;
        if (gs.size() >= 2 && gs.front().cluster > gs.back().cluster) {
            size_t left_edge = size;
            for (size_t i = 0; i < gs.size();) {
                size_t j = i + 1;
                while (j < gs.size() && gs[j].cluster == gs[i].cluster) {
                    ++j;
                }
                const float end = j < gs.size() ? gs[j].x : sh.width;
                if (x < (gs[i].x + end) / 2) {
                    return left_edge;
                }
                left_edge = gs[i].cluster;
                i = j;
            }
            return 0;
        }
        for (size_t i = 0; i < gs.size();) {
            size_t j = i + 1;
            while (j < gs.size() && gs[j].cluster == gs[i].cluster) {
                ++j;
            }
            float end = j < gs.size() ? gs[j].x : sh.width;
            if (x < (gs[i].x + end) / 2) {
                return gs[i].cluster;
            }
            i = j;
        }
        return size;
    }

    void Ui::invalidate_text_layout() {
        for (auto [id, box] : edits_) {
            box.cached_size = -1;
        }
    }

    // Unlike display text, an editor keeps every space and the empty line after a trailing newline.
    const std::vector<Ui::EditLine> &Ui::edit_lines(EditBox &box, std::string_view text, float size, float width) {
        if (box.cached_size == size && box.cached_width == width && box.cached_text == text) {
            return box.lines;
        }
        box.cached_text.assign(text);
        box.cached_size = size;
        box.cached_width = width;
        box.lines.clear();
        struct Cluster {
            size_t byte;
            float width;
        };
        std::vector<Cluster> clusters;
        size_t from = 0;
        for (;;) {
            size_t end = std::min(text.find('\n', from), text.size());
            auto paragraph = text.substr(from, end - from);
            const auto &sh = p_->shape(paragraph, {.size = size});
            const auto &g = sh.glyphs;
            clusters.clear();
            for (size_t i = 0; i < g.size();) {
                size_t next = i + 1;
                while (next < g.size() && g[next].cluster == g[i].cluster) {
                    ++next;
                }
                float right = next < g.size() ? g[next].x : sh.width;
                clusters.push_back({g[i].cluster, (right - g[i].x) * size});
                i = next;
            }
            // HarfBuzz returns RTL glyphs in visual order; line boundaries still follow the source bytes.
            std::ranges::sort(clusters, {}, &Cluster::byte);
            auto char_at = [&](size_t byte) {
                size_t pos = byte;
                return utf8::decode(paragraph, pos);
            };
            auto wide = [&](size_t byte) {
                return char_at(byte) >= 0x2e80;
            };
            auto closing = [&](size_t byte) {
                return std::u32string_view(U"，。、；：？！）」』》〉】”’…").contains(char_at(byte));
            };
            size_t start = 0, word = 0;
            float used = 0;
            for (size_t i = 0; i < clusters.size(); ++i) {
                if (i > 0) {
                    const size_t cb = clusters[i].byte, pb = clusters[i - 1].byte;
                    if (cb > 0 && (paragraph[cb - 1] == ' ' || paragraph[cb - 1] == '\t' || wide(cb) || wide(pb)) && !closing(cb)) {
                        word = i;
                    }
                }
                used += clusters[i].width;
                while (i > start && used > width) {
                    size_t cut = word > start ? word : i;
                    box.lines.push_back({from + (start == 0 ? 0 : clusters[start].byte), from + clusters[cut].byte});
                    while (start < cut) {
                        used -= clusters[start++].width;
                    }
                }
            }
            box.lines.push_back({from + (start == 0 || clusters.empty() ? 0 : clusters[start].byte), end});
            if (end == text.size()) {
                return box.lines;
            }
            from = end + 1;
        }
    }

    template <class Line>
    static size_t edit_row(const std::vector<Line> &lines, size_t byte, bool line_end) {
        auto it = std::ranges::upper_bound(lines, byte, {}, &Line::from);
        size_t row = it == lines.begin() ? 0 : static_cast<size_t>(it - lines.begin() - 1);
        return line_end && row > 0 && lines[row - 1].to == byte ? row - 1 : row;
    }

    namespace {
        size_t count_codepoints(std::string_view s) {
            size_t n = 0;
            for (unsigned char c : s) {
                n += (c & 0xc0) != 0x80;
            }
            return n;
        }

        size_t byte_at_codepoint(std::string_view s, size_t target_cp) {
            size_t cp = 0;
            for (size_t i = 0; i < s.size(); ++i) {
                if ((static_cast<unsigned char>(s[i]) & 0xc0) != 0x80) {
                    if (cp == target_cp) {
                        return i;
                    }
                    ++cp;
                }
            }
            return s.size();
        }

        struct MaskedView {
            std::array<char, 384> stack{};
            std::string heap;
            std::string_view view;

            explicit MaskedView(std::string_view s) {
                const size_t n = count_codepoints(s);
                if (n * 3 <= stack.size()) {
                    char *p = stack.data();
                    for (size_t i = 0; i < n; ++i) {
                        p[0] = '\xe2', p[1] = '\x80', p[2] = '\xa2';
                        p += 3;
                    }
                    view = {stack.data(), n * 3};
                } else {
                    heap.reserve(n * 3);
                    for (size_t i = 0; i < n; ++i) {
                        heap.append("\xe2\x80\xa2");
                    }
                    view = heap;
                }
            }
        };
    } // namespace

    void Ui::edit_pointer(Id id, EditBox &box, std::string_view text, const Interaction &it, std::function_ref<size_t(float, float)> hit, bool secret) {
        if (it.pressed) {
            focus = id;
            box.blink = now;
            box.preferred_x = -1;
            box.selecting = !it.double_clicked;
            const size_t at = hit(it.px, it.py);
            if (it.double_clicked) {
                if (secret) {
                    box.edit.select_all(text);
                } else {
                    box.edit.select_word(text, at);
                }
                box.line_end = false;
            } else {
                box.edit.move(at, it.mods & wl::mod_shift);
            }
        }
        // A fast drag may start and finish between two frames. Only the release knows its final position.
        if (box.selecting && focus == id && (it.held || it.released) && (!it.pressed || it.drag_x != it.px || it.drag_y != it.py)) {
            box.edit.move(hit(it.drag_x, it.drag_y), true);
            box.blink = now;
        }
    }

    void Ui::edit_input(Id id, EditBox &box, std::string &text, bool &submitted, float multiline_width, bool secret) {
        FrameInput &in = *in_;
        TextEdit &e = box.edit;
        bool multiline = multiline_width > 0;
        bool touched = false;
        // Input method, in the protocol's order: delete around the cursor, insert the commit, then the new preedit.
        if (in.delete_before || in.delete_after) {
            size_t a = char_boundary(text, e.lo() - std::min<size_t>(e.lo(), in.delete_before));
            size_t b = char_boundary(text, e.hi() + in.delete_after);
            e.erase(text, a, b);
            touched = true;
        }
        if (!in.commit.empty()) {
            e.insert(text, in.commit, multiline), touched = true;
        }
        if (in.preedit) {
            box.preedit = *in.preedit;
            box.preedit_cursor = in.preedit_cursor;
            touched = true;
        }
        if (in.paste) {
            e.insert(text, *in.paste, multiline), touched = true;
        }
        if (touched) {
            box.preferred_x = -1;
            box.line_end = false;
        }
        in.delete_before = in.delete_after = 0;
        in.commit.clear();
        in.preedit.reset();
        in.paste.reset();

        for (auto k = in.keys.begin(); k != in.keys.end() && focus == id;) {
            std::string copied;
            TextEdit::Key r;
            bool up = k->keysym == XKB_KEY_Up || k->keysym == XKB_KEY_KP_Up;
            bool down = k->keysym == XKB_KEY_Down || k->keysym == XKB_KEY_KP_Down;
            bool home = k->keysym == XKB_KEY_Home || k->keysym == XKB_KEY_KP_Home;
            bool end = k->keysym == XKB_KEY_End || k->keysym == XKB_KEY_KP_End;
            if (multiline && (up || down || ((home || end) && !(k->mods & wl::mod_ctrl)))) {
                float size = theme_->fs(type::body);
                const auto &lines = edit_lines(box, text, size, multiline_width);
                size_t row = edit_row(lines, e.cursor, box.line_end);
                size_t at;
                if (up || down) {
                    auto line = std::string_view(text).substr(lines[row].from, lines[row].to - lines[row].from);
                    if (box.preferred_x < 0) {
                        box.preferred_x = x_at(p_->shape(line, {}), line.size(), e.cursor - lines[row].from);
                    }
                    row = up ? (row ? row - 1 : 0) : std::min(row + 1, lines.size() - 1);
                    line = std::string_view(text).substr(lines[row].from, lines[row].to - lines[row].from);
                    at = lines[row].from + offset_at(p_->shape(line, {}), line.size(), box.preferred_x);
                } else {
                    at = home ? lines[row].from : lines[row].to;
                    box.preferred_x = -1;
                }
                e.move(at, k->mods & wl::mod_shift);
                box.line_end = at == lines[row].to;
                r = TextEdit::Key::moved;
            } else {
                auto before = e;
                r = e.apply(text, *k, copied, multiline);
                if (r == TextEdit::Key::edited || e.cursor != before.cursor || e.anchor != before.anchor) {
                    box.preferred_x = -1;
                    box.line_end = k->keysym == XKB_KEY_Left || k->keysym == XKB_KEY_KP_Left;
                }
            }
            if (r == TextEdit::Key::ignored) {
                ++k;
                continue;
            }
            k = in.keys.erase(k);
            touched = true;
            if (r == TextEdit::Key::submit) {
                submitted = true;
            } else if (r == TextEdit::Key::cancel) {
                focus = 0;
            } else if (r == TextEdit::Key::copy) {
                if (!secret) {
                    copy = std::move(copied);
                }
            } else if (r == TextEdit::Key::paste) {
                want_paste = true;
            }
        }
        if (touched) {
            consumed_ = true, box.blink = now;
        }
    }

    bool Ui::text_box(Id id, Rect r, std::string &text, std::string_view placeholder, std::string_view icon, std::string_view shortcut, bool secret) {
        const Theme &t = *theme_;
        EditBox &box = edits_[id];
        box.seen = frame_;
        box.edit.clamp(text);
        TextStyle st = t.style(type::label, t.text);
        constexpr float pad = 14;
        bool has_clear = !text.empty();
        Rect clear_r{r.right() - r.h, r.y, r.h, r.h};
        const TextStyle key_st = t.style(type::micro, t.faint(), text::medium);
        const float key_w = !shortcut.empty() && text.empty() && focus != id ? std::max(18.f, std::ceil(p_->measure(shortcut, key_st)) + 10) : 0;
        Rect inner{r.x + pad + (icon.empty() ? 0 : 24), r.y, 0, r.h};
        inner.w = (has_clear ? clear_r.x : r.right() - (key_w > 0 ? key_w + 14 : pad)) - inner.x;

        // The clear button sits inside the field, so it asks for presses first.
        Interaction clear = has_clear ? interact(sub_id(id, 0xc1), clear_r) : Interaction{};
        Interaction it = interact(id, r);
        if (clear.hovered) {
            cursor = wl::Cursor::pointer;
        } else if (it.hovered) {
            cursor = wl::Cursor::text;
        }
        if (clear.clicked) {
            text.clear();
            box.edit = {};
            box.preedit.clear();
            box.preedit_cursor = -1;
            focus = id;
        }
        auto hit = [&](float px, float) {
            if (secret) {
                const MaskedView mv(text);
                const size_t mb = offset_at(p_->shape(mv.view, st), mv.view.size(), (px - inner.x + box.scroll_x) / st.size);
                return byte_at_codepoint(text, mb / 3);
            }
            return offset_at(p_->shape(text, st), text.size(), (px - inner.x + box.scroll_x) / st.size);
        };
        edit_pointer(id, box, text, it, hit, secret);

        bool focused = focus == id && !disabled, submitted = false;
        if (focused) {
            edit_input(id, box, text, submitted, 0, secret);
        } else {
            box.preedit.clear();
        }
        focused = focus == id && !disabled;
        box.edit.clamp(text);

        float hot = anim_zero(id, it.hovered ? 1 : 0, pace::quick), f = anim_zero(sub_id(id, 0xf0), focused ? 1 : 0, pace::quick);
        Color fill = t.fill(1 + 0.5f * hot * (1 - f));
        if (f > 0.01f) {
            p_->rect(r, fill, t.round(r.h), t.accent.with_alpha(0.75f * f), 1);
        } else {
            p_->rect(r, fill, t.round(r.h));
        }
        if (!icon.empty()) {
            p_->icon(icon, {r.x + pad, r.y + (r.h - 16) / 2, 16, 16}, t.text_dim.mix(t.text, f));
        }

        // What is shown: the text with the preedit spliced in at the cursor.
        const TextEdit &e = box.edit;
        const auto cv = compose_preedit(text, e.cursor, box.preedit, box.preedit_cursor, focused);
        const std::string_view raw_shown = cv.shown;
        std::optional<MaskedView> masked;
        if (secret && !raw_shown.empty()) {
            masked.emplace(raw_shown);
        }
        const std::string_view shown = masked ? masked->view : raw_shown;
        auto to_shown = [&](size_t raw_b) {
            return secret ? count_codepoints(raw_shown.substr(0, std::min(raw_b, raw_shown.size()))) * 3 : raw_b;
        };
        const size_t caret = to_shown(cv.caret), pre_begin = to_shown(cv.pre_begin), pre_end = to_shown(cv.pre_end);
        const bool show_caret = cv.show_caret;
        const auto &sh = p_->shape(shown, st);
        auto x_of = [&](size_t b) {
            return x_at(sh, shown.size(), b) * st.size;
        };
        float text_w = sh.width * st.size;
        if (focused) {
            float cx = x_of(caret);
            if (cx - box.scroll_x > inner.w - 2) {
                box.scroll_x = cx - inner.w + 2;
            }
            if (cx < box.scroll_x) {
                box.scroll_x = cx;
            }
        }
        box.scroll_x = std::clamp(box.scroll_x, 0.f, std::max(0.f, text_w - inner.w + 2));

        float ox = inner.x - box.scroll_x;
        float a = p_->ascent(st.size), d = p_->descent(st.size);
        float baseline = std::round(r.y + (r.h - a - d) / 2 + a);
        float line_h = std::round(st.size * 1.4f), line_y = r.y + (r.h - line_h) / 2;
        push_clip({inner.x - 2, r.y, inner.w + 4, r.h});
        if (shown.empty()) {
            p_->text(inner.x, baseline, placeholder, {.size = st.size, .color = t.faint()}, inner.w);
        } else {
            if (focused && e.has_selection()) {
                const size_t sel_shift = e.cursor == e.lo() ? (cv.pre_end - cv.pre_begin) : 0;
                float x0 = x_of(to_shown(e.lo() + sel_shift)), x1 = x_of(to_shown(e.hi() + sel_shift));
                if (x0 > x1) {
                    std::swap(x0, x1);
                }
                p_->rect({ox + x0, line_y, x1 - x0, line_h}, t.accent.with_alpha(0.35f), 2);
            }
            p_->text_shaped(ox, baseline, shown, sh, st);
            if (pre_end > pre_begin) {
                float p0 = x_of(pre_begin), p1 = x_of(pre_end);
                if (p0 > p1) {
                    std::swap(p0, p1);
                }
                p_->rect({ox + p0, baseline + 3, p1 - p0, 1}, t.text);
            }
        }
        if (focused) {
            float cx = std::round(ox + x_of(show_caret ? caret : pre_begin));
            double since = now - box.blink;
            if (show_caret && (since > blink_for || std::fmod(since, 2 * blink_half) < blink_half)) {
                p_->rect({cx, line_y, 1, line_h}, t.text);
            }
            if (show_caret && since <= blink_for) {
                wake(box.blink + (std::floor(since / blink_half) + 1) * blink_half);
            }
            text_input.enabled = true;
            text_input.x = static_cast<int>(cx), text_input.y = static_cast<int>(line_y);
            text_input.w = 1, text_input.h = static_cast<int>(line_h);
            if (secret) {
                text_input.surrounding.clear();
                text_input.cursor = text_input.anchor = 0;
            } else {
                fill_surrounding(text_input, text, e.cursor, e.anchor);
            }
        }
        pop_clip();

        if (const float ca = anim_zero(sub_id(id, 0xc3), has_clear ? 1.f : 0.f, pace::quick); ca > 0.01f) {
            float ch = anim_zero(sub_id(id, 0xc1), clear.hovered ? 1 : 0, 120);
            p_->icon("circle-x", center(clear_r, 16, 16), t.text_dim.mix(t.text, ch).with_alpha(ca));
        }
        if (const float ka = anim(sub_id(id, 0xc2), !shortcut.empty() && text.empty() && !focused ? 1 : 0, pace::quick); ka > 0.01f && !shortcut.empty()) {
            const float bw = std::max(18.f, std::ceil(p_->measure(shortcut, key_st)) + 10);
            const Rect cap{r.right() - 8 - bw, r.y + (r.h - 18) / 2, bw, 18};
            label(cap, shortcut, {.size = key_st.size, .color = t.faint().with_alpha(ka), .features = key_st.features}, Align::center);
        }
        return submitted;
    }

    void Ui::text_area(Id id, Rect r, std::string &text, std::string_view placeholder, bool framed) {
        const Theme &t = *theme_;
        EditBox &box = edits_[id];
        box.seen = frame_;
        box.edit.clamp(text);
        TextStyle st = t.style(type::body, t.text);
        const float line_h = std::round(st.size * 1.55f);
        Rect inner = framed ? r.inset(10) : r;
        auto it = interact(id, r);
        if (it.hovered) {
            cursor = wl::Cursor::text;
        }
        auto hit = [&](float x, float y) {
            const auto &lines = edit_lines(box, text, st.size, inner.w);
            size_t row = static_cast<size_t>(std::clamp(std::floor((y - inner.y + box.scroll_y) / line_h), 0.f, static_cast<float>(lines.size() - 1)));
            auto line = std::string_view(text).substr(lines[row].from, lines[row].to - lines[row].from);
            size_t at = lines[row].from + offset_at(p_->shape(line, st), line.size(), (x - inner.x) / st.size);
            box.line_end = at == lines[row].to;
            return at;
        };
        edit_pointer(id, box, text, it, hit);

        bool focused = focus == id && !disabled, submitted = false;
        if (focused) {
            edit_input(id, box, text, submitted, inner.w);
        } else {
            box.preedit.clear();
        }
        focused = focus == id && !disabled;
        box.edit.clamp(text);
        if (framed) {
            float f = anim_zero(sub_id(id, 0xf0), focused ? 1 : 0, pace::quick);
            if (f > 0.01f) {
                p_->rect(r, t.fill(0.9f), t.radius_s(), t.accent.with_alpha(0.75f * f), 1);
            } else {
                p_->rect(r, t.fill(0.9f), t.radius_s());
            }
        }

        const TextEdit &e = box.edit;
        const auto cv = compose_preedit(text, e.cursor, box.preedit, box.preedit_cursor, focused);
        const std::string_view shown = cv.shown;
        const size_t caret = cv.caret, pre_begin = cv.pre_begin, pre_end = cv.pre_end;
        const bool show_caret = cv.show_caret;
        const auto &lines = edit_lines(box, shown, st.size, inner.w);
        size_t caret_row = edit_row(lines, caret, box.line_end);
        float caret_top = static_cast<float>(caret_row) * line_h;
        float max_scroll = std::max(0.f, static_cast<float>(lines.size()) * line_h - inner.h);
        if (focused && box.blink == now) {
            if (caret_top < box.scroll_y) {
                box.scroll_y = caret_top;
            } else if (caret_top + line_h > box.scroll_y + inner.h) {
                box.scroll_y = caret_top + line_h - inner.h;
            }
        }
        if (it.hovered && in_->scroll_y != 0) {
            box.scroll_y += in_->scroll_y * scroll_speed_;
            in_->scroll_y = 0;
            consumed_ = true;
        }
        box.scroll_y = std::clamp(box.scroll_y, 0.f, max_scroll);
        const size_t sel_shift = e.cursor == e.lo() ? (pre_end - pre_begin) : 0;
        const size_t sel_lo = e.lo() + sel_shift, sel_hi = e.hi() + sel_shift;
        float origin = inner.y - box.scroll_y;
        float baseline = (line_h - p_->ascent(st.size) - p_->descent(st.size)) / 2 + p_->ascent(st.size);
        push_clip(inner);
        for (size_t i = 0; i < lines.size(); ++i) {
            float y = origin + static_cast<float>(i) * line_h;
            if (y + line_h < inner.y || y > inner.bottom()) {
                continue;
            }
            const auto &line = lines[i];
            auto part = shown.substr(line.from, line.to - line.from);
            const auto &sh = p_->shape(part, st);
            auto x_of = [&](size_t byte) {
                return inner.x + x_at(sh, part.size(), std::clamp(byte, line.from, line.to) - line.from) * st.size;
            };
            const bool has_nl = line.to < shown.size() && shown[line.to] == '\n';
            if (focused && e.has_selection() && (sel_lo < line.to || (has_nl && sel_lo == line.to)) && sel_hi > line.from) {
                float left = x_of(sel_lo);
                float right = has_nl && sel_hi > line.to ? inner.right() : x_of(sel_hi);
                if (left > right) {
                    std::swap(left, right);
                }
                p_->rect({left, y, right - left, line_h}, t.accent.with_alpha(0.35f), 2);
            }
            if (pre_end > line.from && pre_begin < line.to) {
                float left = x_of(pre_begin), right = x_of(pre_end);
                if (left > right) {
                    std::swap(left, right);
                }
                p_->rect({left, y + baseline + 3, right - left, 1}, t.text);
            }
            p_->text_shaped(inner.x, y + baseline, part, sh, st);
        }
        if (shown.empty()) {
            p_->text(inner.x, inner.y + baseline, placeholder, {.size = st.size, .color = t.faint()}, inner.w);
        }
        if (focused) {
            const auto &line = lines[caret_row];
            auto part = shown.substr(line.from, line.to - line.from);
            float cx = std::round(inner.x + x_at(p_->shape(part, st), part.size(), caret - line.from) * st.size);
            float cy = origin + caret_top;
            double since = now - box.blink;
            if (show_caret && (since > blink_for || std::fmod(since, 2 * blink_half) < blink_half)) {
                p_->rect({cx, cy, 1, line_h}, t.text);
            }
            if (show_caret && since <= blink_for) {
                wake(box.blink + (std::floor(since / blink_half) + 1) * blink_half);
            }
            text_input.enabled = true;
            text_input.x = static_cast<int>(cx);
            text_input.y = static_cast<int>(std::clamp(cy, inner.y, std::max(inner.y, inner.bottom() - line_h)));
            text_input.w = 1, text_input.h = static_cast<int>(line_h);
            fill_surrounding(text_input, text, e.cursor, e.anchor);
        }
        pop_clip();
    }

} // namespace lyren::ui
