#include "ui/ui.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cmath>
#include <ranges>

#include "core/i18n.hpp"

namespace lyren::ui {

    constexpr uint64_t fnv_prime = 0x100000001b3ull;

    static bool take_escape(std::vector<wl::KeyEvent> &keys) {
        auto it = std::ranges::find_if(keys, [](const wl::KeyEvent &k) {
            return k.keysym == XKB_KEY_Escape;
        });
        if (it == keys.end()) {
            return false;
        }
        keys.erase(it);
        return true;
    }

    static Id hash_id(Id seed, std::string_view s) {
        for (unsigned char c : s) {
            seed = (seed ^ c) * fnv_prime;
        }
        return seed;
    }

    Id Ui::id(std::string_view s) const {
        return hash_id(ids_.back(), s);
    }

    Id Ui::id(uint64_t n) const {
        return sub_id(ids_.back(), n);
    }

    void Ui::begin(Painter &painter, const Theme &theme, float w, float h, double now_s, FrameInput &input) {
        p_ = &painter, theme_ = &theme, in_ = &input;
        width = w, height = h, now = now_s;
        ++frame_;
        ids_.resize(1);
        clips_.assign(1, {0, 0, w, h});
        prev_layer_rects_.swap(layer_rects_);
        layer_rects_.clear();
        layer_ = Layer::base;
        cursor = wl::Cursor::arrow;
        text_input.enabled = false;
        text_input.x = text_input.y = text_input.w = text_input.h = text_input.cursor = text_input.anchor = 0;
        text_input.surrounding.clear();
        animating_ = redraw_ = consumed_ = wheel_taken_ = false;
        wake_ = std::numeric_limits<double>::infinity();
        prev_focus_ = focus;
        pressed_id_ = 0;
        had_press_ = std::ranges::any_of(in_->actions, [](const PointerAction &a) {
            return a.press && a.button == BTN_LEFT;
        });
        // A press says the widget needs no explaining: its tip stays away until the pointer has left and come back.
        tip_asked_ = false;
        if (tip_.id && std::ranges::any_of(in_->actions, &PointerAction::press)) {
            tip_.since = std::numeric_limits<double>::infinity();
        }
        scroll_stack_.clear();
        popover_ = nullptr;

        // A press outside an open menu closes it; a left press stops there, a right press may open the next menu.
        if (menu_open()) {
            bool close = take_escape(in_->keys);
            for (auto &a : in_->actions) {
                if (a.press && !close && layer_at(a.x, a.y) != Layer::popup) {
                    close = true;
                    a.consumed = a.button == BTN_LEFT;
                }
            }
            if (close) {
                close_menu();
                consumed_ = true;
            } else {
                const bool ptr_moved = menu_has_ptr_ && in_->inside && (std::abs(in_->x - menu_last_px_) > 0.5f || std::abs(in_->y - menu_last_py_) > 0.5f);
                if (in_->inside) {
                    menu_has_ptr_ = true;
                    menu_last_px_ = in_->x, menu_last_py_ = in_->y;
                }
                if (ptr_moved && menu_rect_.contains(in_->x, in_->y) && menu_sel_ >= 0) {
                    menu_sel_ = -1;
                    redraw_ = true;
                }
                int first = -1, last = -1;
                for (int i = 0; i < static_cast<int>(menu_.size()); ++i) {
                    if (menu_[static_cast<size_t>(i)].action) {
                        if (first < 0) {
                            first = i;
                        }
                        last = i;
                    }
                }
                for (auto k = in_->keys.begin(); k != in_->keys.end();) {
                    if (k->mods & (wl::mod_ctrl | wl::mod_alt | wl::mod_super)) {
                        ++k;
                        continue;
                    }
                    const bool up = k->keysym == XKB_KEY_Up || k->keysym == XKB_KEY_KP_Up;
                    const bool down = k->keysym == XKB_KEY_Down || k->keysym == XKB_KEY_KP_Down;
                    const bool home = k->keysym == XKB_KEY_Home || k->keysym == XKB_KEY_KP_Home;
                    const bool end = k->keysym == XKB_KEY_End || k->keysym == XKB_KEY_KP_End;
                    const bool enter = k->keysym == XKB_KEY_Return || k->keysym == XKB_KEY_KP_Enter;
                    if (!up && !down && !home && !end && !enter) {
                        ++k;
                        continue;
                    }
                    k = in_->keys.erase(k);
                    consumed_ = true;
                    if (enter) {
                        if (menu_sel_ >= 0 && menu_sel_ < static_cast<int>(menu_.size()) && menu_[static_cast<size_t>(menu_sel_)].action) {
                            menu_activate_ = true;
                            break;
                        }
                        continue;
                    }
                    if (first < 0) {
                        continue;
                    }
                    if (home) {
                        menu_sel_ = first;
                    } else if (end) {
                        menu_sel_ = last;
                    } else if (down) {
                        if (menu_sel_ < 0 || menu_sel_ >= last) {
                            menu_sel_ = first;
                        } else {
                            do {
                                ++menu_sel_;
                            } while (menu_sel_ < last && !menu_[static_cast<size_t>(menu_sel_)].action);
                        }
                    } else if (up) {
                        if (menu_sel_ <= first) {
                            menu_sel_ = last;
                        } else {
                            do {
                                --menu_sel_;
                            } while (menu_sel_ > first && !menu_[static_cast<size_t>(menu_sel_)].action);
                        }
                    }
                    menu_scroll_to_sel_ = true;
                }
            }
        }
        pointer_layer_ = layer_at(in_->x, in_->y);
    }

