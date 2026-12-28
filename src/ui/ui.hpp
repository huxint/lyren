#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <flat_map>
#include <functional>
#include <inplace_vector>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ui/motion.hpp"
#include "ui/painter.hpp"
#include "ui/text_edit.hpp"
#include "ui/theme.hpp"
#include "wl/input.hpp"

namespace lyren::ui {

    using Id = uint64_t;

    // Id of a part of a widget (its hover animation, its scrollbar, ...).
    inline Id sub_id(Id id, uint64_t part) {
        uint64_t z = id ^ (part * 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }

    // Layout by cutting rectangles: each cut removes a strip from r and returns it.
    inline Rect cut_left(Rect &r, float w) {
        Rect s{r.x, r.y, std::min(w, r.w), r.h};
        r.x += s.w, r.w -= s.w;
        return s;
    }
    inline Rect cut_right(Rect &r, float w) {
        Rect s{r.right() - std::min(w, r.w), r.y, std::min(w, r.w), r.h};
        r.w -= s.w;
        return s;
    }
    inline Rect cut_top(Rect &r, float h) {
        Rect s{r.x, r.y, r.w, std::min(h, r.h)};
        r.y += s.h, r.h -= s.h;
        return s;
    }
    inline Rect cut_bottom(Rect &r, float h) {
        Rect s{r.x, r.bottom() - std::min(h, r.h), r.w, std::min(h, r.h)};
        r.h -= s.h;
        return s;
    }
    inline Rect center(Rect outer, float w, float h) {
        return {outer.x + (outer.w - w) / 2, outer.y + (outer.h - h) / 2, w, h};
    }
    inline Rect intersect(Rect a, Rect b) {
        float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y), x1 = std::min(a.right(), b.right()), y1 = std::min(a.bottom(), b.bottom());
        return {x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
    }

    struct PointerAction {
        float x, y;
        uint32_t button;
        bool press;
        bool double_click = false;
        bool consumed = false;
        uint32_t mods = 0;
    };

    // Everything that happened since the previous frame, in window geometry coordinates.
    struct FrameInput {
        float x = -1, y = -1;
        bool inside = false; // pointer over the window geometry
        bool left_down = false;
        uint32_t mods = 0;
        std::vector<PointerAction> actions;
        float scroll_x = 0, scroll_y = 0;
        bool wheel = false, scroll_stop = false;
        std::vector<wl::KeyEvent> keys;
        // Input method: the latest preedit replaces the previous one; commits accumulate.
        std::optional<std::string> preedit;
        int preedit_cursor = -1;
        std::string commit;
        uint32_t delete_before = 0, delete_after = 0;
        std::optional<std::string> paste;

        // Keeps pointer state, drops the events.
        void consumed() {
            actions.clear();
            scroll_x = scroll_y = 0;
            wheel = scroll_stop = false;
            keys.clear();
            preedit.reset();
            commit.clear();
            delete_before = delete_after = 0;
            paste.reset();
        }
    };

    // Popups sit above the modal so a menu can open inside it; interactive toasts sit above popups.
    enum class Layer : uint8_t {
        base,
        modal,
        popup,
        toast
    };
    enum class ButtonKind : uint8_t {
        primary,
        secondary,
        ghost,
        tonal, // the accent as a tint: the main action where there are many of it, as in a list
        danger // primary, for what cannot be undone
    };

    struct Interaction {
        bool hovered = false;
        bool pressed = false;  // left press landed on it this frame
        bool held = false;     // left button still down after pressing it
        bool released = false; // released after pressing it, even outside its bounds
        bool clicked = false;  // released over it
        bool double_clicked = false;
        bool right_clicked = false;
        float px = 0, py = 0;         // press position, or the pointer when there was no press
        float drag_x = 0, drag_y = 0; // ends at the actual release, even if the pointer has moved on
        uint32_t mods = 0;            // modifiers when the press happened
    };

    // How a pressable surface responds: hot eases in under the pointer; down follows a press held over it on a
    // slightly underdamped spring, so the surface settles back with a small rebound when it is let go.
    struct Feel {
        float hot, down;
    };

    struct MenuItem {
        std::string icon;
        std::string label;
        std::move_only_function<void()> action; // empty label, action, and children = separator
        bool danger = false;
        bool checked = false;           // a trailing check marks the current choice, so the icon keeps saying what the item is
        std::vector<MenuItem> children; // non-empty => cascading submenu (opens beside parent on hover/click/Right)
        std::string detail;             // optional right-aligned tabular spec (e.g. "24-bit / 192 kHz")
    };

    // Immediate-mode UI: widgets are functions called every frame; per-widget state lives in maps keyed by Id.
    class Ui {
    public:
        Painter &painter() {
            return *p_;
        }
        const Theme &theme() const {
            return *theme_;
        }
        // Widgets drawn until it is set back use t (the stage lit by the cover); returns the theme to restore.
        const Theme &use_theme(const Theme &t) {
            const Theme &old = *theme_;
            theme_ = &t;
            return old;
        }
        double now = 0;
        float width = 0, height = 0;
        float toast_bottom = 24; // distance of the toast stack from the bottom edge
        float window_radius = 0; // corner radius of the window, for the modal backdrop

        void begin(Painter &painter, const Theme &theme, float w, float h, double now_s, FrameInput &input);
        // Draws the modal, popups and toasts and finishes the frame.
        void end();
        // After end(): another frame right away (input changed state), a frame paced by max_fps (animation), and
        // the time a frame is due anyway (caret blink, toast expiry).
        bool needs_redraw() const {
            return redraw_;
        }
        bool animating() const {
            return animating_;
        }
        double wake_at() const {
            return wake_;
        }

        Id id(std::string_view s) const;
        Id id(uint64_t n) const;
        void push_id(Id i) {
            ids_.push_back(i);
        }
        void pop_id() {
            ids_.pop_back();
        }

        void push_clip(Rect r, float feather_top = 0.f, float feather_bottom = 0.f);
        void pop_clip();
        Rect clip() const {
            return clips_.back();
        }

        // Hover and clicks for r. A press goes to the first widget that asks for it, so a nested child must call
        // interact before its parent; parents can draw their hover state with hovering() first.
        Interaction interact(Id id, Rect r);
        bool hovering(Rect r) const;
        // The pointer is over r, even while a widget is held: for a surface that has to stay put while its buttons are
        // pressed.
        bool pointing(Rect r) const;
        bool is_active(Id id) const {
            return active_ == id;
        }
        // A right press on r, taken ahead of the widget drawn there: for a menu on something a click also works. Call it
        // before that widget.
        bool context_click(Rect r, float *px = nullptr, float *py = nullptr);
        // Claims wheel input over r ahead of any enclosing scroll container and returns consumed scroll_y when hovered.
        float take_wheel(Rect r);
        FrameInput &input() {
            return *in_;
        }

        Id focus = 0;          // keyboard focus
        bool disabled = false; // while set, widgets ignore the pointer; the caller draws them dimmed

        // Eased value that follows target over ms (scaled by theme motion). The first call returns target.
        float anim(Id id, float target, float ms = 160, Bezier curve = ease::standard) {
            return animate(id, target, ms, curve, false);
        }
        // Zero-rest eased value (hover, press): avoids storing resting widgets and animates from 0 when activated.
        float anim_zero(Id id, float target, float ms = 160, Bezier curve = ease::standard) {
            return animate(id, target, ms, curve, true);
        }
        // Position and velocity stay continuous when retargeted. response_ms reaches 99% of a step; bounce (0..1)
        // overshoots a little.
        double spring_d(Id id, double target, float response_ms = 280, float bounce = 0) {
            return follow(id, target, target, response_ms, bounce);
        }
        float spring(Id id, float target, float response_ms = 280, float bounce = 0) {
            return static_cast<float>(spring_d(id, static_cast<double>(target), response_ms, bounce));
        }
        // Seeds the spring at initial on first encounter, then springs towards target.
        float spring_from(Id id, float initial, float target, float response_ms = 280, float bounce = 0) {
            return static_cast<float>(follow(id, initial, target, response_ms, bounce));
        }
        // Zero-rest spring: avoids storing resting widgets and springs from 0 when activated.
        float spring_zero(Id id, float target, float response_ms = 280, float bounce = 0) {
            return static_cast<float>(follow(id, 0, target, response_ms, bounce, true));
        }
        // A spring's value as of its last call, or fallback before the first.
        double spring_value_d(Id id, double fallback) const {
            auto it = springs_.find(id);
            return it == springs_.end() ? fallback : it->second.motion.value;
        }
        float spring_value(Id id, float fallback) const {
            return static_cast<float>(spring_value_d(id, static_cast<double>(fallback)));
        }
        // Hover and press for a widget that interact() just returned it for.
        Feel feel(Id id, const Interaction &it, float hover_ms = 150) {
            return {anim_zero(id, it.hovered ? 1 : 0, hover_ms), static_cast<float>(follow(sub_id(id, 0xd0), 0, it.held && it.hovered ? 1 : 0, 200, 0.28f, true, it.clicked))};
        }
        // Eased 0..1 for a transition that started at the given time.
        float progress(double since, float ms, Bezier curve = ease::emphasized);
        // Eased 0..1 for an overlay that may be dismissed mid-entrance without jumping in opacity.
        float overlay_progress(double opened, double closed, float enter_ms, float exit_ms);
        // Draws the shared elevated popup card surface (soft layered shadow + elevated fill + hairline edge).
        void popup_panel(Rect r);
        // The arrival of the i-th of several things that appeared at `since`, each setting off a little after the one
        // before it; the same 0..1 serves as their opacity and as how far they have risen into place.
        float cascade(double since, int i, float ms = pace::arrive) {
            return progress(since + 0.018 * std::min(i, 10) * theme_->motion, ms);
        }
        void keep_animating() {
            animating_ = true;
        }
        void redraw() {
            redraw_ = true;
        }
        void wake(double at) {
            wake_ = std::min(wake_, at);
        }

        // Results the platform layer applies after the frame. copy and want_paste stay set until the app takes them.
        wl::Cursor cursor = wl::Cursor::arrow;
        wl::TextInputState text_input; // caret in window geometry coordinates
        std::optional<std::string> copy;
        bool want_paste = false;

        // Widgets.
        bool button(Id id, Rect r, std::string_view label, ButtonKind kind = ButtonKind::secondary, std::string_view icon = {}, std::string_view tip = {});
        // The width a button takes to fit its label and icon.
        float button_width(std::string_view label, bool icon = false);
        // tip names what the button does, for when its icon alone does not.
        bool icon_button(Id id, Rect r, std::string_view icon, float icon_size = 18, bool active = false, std::string_view tip = {});
        // A pill that filters or picks: lit while selected.
        // lead: an icon before the label, such as a service's mark.
        bool chip(Id id, Rect r, std::string_view label, bool selected, std::string_view icon = {}, std::string_view lead = {});
        float chip_width(std::string_view label, bool icon = false, bool lead = false);
        // Compact content-hugging trigger pill with optional leading and trailing icons (empty trail = modal trigger without arrow).
        bool select(Id id, Rect r, std::string_view label, uint8_t features = text::medium, std::string_view lead = {}, bool open = false, std::string_view trail = "chevron-down");
        float select_width(std::string_view label, float min_w = 72.f, float max_w = 200.f, uint8_t features = text::medium, std::string_view lead = {}, bool has_trail = true);
        // A line of text that leads somewhere; it underlines under the pointer. r is cut to the text. True when clicked.
        bool link(Id id, Rect r, std::string_view s, const TextStyle &style);
        // A short note beside anchor once the pointer has rested on it. Call it while the widget is hovered.
        // immediate: bypass the hover delay and show at once (e.g. direct click feedback on a cycling toggle).
        void tooltip(Id id, Rect anchor, std::string_view text, bool immediate = false);
        void overflow_tip(Id id, Rect cell, std::string_view text, const TextStyle &style);
        // Returns true when Enter is pressed. shortcut shows a quiet keycap badge at the right while empty and unfocused.
        bool text_box(Id id, Rect r, std::string &text, std::string_view placeholder, std::string_view icon = {}, std::string_view shortcut = {}, bool secret = false);
        // Wrapped multiline editor. Enter never submits. Unframed editors use the parent's padding and focus ring.
        void text_area(Id id, Rect r, std::string &text, std::string_view placeholder, bool framed = true);
        void invalidate_text_layout();
        // Returns true while the user changes the value (0..1).
        bool slider(Id id, Rect r, float &value, bool accent = true);
        // Horizontal tactile fader: 6px groove + vertical capsule cap, optional center detent and double-click reset.
        bool fader(Id id, Rect r, float &value, std::optional<float> center = {}, float snap_zone = 0.f, std::optional<float> reset_to = {}, bool *reset = nullptr);
        // Draws the tactile fader geometry (horizontal or 90°-mirrored vertical).
        void draw_fader(Rect r, float shown, std::optional<float> center, float hot, float press, bool vertical = false);
        bool tabs(Id id, Rect r, std::span<const std::string_view> labels, int &selected);
        bool toggle(Id id, Rect r, bool &on);
        // Segments under a thumb that glides to the selected one; -1 selects none. proportional sizes each cell to its label.
        bool segmented(Id id, Rect r, std::span<const std::string_view> labels, int &selected, bool proportional = false);
        void spinner(Rect r, Color color, float thickness = 2);
        // A placeholder for content on its way: all skeletons share one sheen sweeping across the window.
        void skeleton(Rect r, float radius);
        void label(Rect r, std::string_view s, const TextStyle &style, Align align = Align::left);

        // Scrollable viewport: draw the content shifted up by the returned offset, then call end_scroll(), which
        // draws the scrollbar. Wheel scrolling is smoothed, touchpad scrolling keeps its momentum.
        void set_scroll_speed(float speed) {
            scroll_speed_ = std::isfinite(speed) ? std::clamp(speed, 0.5f, 3.0f) : 1.f;
        }
        float scroll_speed() const {
            return scroll_speed_;
        }
        float begin_scroll(Id id, Rect viewport, float content_height);
        void end_scroll();
        // smooth: glide there like the wheel does.
        void scroll_to(Id id, float offset, bool smooth = false);
        // Captured row drags are updated before drawing the rows, even when the source is now offscreen.
        std::optional<float> drag_y() const;
        float drag_scroll(Id id, float y, float top, float bottom, float dt);
        // Where the view stands, as of its last frame.
        float scroll_offset(Id id) const {
            auto it = scrolls_.find(id);
            return it == scrolls_.end() ? 0 : static_cast<float>(it->second.motion.value);
        }

        void open_menu(float x, float y, std::vector<MenuItem> items, bool align_right = false, Id owner_id = 0);
        bool menu_open() const {
            return !menu_.empty() && menu_closed_ < 0;
        }
        bool menu_open_for(Id owner_id) const {
            return owner_id != 0 && menu_open() && menu_owner_ == owner_id;
        }
        // Schedules a transient popup (such as a search suggestion dropdown) drawn above the page at Layer::popup.
        void set_popover(Rect box, std::move_only_function<void(Ui &, Rect)> body, bool interactive = true) {
            popover_rect_ = box;
            popover_ = std::move(body);
            popover_interactive_ = interactive;
        }
        // Keeps keyboard focus on id even when another widget inside an associated popover was pressed this frame.
        void keep_focus(Id id) {
            focus = id;
            pressed_id_ = id;
        }
        // bare: no panel, padding or close button around the body, for a picture shown large.
        void open_modal(float w, float h, std::move_only_function<void(Ui &, Rect)> body, bool bare = false);
        // Runs once as soon as the current modal starts closing, is dismissed, or is replaced.
        void on_modal_close(std::move_only_function<void()> cb) {
            modal_on_close_ = std::move(cb);
        }
        // A closing modal is still drawn while it fades out but no longer takes input.
        bool modal_open() const {
            return (modal_ || modal_running_) && modal_closed_ < 0;
        }
        // Changes the size of the open modal; the panel animates to it.
        void resize_modal(float w, float h) {
            if (modal_w_ != w || modal_h_ != h) {
                modal_w_ = w, modal_h_ = h;
                redraw_ = true;
            }
        }
        void close_modal() {
            if (modal_closed_ < 0) {
                modal_closed_ = now, focus = 0, redraw_ = true;
                if (auto cb = std::exchange(modal_on_close_, nullptr)) {
                    cb();
                }
            }
        }
        bool popover_open() const {
            return bool(popover_);
        }
        bool has_active() const {
            return active_ != 0;
        }
        // Immediately clears keyboard focus and dismisses any open modal, context menu, or popover.
        void dismiss_overlays() {
            focus = 0;
            if (!modal_running_) {
                modal_ = nullptr;
                modal_closed_ = -1;
                if (auto cb = std::exchange(modal_on_close_, nullptr)) {
                    cb();
                }
            } else {
                close_modal();
            }
            menu_.clear();
            menu_levels_.clear();
            menu_owner_ = 0;
            menu_closed_ = -1;
            menu_hover_.reset();
            menu_has_ptr_ = menu_ptr_moved_ = menu_activate_ = false;
            popover_ = nullptr;
            prev_layer_rects_.clear();
            wheel_rects_.clear();
            prev_wheel_rects_.clear();
            fader_reset_id_ = 0;
            pointer_layer_ = Layer::base;
            redraw_ = true;
        }
        // A question before something that cannot be undone: a title, what it is about (up to three lines), and the
        // button that goes ahead; on_confirm runs once it is pressed.
        void confirm(std::string title, std::string detail, std::string action, std::string icon, std::move_only_function<void()> on_confirm);
        void toast(std::string text, std::string icon = "info", bool error = false, std::string action_label = {}, std::move_only_function<void()> on_action = {},
                   std::string key = {});
        void replace_toast(std::string key, std::string text, std::string icon = "info", bool error = false) {
            toast(std::move(text), std::move(icon), error, {}, {}, std::move(key));
        }

    private:
        struct Anim {
            float from, to;
            double start;
            float ms;
            Bezier curve;
            uint64_t frame;
        };
        struct Following {
            Spring motion;
            double target;
            double time;
            uint64_t frame;
        };
        struct Scroll {
            Rect view;
            Spring motion;
            double target = 0;
            float content = 0;
            double last_frame = 0, last_input = -10, last_move = -10;
            double last_wheel_scroll = -10;
            float last_wheel_x = -1, last_wheel_y = -1;
            double seen = 0; // when it was last on show or told where to stand
            bool smooth = false, coasting = false;
            float grab = -1; // thumb drag: pointer offset inside the thumb
        };
        struct EditLine {
            size_t from, to;
        };
        struct EditBox {
            TextEdit edit;
            float scroll_x = 0, scroll_y = 0, preferred_x = -1;
            bool line_end = false; // at a soft wrap, the caret belongs to the preceding line
            bool selecting = false;
            double blink = 0;
            uint64_t seen = 0;
            std::string preedit;
            int preedit_cursor = -1;
            std::vector<EditLine> lines;
            std::string cached_text;
            float cached_size = -1, cached_width = -1;
        };
        struct Toast {
            uint64_t serial = 0;
            std::string key;
            std::string text, icon;
            bool error = false;
            std::string action_label;
            std::move_only_function<void()> on_action;
            double start = -1, until = 0;
            bool dismissing = false, reset_timer = false;
        };
        struct Tip {
            Id id = 0;
            Rect anchor;
            std::string text;
            double since = 0; // when the pointer came to rest on it
        };
        struct MenuLevel {
            int parent_idx = -1; // index into parent level's items (-1 for root)
            float anchor_x = 0, anchor_y = 0, anchor_right = 0;
            bool align_right = false;
            Rect rect;
            int sel = -1;
            bool scroll_to_sel = false;
            double opened_at = 0;
        };
        struct MenuHover {
            float ax = 0, ay = 0, last_x = 0; // aim-triangle apex on parent row + last x for monotonic transit tracking
            bool aim = false, opening = false;
            size_t level = 0;
            int idx = -1;
            double until = -1;

            void reset() {
                aim = opening = false;
                idx = -1;
                until = -1;
            }
            void arm(float x, float y) {
                ax = last_x = x;
                ay = y;
                aim = true;
                opening = false;
                idx = -1;
                until = -1;
            }
        };

        Layer layer_at(float x, float y) const;
        float animate(Id id, float target, float ms, Bezier curve, bool zero);
        double follow(Id id, double initial, double target, float response_ms, float bounce, bool zero = false, bool tap = false);
        float max_offset(const Scroll &s) const {
            return std::max(0.f, s.content - s.view.h);
        }
        void step_scroll(Scroll &s);
        const std::vector<EditLine> &edit_lines(EditBox &box, std::string_view text, float size, float width);
        void edit_pointer(Id id, EditBox &box, std::string_view text, const Interaction &it, std::function_ref<size_t(float, float)> hit, bool secret = false);
        void edit_input(Id id, EditBox &box, std::string &text, bool &submitted, float multiline_width = 0, bool secret = false);
        std::vector<MenuItem> *menu_items(size_t level);
        void open_submenu(size_t parent_level, int index, float anchor_left, float anchor_right, float anchor_y, bool select_first = false);
        void close_submenus(size_t keep_levels);
        void close_menu();
        void draw_menu();
        void draw_modal();
        void draw_toasts();
        void draw_tip();

        Painter *p_ = nullptr;
        const Theme *theme_ = nullptr;
        FrameInput *in_ = nullptr;
        std::vector<Id> ids_{0xcbf29ce484222325ull};
        std::vector<Rect> clips_;
        Layer layer_ = Layer::base, pointer_layer_ = Layer::base;
        std::vector<std::pair<Layer, Rect>> layer_rects_, prev_layer_rects_;
        std::vector<std::pair<Layer, Rect>> wheel_rects_, prev_wheel_rects_;
        Id active_ = 0, pressed_id_ = 0, prev_focus_ = 0, fader_reset_id_ = 0;
        bool had_press_ = false, consumed_ = false;
        uint64_t frame_ = 0;
        bool animating_ = false, redraw_ = false;
        double wake_ = std::numeric_limits<double>::infinity();
        bool wheel_taken_ = false;
        float scroll_speed_ = 1.f;
        std::flat_map<Id, Anim> anims_;
        std::flat_map<Id, Following> springs_;
        std::flat_map<Id, Scroll> scrolls_;
        std::vector<Id> scroll_stack_;
        std::flat_map<Id, EditBox> edits_;
        std::vector<MenuItem> menu_;
        std::inplace_vector<MenuLevel, 8> menu_levels_;
        Id menu_owner_ = 0;
        MenuHover menu_hover_;
        float menu_last_px_ = -1, menu_last_py_ = -1;
        bool menu_has_ptr_ = false, menu_ptr_moved_ = false, menu_activate_ = false;
        double menu_closed_ = -1;
        Rect popover_rect_;
        std::move_only_function<void(Ui &, Rect)> popover_;
        bool popover_interactive_ = true;
        std::move_only_function<void(Ui &, Rect)> modal_;
        std::move_only_function<void()> modal_on_close_;
        float modal_w_ = 0, modal_h_ = 0;
        double modal_time_ = 0, modal_closed_ = -1;
        bool modal_bare_ = false, modal_running_ = false;
        std::vector<Toast> toasts_;
        uint64_t toast_serial_ = 0;
        Tip tip_, tip_shown_; // the one asked for this frame, and the one on show (which may be fading out)
        std::vector<std::string_view> tip_lines_;
        bool tip_asked_ = false, tip_was_shown_ = false;
        double tip_seen_ = -10; // when one was last visible: the next one along needs no wait
        Id tabs_picked_id_ = 0;
        int tabs_picked_idx_ = -1;
    };

    // Widgets in the scope ignore the pointer and draw faded while off.
    class Enabled {
    public:
        Enabled(Ui &ui, bool on, float faded = 0.4f)
        : ui_(ui),
          disabled_(ui.disabled),
          alpha_(ui.painter().alpha()) {
            ui_.disabled = disabled_ || !on;
            ui_.painter().set_alpha(alpha_ * (on ? 1 : faded));
        }
        ~Enabled() {
            ui_.disabled = disabled_;
            ui_.painter().set_alpha(alpha_);
        }
        Enabled(const Enabled &) = delete;
        Enabled &operator=(const Enabled &) = delete;

    private:
        Ui &ui_;
        bool disabled_;
        float alpha_;
    };

} // namespace lyren::ui