    void Ui::end() {
        draw_modal();
        if (modal_open() && take_escape(in_->keys)) {
            close_modal();
        }
        if (popover_) {
            layer_ = Layer::popup;
            if (popover_interactive_) {
                layer_rects_.push_back({Layer::popup, popover_rect_});
            }
            auto body = std::move(popover_);
            {
                Enabled live(*this, popover_interactive_, 1.f);
                body(*this, popover_rect_);
            }
            layer_ = Layer::base;
        }
        tabs_picked_id_ = 0;
        draw_menu();
        draw_toasts();
        draw_tip();
        if (had_press_ && focus != 0 && focus == prev_focus_ && pressed_id_ != focus) {
            focus = 0;
        }
        if (!in_->left_down && active_ != 0) {
            active_ = 0;
            redraw_ = true;
        }
        if (consumed_) {
            redraw_ = true;
        }
        std::erase_if(anims_, [this](const auto &kv) {
            return kv.second.frame + 2 < frame_;
        });
        std::erase_if(springs_, [this](const auto &kv) {
            return kv.second.frame + 2 < frame_;
        });
        // Views of pages long gone need not be remembered.
        if (frame_ % 1024 == 0) {
            std::erase_if(scrolls_, [this](const auto &kv) {
                return now - kv.second.seen > 1800;
            });
            std::erase_if(edits_, [this](const auto &kv) {
                return kv.first != focus && kv.second.seen + 1024 < frame_;
            });
        }
    }

    Layer Ui::layer_at(float x, float y) const {
        Layer best = Layer::base;
        for (auto &[l, r] : prev_layer_rects_) {
            if (l > best && r.contains(x, y)) {
                best = l;
            }
        }
        return best;
    }

    void Ui::push_clip(Rect r, float feather_top, float feather_bottom) {
        clips_.push_back(intersect(r, clip()));
        p_->push_clip(r, feather_top, feather_bottom);
    }

    void Ui::pop_clip() {
        clips_.pop_back();
        p_->pop_clip();
    }

    bool Ui::hovering(Rect r) const {
        return !disabled && active_ == 0 && pointing(r);
    }

    bool Ui::pointing(Rect r) const {
        return in_->inside && layer_ == pointer_layer_ && intersect(r, clip()).contains(in_->x, in_->y);
    }

    Interaction Ui::interact(Id id, Rect r) {
        Interaction it;
        if (disabled) {
            return it;
        }
        Rect hit = intersect(r, clip());
        it.hovered = in_->inside && layer_ == pointer_layer_ && (active_ == 0 || active_ == id) && hit.contains(in_->x, in_->y);
        it.px = it.drag_x = in_->x, it.py = it.drag_y = in_->y;
        for (auto &a : in_->actions) {
            if (a.consumed) {
                continue;
            }
            bool over = hit.contains(a.x, a.y) && layer_at(a.x, a.y) == layer_;
            if (a.press) {
                if (!over || (a.button != BTN_LEFT && a.button != BTN_RIGHT)) {
                    continue;
                }
                a.consumed = consumed_ = true;
                it.mods = a.mods;
                it.px = a.x, it.py = a.y;
                if (a.button == BTN_LEFT) {
                    it.pressed = true;
                    it.double_clicked |= a.double_click;
                    active_ = pressed_id_ = id;
                } else if (a.button == BTN_RIGHT) {
                    it.right_clicked = true;
                }
            } else if (a.button == BTN_LEFT && active_ == id) {
                a.consumed = consumed_ = true;
                it.released = true;
                it.drag_x = a.x, it.drag_y = a.y;
                it.clicked |= over;
                active_ = 0;
            }
        }
        it.held = active_ == id && in_->left_down;
        return it;
    }

    bool Ui::context_click(Rect r, float *px, float *py) {
        if (disabled) {
            return false;
        }
        const Rect hit = intersect(r, clip());
        for (auto &a : in_->actions) {
            if (!a.consumed && a.press && a.button == BTN_RIGHT && hit.contains(a.x, a.y) && layer_at(a.x, a.y) == layer_) {
                a.consumed = consumed_ = true;
                if (px) {
                    *px = a.x;
                }
                if (py) {
                    *py = a.y;
                }
                return true;
            }
        }
        return false;
    }

    float Ui::animate(Id id, float target, float ms, Bezier curve, bool zero) {
        auto it = anims_.find(id);
        if (it == anims_.end()) {
            if (zero && (target == 0 || theme_->motion == 0)) {
                return target;
            }
            const float initial = zero ? 0.f : target;
            it = anims_.emplace(id, Anim{initial, initial, now, 0, curve, frame_}).first;
        }
        Anim &a = it->second;
        a.frame = frame_;
        float value = a.to;
        if (a.ms > 0) {
            const float t = static_cast<float>((now - a.start) * 1000 / a.ms);
            if (t < 1) {
                value = std::lerp(a.from, a.to, a.curve(t));
            } else {
                a.ms = 0;
            }
        }
        if (ms <= 0 || theme_->motion == 0) {
            value = target;
            a.to = target, a.ms = 0;
        } else if (target != a.to) {
            a = {value, target, now, ms * theme_->motion, curve, frame_};
        }
        if (value != target) {
            animating_ = true;
        } else if (zero && value == 0) {
            anims_.erase(it);
        }
        return value;
    }

    double Ui::follow(Id id, double initial, double target, float response_ms, float bounce, bool zero, bool tap) {
        const double response = static_cast<double>(response_ms) * theme_->motion / 1000;
        auto it = springs_.find(id);
        if (it == springs_.end()) {
            if (zero && ((target == 0 && !tap) || response <= 0)) {
                return target;
            }
            it = springs_.emplace(id, Following{{initial}, target, now, frame_}).first;
        }
        Following &s = it->second;
        s.motion.advance(s.target, now - s.time, response, bounce);
        s.target = target, s.time = now, s.frame = frame_;
        // A press and release can arrive in one frame. Give a short tap enough momentum to register,
        // without restarting a held button's return or depending on the monitor's refresh rate.
        if (tap && response > 0 && s.motion.value < 0.5) {
            s.motion.velocity = std::max(s.motion.velocity, (0.5 - s.motion.value) * 20 / response);
        }
        const double eps = std::max(0.005, std::abs(target) * 1e-9);
        if (response <= 0 || (std::abs(s.motion.value - target) < eps && std::abs(s.motion.velocity) < eps * 10)) {
            if (zero && target == 0) {
                springs_.erase(it);
                return 0;
            }
            s.motion = {target};
        } else {
            animating_ = true;
        }
        return s.motion.value;
    }

    float Ui::progress(double since, float ms, Bezier curve) {
        ms *= theme_->motion;
        if (ms <= 0) {
            return 1;
        }
        if (now < since) {
            wake(since);
            return 0;
        }
        const float t = static_cast<float>((now - since) * 1000 / ms);
        if (t >= 1) {
            return 1;
        }
        animating_ = true;
        return curve(t);
    }

    float Ui::overlay_progress(double opened, double closed, float enter_ms, float exit_ms) {
        if (closed < 0) {
            return progress(opened, enter_ms);
        }
        if (theme_->motion == 0) {
            return 0;
        }
        // Interrupted entrances must fade from the opacity at dismissal, without continuing to brighten.
        const float at_close = ease::emphasized(static_cast<float>((closed - opened) * 1000 / (enter_ms * theme_->motion)));
        return at_close * (1.f - progress(closed, exit_ms, ease::exit));
    }

    // Scrolling.

    constexpr float bar_hit = 10;

    static Rect thumb_rect(Rect view, float offset, float content, float max) {
        const float ratio = content > 0.f && view.h > 0.f ? view.h * view.h / content : view.h;
        float h = std::min(std::max(0.f, view.h), std::max(28.f, ratio));
        return {view.right() - bar_hit, view.y + (view.h - h) * (max > 0 ? offset / max : 0), bar_hit, h};
    }

    float Ui::begin_scroll(Id id, Rect view, float content) {
        Scroll &s = scrolls_[id];
        s.view = view, s.content = content, s.seen = now;
        scroll_stack_.push_back(id);
        const double max = max_offset(s);

        // A modal owns its scroll keys unless a text editor or popup is using them.
        if (modal_running_ && !disabled && !focus && !menu_open() && max > 0) {
            const size_t taken = std::erase_if(in_->keys, [&](const wl::KeyEvent &key) {
                if (key.mods) {
                    return false;
                }
                const float page = view.h * 0.9f;
                if (key.keysym == XKB_KEY_Page_Up || key.keysym == XKB_KEY_KP_Page_Up) {
                    scroll_to(id, s.target - page, true);
                } else if (key.keysym == XKB_KEY_Page_Down || key.keysym == XKB_KEY_KP_Page_Down) {
                    scroll_to(id, s.target + page, true);
                } else if (key.keysym == XKB_KEY_Home || key.keysym == XKB_KEY_KP_Home) {
                    scroll_to(id, 0, true);
                } else if (key.keysym == XKB_KEY_End || key.keysym == XKB_KEY_KP_End) {
                    scroll_to(id, max, true);
                } else {
                    return false;
                }
                return true;
            });
            consumed_ |= taken > 0;
        }
        bool input = in_->scroll_y != 0 || in_->scroll_stop;
        if (input && !wheel_taken_ && hovering(view)) {
            wheel_taken_ = consumed_ = true;
            const float dy = in_->scroll_y * scroll_speed_;
            if (in_->wheel) {
                if (s.smooth) {
                    // Time since the last frame belongs to the old target, including after a frame stall.
                    step_scroll(s);
                    if ((s.target - s.motion.value) * dy < 0) {
                        s.target = s.motion.value;
                    }
                } else {
                    s.target = s.motion.value, s.motion.velocity = 0, s.last_frame = now - 1 / 120.0;
                }
                s.target = std::clamp(s.target + dy, 0., max);
                s.smooth = true, s.coasting = false;
            } else if (dy != 0) {
                // Follow the fingers. A reversal starts a fresh velocity estimate instead of flinging the old way.
                const double dt = now - s.last_input;
                const double v = dy / std::clamp(dt, 1 / 240.0, 1 / 30.0);
                s.motion.velocity = !s.smooth && !s.coasting && dt < 0.1 && v * s.motion.velocity > 0 ? std::lerp(s.motion.velocity, v, 1 - std::exp(-dt / 0.018)) : v;
                s.motion.value = s.target = std::clamp(s.motion.value + dy, 0., max);
                s.smooth = s.coasting = false;
                s.last_input = now;
            }
            if (in_->scroll_stop && !in_->wheel && !s.smooth) {
                s.coasting = now - s.last_input < 0.1 && std::abs(s.motion.velocity) > 60;
                s.last_frame = now;
            }
            s.last_move = now;
        }
        step_scroll(s);

        if (content > view.h) {
            Id bar = sub_id(id, 0x5c);
            Interaction it = interact(bar, {view.right() - bar_hit, view.y, bar_hit, view.h});
            if (it.pressed) {
                Rect thumb = thumb_rect(view, s.motion.value, content, max);
                s.grab = thumb.contains(it.px, it.py) ? it.py - thumb.y : thumb.h / 2;
            }
            if ((it.pressed || it.held || it.released) && s.grab >= 0) {
                float travel = std::max(0.f, view.h - thumb_rect(view, 0, content, max).h);
                float y = std::clamp(it.drag_y - s.grab - view.y, 0.f, travel);
                s.motion.value = s.target = travel > 0 ? y / travel * max : 0;
                s.motion.velocity = 0;
                s.smooth = s.coasting = false;
                s.last_move = now;
            }
            if (!it.held) {
                s.grab = -1;
            }
        }
        const double fade = modal_running_ ? 14 : 0;
        push_clip(view, std::min(fade, s.motion.value), std::min(fade, max - s.motion.value));
        return s.motion.value;
    }

    void Ui::step_scroll(Scroll &s) {
        const double max = max_offset(s);
        const double dt = now - std::exchange(s.last_frame, now);
        auto &[offset, velocity] = s.motion;
        s.target = std::clamp(s.target, 0., max);
        if (s.smooth) {
            s.motion.advance(s.target, dt, 0.15 * theme_->motion);
            if (std::abs(s.target - offset) < 0.25 && std::abs(velocity) < 5) {
                s.motion = {s.target};
                s.smooth = false;
            }
            s.last_move = now;
        } else if (s.coasting && theme_->motion > 0) {
            const double decay = std::exp(-dt / 0.35);
            offset += velocity * 0.35 * (1 - decay);
            velocity *= decay;
            s.coasting = offset > 0 && offset < max && std::abs(velocity) > 15;
            s.last_move = now;
        } else {
            s.coasting = false;
        }
        offset = std::clamp(offset, 0., max);
        if ((offset <= 0 && velocity < 0) || (offset >= max && velocity > 0)) {
            velocity = 0;
        }
        animating_ |= s.smooth || s.coasting;
    }

    void Ui::end_scroll() {
        pop_clip();
        Id id = scroll_stack_.back();
        scroll_stack_.pop_back();
        Scroll &s = scrolls_[id];
        if (s.content <= s.view.h) {
            return;
        }
        const Theme &t = *theme_;
        Rect track{s.view.right() - bar_hit, s.view.y, bar_hit, s.view.h};
        bool dragging = is_active(sub_id(id, 0x5c));
        bool hot = hovering(track) || dragging;
        bool recent = now - s.last_move < 1.0;
        if (recent && !modal_running_) {
            wake(s.last_move + 1.0);
        }
        const float shown = modal_running_ ? 1.f : anim_zero(sub_id(id, 0x5d), hot || recent ? 1 : 0, hot || recent ? 100 : 400);
        if (shown <= 0.01f) {
            return;
        }
        float wide = anim_zero(sub_id(id, 0x5e), hot ? 1 : 0, 120);
        float w = 4 + 3 * wide;
        Rect thumb = thumb_rect(s.view, s.motion.value, s.content, max_offset(s));
        p_->rect({thumb.right() - w - 2, thumb.y + 2, w, thumb.h - 4}, t.text.with_alpha((0.25f + 0.2f * wide) * shown), w / 2);
    }

    void Ui::scroll_to(Id id, float offset, bool smooth) {
        Scroll &s = scrolls_[id];
        s.seen = now;
        const bool laid_out = s.content > 0.f || s.view.h > 0.f;
        s.target = laid_out ? std::clamp(offset, 0.f, max_offset(s)) : std::max(0.f, offset);
        const bool glide = smooth && theme_->motion > 0;
        if (!glide) {
            s.motion = {s.target};
        } else if (!s.smooth) {
            s.motion.velocity = 0;
            s.last_frame = now;
        }
        s.smooth = glide, s.coasting = false;
        redraw_ = true;
    }

    std::optional<float> Ui::drag_y() const {
        if (disabled || !active_ || modal_open() || menu_open()) {
            return {};
        }
        for (const auto &a : in_->actions) {
            if (a.button == BTN_LEFT && !a.press && !a.consumed) {
                return a.y;
            }
        }
        return in_->left_down ? std::optional{in_->y} : std::nullopt;
    }

    float Ui::drag_scroll(Id id, float y, float top, float bottom, float dt) {
        Scroll &s = scrolls_[id];
        s.smooth = s.coasting = false;
        s.motion.velocity = 0;
        if (in_->left_down) {
            cursor = wl::Cursor::grabbing;
            constexpr float edge = 44;
            const float k = std::clamp((std::max(top - y, y - bottom) + edge) / edge, 0.f, 1.f);
            if (k > 0) {
                const double delta = (160 + 560 * k * k) * dt * (y < (top + bottom) / 2 ? -1 : 1);
                const double next = std::clamp(s.motion.value + delta, 0., static_cast<double>(max_offset(s)));
                if (next != s.motion.value) {
                    s.motion.value = s.target = next;
                    s.last_move = now;
                    keep_animating();
                }
            }
        }
        return s.motion.value;
    }

    // Menu, modal and toasts.

    void Ui::open_menu(float x, float y, std::vector<MenuItem> items) {
        menu_ = std::move(items);
        menu_x_ = x, menu_y_ = y, menu_time_ = now, menu_closed_ = -1;
        menu_sel_ = -1;
        menu_has_ptr_ = menu_scroll_to_sel_ = menu_activate_ = false;
        menu_rect_ = {};
        scroll_to(hash_id(ids_.front(), "menu-scroll"), 0, false);
        redraw_ = true;
    }

    void Ui::close_menu() {
        if (!menu_.empty() && menu_closed_ < 0) {
            menu_closed_ = now;
            menu_sel_ = -1;
            menu_scroll_to_sel_ = menu_activate_ = false;
            std::erase_if(prev_layer_rects_, [](auto &lr) {
                return lr.first == Layer::popup;
            });
            redraw_ = true;
        }
    }

    void Ui::draw_menu() {
        if (menu_.empty()) {
            return;
        }
        const float shown = overlay_progress(menu_time_, menu_closed_, pace::steady, 120);
        if (menu_closed_ >= 0 && shown <= 0) {
            menu_.clear();
            menu_closed_ = -1;
            redraw_ = true;
            return;
        }
        const Theme &t = *theme_;
        const TextStyle st = t.style(type::label, t.text);
        constexpr float item_h = 34, sep_h = 9, pad = 6;
        auto is_sep = [](const MenuItem &m) {
            return m.label.empty() && !m.action;
        };
        const bool has_icons = std::ranges::any_of(menu_, [](const MenuItem &m) {
            return !m.icon.empty();
        });
        const float text_x = has_icons ? 36.f : 12.f;
        float w = 0, h = pad * 2;
        for (auto &m : menu_) {
            w = std::max(w, p_->measure(m.label, st) + (m.submenu || m.checked ? 18.f : 0.f));
            h += is_sep(m) ? sep_h : item_h;
        }
        const float max_h = std::max(item_h + pad * 2, height - 8.f);
        const bool scrollable = h > max_h;
        const float box_h = std::min(h, max_h);
        w = std::clamp(w + (has_icons ? 64.f : 40.f) + (scrollable ? 8.f : 0.f), has_icons ? 176.f : 136.f, 320.f);
        float x = std::clamp(menu_x_, 4.f, std::max(4.f, width - w - 4));
        float y = menu_y_ + box_h > height - 4 ? std::max(4.f, menu_y_ - box_h) : menu_y_;
        y = std::clamp(y, 4.f, std::max(4.f, height - box_h - 4));
        Rect r{x, y, w, box_h};
        const bool open = menu_closed_ < 0;
        layer_ = Layer::popup;
        if (open) {
            menu_rect_ = r;
            if (!menu_has_ptr_) {
                menu_has_ptr_ = true;
                menu_last_px_ = in_->x, menu_last_py_ = in_->y;
            }
            layer_rects_.push_back({Layer::popup, r});
        }

        p_->set_alpha(shown);
        r.y += (menu_y_ > y ? 6 : -6) * (1 - shown);
        p_->shadow({r.x, r.y + 6, r.w, r.h}, t.radius + 2, 24, t.shadow.with_alpha(0.8f));
        p_->shadow({r.x, r.y + 1.5f, r.w, r.h}, t.radius + 2, 4, t.shadow.with_alpha(0.42f));
        p_->rect(r, t.elevated, t.radius + 2, t.surface_edge(1.3f), 1);
        const Rect view{r.x, r.y + pad, r.w, std::max(0.f, r.h - pad * 2)};
        std::move_only_function<void()> chosen;
        {
            Enabled live(*this, open, 1.f);
            const Id scroll_id = hash_id(ids_.front(), "menu-scroll");
            float off = scrollable ? begin_scroll(scroll_id, view, h - pad * 2) : 0.f;
            if (scrollable && open && std::exchange(menu_scroll_to_sel_, false) && menu_sel_ >= 0 && menu_sel_ < static_cast<int>(menu_.size())) {
                float sel_top = 0.f;
                for (int k = 0; k < menu_sel_; ++k) {
                    sel_top += is_sep(menu_[static_cast<size_t>(k)]) ? sep_h : item_h;
                }
                if (sel_top < off) {
                    scroll_to(scroll_id, sel_top, false);
                    off = sel_top;
                } else if (sel_top + item_h > off + view.h) {
                    const float target = std::max(0.f, sel_top + item_h - view.h);
                    scroll_to(scroll_id, target, false);
                    off = target;
                }
            } else if (!scrollable) {
                menu_scroll_to_sel_ = false;
            }
            const float right_inset = pad + (scrollable ? 6.f : 0.f);
            float iy = view.y - off;
            for (size_t i = 0; i < menu_.size(); ++i) {
                auto &m = menu_[i];
                if (is_sep(m)) {
                    p_->rect({r.x + 10, iy + 4, r.w - 20 - (scrollable ? 6.f : 0.f), 1}, t.line());
                    iy += sep_h;
                    continue;
                }
                Rect row{r.x + pad, iy, r.w - pad - right_inset, item_h};
                const Id item = id(0x6d656e75ull + i);
                auto it = interact(item, row);
                if (it.hovered) {
                    cursor = wl::Cursor::pointer;
                }
                const bool kb_sel = open && static_cast<int>(i) == menu_sel_;
                const float hot = menu_sel_ < 0 ? anim_zero(item, it.hovered ? 1.f : 0.f, pace::snap) : 0.f;
                if (kb_sel || hot > 0) {
                    p_->rect(row, (m.danger ? t.danger.with_alpha(0.12f) : t.fill(1.35f)).with_alpha(kb_sel ? 1.f : hot), t.radius_s());
                }
                Color fg = m.danger ? t.danger : t.text;
                if (!m.icon.empty()) {
                    p_->icon(m.icon, {row.x + 10, row.y + (row.h - 16) / 2, 16, 16}, m.danger ? t.danger : t.text_dim);
                }
                const float trail = m.submenu || m.checked ? 26.f : 12.f;
                p_->text_in({row.x + text_x, row.y, std::max(0.f, row.w - text_x - trail), row.h}, m.label, {.size = st.size, .color = fg});
                if (m.submenu) {
                    p_->icon("chevron-right", {row.right() - 22, row.y + (row.h - 14) / 2, 14, 14}, t.faint());
                } else if (m.checked) {
                    p_->icon("check", {row.right() - 24, row.y + (row.h - 16) / 2, 16, 16}, t.accent);
                }
                if (it.clicked) {
                    chosen = std::move(m.action);
                }
                iy += item_h;
            }
            if (scrollable) {
                end_scroll();
            }
            if (open) {
                interact(id("menu"), r);
            }
        }
        if (std::exchange(menu_activate_, false) && open && !chosen && menu_sel_ >= 0 && menu_sel_ < static_cast<int>(menu_.size())) {
            chosen = std::move(menu_[static_cast<size_t>(menu_sel_)].action);
        }
        p_->set_alpha(1);
        layer_ = Layer::base;
        if (chosen) {
            close_menu();
            chosen();
            redraw_ = true;
        }
    }

    void Ui::open_modal(float w, float h, std::move_only_function<void(Ui &, Rect)> body, bool bare) {
        if (auto cb = std::exchange(modal_on_close_, nullptr)) {
            cb();
        }
        modal_ = std::move(body);
        modal_bare_ = bare;
        modal_w_ = w, modal_h_ = h, modal_time_ = now;
        modal_closed_ = -1;
        focus = prev_focus_ = 0;
        redraw_ = true;
    }

    void Ui::draw_modal() {
        if (!modal_) {
            return;
        }
        const Theme &t = *theme_;
        Rect all{0, 0, width, height};
        const float shown = overlay_progress(modal_time_, modal_closed_, 280, 160);
        if (modal_closed_ >= 0 && shown <= 0) {
            modal_ = nullptr;
            modal_closed_ = -1;
            redraw_ = true;
            return;
        }
        layer_ = Layer::modal;
        layer_rects_.push_back({Layer::modal, all});
        p_->set_alpha(shown);
        p_->rect(all, {0, 0, 0, t.dark ? 0.56f : 0.32f}, window_radius);
        const float max_w = std::max(280.f, width - 32.f), max_h = std::max(180.f, height - 32.f);
        const float pw = std::min(spring(id("modal-w"), std::min(modal_w_, max_w), 300), max_w);
        const float ph = std::min(spring(id("modal-h"), std::min(modal_h_, max_h), 300), max_h);
        Rect panel = center(all, pw, ph);
        panel = panel.inset((1 - shown) * 8);
        panel.y += (1 - shown) * 10;
        auto body = std::move(modal_); // the body may replace the modal while it runs
        modal_running_ = true;
        {
            Enabled live(*this, modal_closed_ < 0, 1.f);
            if (modal_bare_) {
                body(*this, panel);
            } else {
                const Rect inner = panel.inset(28, 24);
                p_->shadow({panel.x, panel.y + 12, panel.w, panel.h}, t.radius_l() + 4, 56, t.shadow);
                p_->shadow({panel.x, panel.y + 2, panel.w, panel.h}, t.radius_l() + 4, 4, t.shadow.with_alpha(0.45f));
                p_->rect(panel, t.elevated, t.radius_l() + 4, t.surface_edge(1.3f), 1);
                if (icon_button(id("modal-close"), {inner.right() - 30, inner.y, 30, 30}, "x", 16, false, tr("Close"))) {
                    close_modal();
                }
                body(*this, inner);
            }
        }
        modal_running_ = false;
        if (!modal_) {
            modal_ = std::move(body);
        }
        if (modal_closed_ < 0) {
            interact(id("modal-panel"), panel);
            if (interact(id("modal-backdrop"), all).clicked) {
                close_modal();
            }
        }
        p_->set_alpha(1);
        layer_ = Layer::base;
    }

    void Ui::confirm(std::string title, std::string detail, std::string action, std::string icon, std::move_only_function<void()> on_confirm) {
        open_modal(400, 220,
                   [title = std::move(title), detail = std::move(detail), action = std::move(action), icon = std::move(icon), on_confirm = std::move(on_confirm),
                    lines = std::vector<std::string_view>{}, focused_btn = 1, focus_visible = false](Ui &u, Rect r) mutable {
                       const Theme &t = u.theme();
                       if (u.had_press_) {
                           focus_visible = false;
                       }
                       bool activate = false;
                       if (u.modal_open() && !u.menu_open()) {
                           auto &keys = u.input().keys;
                           for (auto k = keys.begin(); k != keys.end();) {
                               if (k->mods & (wl::mod_ctrl | wl::mod_alt | wl::mod_super)) {
                                   ++k;
                                   continue;
                               }
                               const bool tab = k->keysym == XKB_KEY_Tab || k->keysym == XKB_KEY_ISO_Left_Tab || k->keysym == XKB_KEY_KP_Tab;
                               const bool left = k->keysym == XKB_KEY_Left || k->keysym == XKB_KEY_KP_Left;
                               const bool right = k->keysym == XKB_KEY_Right || k->keysym == XKB_KEY_KP_Right;
                               const bool enter = k->keysym == XKB_KEY_Return || k->keysym == XKB_KEY_KP_Enter;
                               if (!tab && !left && !right && !enter) {
                                   ++k;
                                   continue;
                               }
                               const bool shift = (k->mods & wl::mod_shift) != 0 || k->keysym == XKB_KEY_ISO_Left_Tab;
                               k = keys.erase(k);
                               u.consumed_ = true;
                               if (enter) {
                                   activate = true;
                                   break;
                               }
                               if (!focus_visible) {
                                   focused_btn = (right || (tab && shift)) ? 1 : 0;
                                   focus_visible = true;
                               } else {
                                   focused_btn = 1 - focused_btn;
                               }
                           }
                       }
                       u.label({r.x, r.y, r.w - 40, 30}, title, t.style(type::title, t.text, text::semibold));
                       const TextStyle body = t.style(type::label, t.text_dim);
                       lines.clear();
                       for (auto part : std::views::split(std::string_view(detail), '\n')) {
                           u.painter().wrap_into(lines, {part.begin(), part.end()}, body.size, r.w, 0, true);
                           if (lines.size() >= 3) {
                               break;
                           }
                       }
                       const size_t shown = std::min<size_t>(lines.size(), 3);
                       for (size_t i = 0; i < shown; ++i) {
                           u.label({r.x, r.y + 44 + static_cast<float>(i) * 22, r.w, 22}, lines[i], body);
                       }
                       u.resize_modal(400, 48 + 44 + static_cast<float>(std::max<size_t>(shown, 1)) * 22 + 28 + control::large);
                       const float ok_w = std::max(96.f, u.button_width(action, !icon.empty())), cancel_w = std::max(84.f, u.button_width(tr("Cancel")));
                       const Rect ok{r.right() - ok_w, r.bottom() - control::large, ok_w, control::large};
                       const Rect cancel{ok.x - cancel_w - 8, ok.y, cancel_w, ok.h};
                       const bool cancel_clicked = u.button(u.id("confirm-cancel"), cancel, tr("Cancel"), ButtonKind::ghost);
                       const bool ok_clicked = u.button(u.id("confirm-ok"), ok, action, ButtonKind::danger, icon);
                       if (focus_visible) {
                           const Rect target = focused_btn == 0 ? cancel : ok;
                           u.painter().rect(target.inset(-3.f), {}, t.round(target.h) + 3.f, (focused_btn == 1 ? t.danger : t.accent).with_alpha(0.85f), 1.5f);
                       }
                       if (cancel_clicked || (activate && focused_btn == 0)) {
                           u.close_modal();
                       } else if (ok_clicked || (activate && focused_btn == 1)) {
                           u.close_modal();
                           if (auto fn = std::exchange(on_confirm, nullptr)) {
                               fn();
                           }
                       }
                   });
    }

    void Ui::toast(std::string text, std::string icon, bool error, std::string action_label, std::move_only_function<void()> on_action, std::string key) {
        auto it = std::ranges::find_if(toasts_, [&](const Toast &ts) {
            if (ts.dismissing) {
                return false;
            }
            if (!key.empty()) {
                return ts.key == key;
            }
            return ts.key.empty() && ts.text == text && ts.icon == icon && ts.error == error && ts.action_label.empty() && action_label.empty();
        });
        if (it != toasts_.end()) {
            it->text = std::move(text);
            it->icon = std::move(icon);
            it->error = error;
            it->action_label = std::move(action_label);
            it->on_action = std::move(on_action);
            it->reset_timer = true;
        } else {
            toasts_.push_back({++toast_serial_, std::move(key), std::move(text), std::move(icon), error, std::move(action_label), std::move(on_action)});
            if (toasts_.size() > 3) {
                toasts_.erase(toasts_.begin());
            }
        }
        redraw_ = true;
    }

    void Ui::draw_toasts() {
        std::erase_if(toasts_, [this](const Toast &t) {
            return t.start >= 0 && now >= t.until;
        });
        const Theme &t = *theme_;
        const TextStyle st = t.style(type::label, t.text);
        float y = height - toast_bottom;
        std::move_only_function<void()> chosen_action;
        uint64_t dismissed_serial = 0;
        const double fade = 0.22 * t.motion;
        for (auto it = toasts_.rbegin(); it != toasts_.rend(); ++it) {
            Toast &ts = *it;
            const bool has_action = !ts.action_label.empty() && (bool(ts.on_action) || ts.dismissing);
            const double dur = ts.error ? 6 : has_action ? 5 : 3;
            if (ts.start < 0) {
                ts.start = now;
                ts.until = now + dur;
                ts.reset_timer = false;
            } else if (ts.reset_timer) {
                ts.until = now + dur;
                ts.reset_timer = false;
            }
            float in = progress(ts.start, 320);
            float out = 1;
            if (now < ts.until - fade) {
                wake(ts.until - fade);
            } else {
                out = 1 - progress(ts.until - fade, 220, ease::exit);
            }
            const float action_w = has_action ? std::max(52.f, button_width(ts.action_label)) : 0.f;
            const float extra = has_action ? action_w + 4.f : 0.f;
            const float max_tw = std::max(80.f, width - 160 - extra);
            const float tw = std::min(p_->measure(ts.text, st), max_tw);
            const float target_w = tw + 56 + extra;
            const float total_w = spring(sub_id(id("toast-w"), ts.serial), target_w, 180.f);
            Rect r{(width - total_w) / 2, y - 40 + (1 - in) * 16, total_w, 40};
            p_->set_alpha(in * out);
            p_->shadow({r.x, r.y + 6, r.w, r.h}, t.round(r.h), 24, t.shadow.with_alpha(0.8f));
            p_->shadow({r.x, r.y + 1.5f, r.w, r.h}, t.round(r.h), 4, t.shadow.with_alpha(0.42f));
            p_->rect(r, t.elevated, t.round(r.h), t.surface_edge(1.3f), 1);
            p_->icon(ts.icon, {r.x + 16, r.y + 12, 16, 16}, ts.error ? t.danger : t.accent);
            const float text_w = std::max(0.f, total_w - 56 - extra);
            p_->text_in({r.x + 40, r.y, text_w + 1, r.h}, ts.text, st);
            if (has_action) {
                layer_ = Layer::toast;
                if (!ts.dismissing) {
                    layer_rects_.push_back({Layer::toast, r});
                }
                const Rect btn{r.right() - action_w - 6, r.y + 6, action_w, 28};
                {
                    Enabled live(*this, !ts.dismissing, 1.f);
                    if (button(sub_id(id("toast-action"), ts.serial), btn, ts.action_label, ButtonKind::tonal)) {
                        chosen_action = std::move(ts.on_action);
                        dismissed_serial = ts.serial;
                    }
                    if (!ts.dismissing) {
                        interact(sub_id(id("toast-box"), ts.serial), r);
                    }
                }
                layer_ = Layer::base;
            }
            y -= 48 * in * out;
        }
        p_->set_alpha(1);
        if (dismissed_serial) {
            for (auto &ts : toasts_) {
                if (ts.serial == dismissed_serial) {
                    ts.dismissing = true;
                    ts.until = std::min(ts.until, now + fade);
                    break;
                }
            }
            redraw_ = true;
        }
        if (chosen_action) {
            chosen_action();
            redraw_ = true;
        }
    }

    void Ui::tooltip(Id id, Rect anchor, std::string_view text, bool immediate) {
        if (text.empty() || menu_open()) {
            return;
        }
        tip_asked_ = true;
        if (tip_.id != id) {
            tip_ = {id, anchor, std::string(text), immediate ? now - 10.0 : now};
        } else {
            tip_.anchor = anchor;
            if (tip_.text != text) {
                tip_.text.assign(text);
            }
            if (immediate) {
                tip_.since = now - 10.0;
            }
        }
    }

    void Ui::overflow_tip(Id id, Rect cell, std::string_view text, const TextStyle &style) {
        if (hovering(cell) && !in_->left_down && p_->measure(text, style) > cell.w) {
            tooltip(id, cell, text);
        }
    }

    void Ui::draw_tip() {
        if (!tip_asked_) {
            tip_ = {};
        }
        // Moving along a row of buttons, the next tip comes at once.
        const double wait = now - tip_seen_ < 0.4 ? 0.05 : 0.6;
        const bool due = tip_.id && now - tip_.since >= wait;
        if (tip_.id && !due && std::isfinite(tip_.since)) {
            wake(tip_.since + wait);
        }
        if (due) {
            if (tip_shown_.id != tip_.id) {
                tip_shown_ = tip_;
            } else {
                tip_shown_.anchor = tip_.anchor;
                if (tip_shown_.text != tip_.text) {
                    tip_shown_.text = tip_.text;
                }
            }
        }
        const float shown = anim_zero(id("tooltip"), due ? 1 : 0, due ? 140 : 100);
        if (shown <= 0 || !tip_shown_.id) {
            tip_shown_ = {};
            tip_was_shown_ = false;
            return;
        }
        tip_seen_ = now;
        const Theme &t = *theme_;
        const TextStyle st = t.style(type::caption, t.text);
        const float max_w = std::clamp(width - 16.f, 28.f, 440.f);
        const float line_h = std::ceil(st.size * 1.45f);
        const float target_w = std::min(max_w, std::ceil(p_->measure(tip_shown_.text, st)) + 20);
        p_->wrap_lines_into(tip_lines_, tip_shown_.text, st.size, target_w - 20, st.features);
        const size_t lines = std::min(tip_lines_.size(), 4uz);
        const float h = std::max(28.f, line_h * static_cast<float>(lines) + 10.f);
        const Rect &a = tip_shown_.anchor;
        const bool below = a.bottom() + 8 + h <= height - 8;
        const float target_x = std::clamp(a.x + (a.w - target_w) / 2, 8.f, std::max(8.f, width - 8 - target_w));
        const float target_y = below ? a.bottom() + 8 : a.y - 8 - h;
        const float glide_ms = tip_was_shown_ ? 140.f : 0.f;
        const float w = std::min(spring(id("tip-w"), target_w, glide_ms), max_w);
        const float x = std::clamp(spring(id("tip-x"), target_x, glide_ms), 8.f, std::max(8.f, width - 8 - w));
        const float y = spring(id("tip-y"), target_y, glide_ms) + (below ? -4.f : 4.f) * (1 - shown);
        tip_was_shown_ = true;
        const Rect r{std::round(x), std::clamp(std::round(y), 8.f, std::max(8.f, height - 8.f - h)), std::round(w), h};
        p_->set_alpha(shown);
        p_->shadow({r.x, r.y + 3, r.w, r.h}, t.radius_s(), 12, t.shadow.with_alpha(0.6f));
        p_->shadow({r.x, r.y + 1, r.w, r.h}, t.radius_s(), 4, t.shadow.with_alpha(0.35f));
        Color paper = t.elevated;
        paper.a = 1;
        p_->rect(r, paper, t.radius_s(), t.surface_edge(1.3f), 1);
        for (size_t i = 0; i < lines; ++i) {
            const float top = r.y + (h - line_h * static_cast<float>(lines)) * 0.5f + line_h * static_cast<float>(i);
            label({r.x + 10, top, r.w - 20, line_h}, tip_lines_[i], st, Align::center);
        }
        p_->set_alpha(1);
    }

} // namespace lyren::ui
