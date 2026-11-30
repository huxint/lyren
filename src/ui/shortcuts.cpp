#include "ui/shortcuts.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>

#include "core/string_map.hpp"

namespace lyren {

    namespace {
        constexpr uint32_t relevant_mods = wl::mod_ctrl | wl::mod_alt | wl::mod_shift | wl::mod_super;

        constexpr std::array<ShortcutSpec, std::to_underlying(ShortcutAction::count)> specs{{
            {ShortcutAction::play_pause, "Playback", "play_pause", "Play / Pause", "Space", false, false, &Config::Shortcuts::play_pause},
            {ShortcutAction::seek_back, "Playback", "seek_back", "Seek -5s", "Left", true, false, &Config::Shortcuts::seek_back},
            {ShortcutAction::seek_forward, "Playback", "seek_forward", "Seek +5s", "Right", true, false, &Config::Shortcuts::seek_forward},
            {ShortcutAction::previous, "Playback", "previous", "Previous", "Ctrl+Left", false, false, &Config::Shortcuts::previous},
            {ShortcutAction::next, "Playback", "next", "Next", "Ctrl+Right", false, false, &Config::Shortcuts::next},
            {ShortcutAction::volume_up, "Playback", "volume_up", "Volume up", "Up", true, false, &Config::Shortcuts::volume_up},
            {ShortcutAction::volume_down, "Playback", "volume_down", "Volume down", "Down", true, false, &Config::Shortcuts::volume_down},
            {ShortcutAction::mute, "Playback", "mute", "Mute / Unmute", "M", false, false, &Config::Shortcuts::mute},
            {ShortcutAction::stage, "View", "stage", "Now playing", "L", false, false, &Config::Shortcuts::stage},
            {ShortcutAction::fullscreen, "View", "fullscreen", "Fullscreen", "F11", false, true, &Config::Shortcuts::fullscreen},
            {ShortcutAction::mini_player, "View", "mini_player", "Mini player", "P", false, false, &Config::Shortcuts::mini_player},
            {ShortcutAction::queue, "View", "queue", "Queue", "Q", false, false, &Config::Shortcuts::queue},
            {ShortcutAction::comments, "View", "comments", "Comments", "C", false, false, &Config::Shortcuts::comments},
            {ShortcutAction::desktop_lyrics, "View", "desktop_lyrics", "Desktop lyrics", "D", false, false, &Config::Shortcuts::desktop_lyrics},
            {ShortcutAction::search, "Navigation", "search", "Search music", "/", false, true, &Config::Shortcuts::search},
            {ShortcutAction::shortcuts, "Navigation", "shortcuts", "Keyboard shortcuts", "?", false, false, &Config::Shortcuts::shortcuts},
            {ShortcutAction::quit, "Navigation", "quit", "Quit", "Ctrl+Q", false, true, &Config::Shortcuts::quit},
        }};

        struct NamedKey {
            uint32_t sym;
            std::string_view canonical;
            std::string_view display;
        };

        constexpr std::array<NamedKey, 15> named_keys{{
            {XKB_KEY_space, "Space", "Space"},
            {XKB_KEY_Left, "Left", "←"},
            {XKB_KEY_Right, "Right", "→"},
            {XKB_KEY_Up, "Up", "↑"},
            {XKB_KEY_Down, "Down", "↓"},
            {XKB_KEY_Return, "Enter", "Enter"},
            {XKB_KEY_Tab, "Tab", "Tab"},
            {XKB_KEY_BackSpace, "Backspace", "Backspace"},
            {XKB_KEY_Delete, "Delete", "Del"},
            {XKB_KEY_Home, "Home", "Home"},
            {XKB_KEY_End, "End", "End"},
            {XKB_KEY_Page_Up, "PageUp", "PgUp"},
            {XKB_KEY_Page_Down, "PageDown", "PgDn"},
            {XKB_KEY_Insert, "Insert", "Ins"},
            {XKB_KEY_Escape, "Esc", "Esc"},
        }};

        uint32_t normalize_keysym(uint32_t sym) {
            switch (sym) {
                case XKB_KEY_KP_Space:
                    return XKB_KEY_space;
                case XKB_KEY_KP_Enter:
                    return XKB_KEY_Return;
                case XKB_KEY_KP_Tab:
                case XKB_KEY_ISO_Left_Tab:
                    return XKB_KEY_Tab;
                case XKB_KEY_KP_Left:
                    return XKB_KEY_Left;
                case XKB_KEY_KP_Right:
                    return XKB_KEY_Right;
                case XKB_KEY_KP_Up:
                    return XKB_KEY_Up;
                case XKB_KEY_KP_Down:
                    return XKB_KEY_Down;
                case XKB_KEY_KP_Home:
                    return XKB_KEY_Home;
                case XKB_KEY_KP_End:
                    return XKB_KEY_End;
                case XKB_KEY_KP_Page_Up:
                    return XKB_KEY_Page_Up;
                case XKB_KEY_KP_Page_Down:
                    return XKB_KEY_Page_Down;
                case XKB_KEY_KP_Delete:
                    return XKB_KEY_Delete;
                case XKB_KEY_KP_Insert:
                    return XKB_KEY_Insert;
                case XKB_KEY_KP_Add:
                    return XKB_KEY_plus;
                case XKB_KEY_KP_Subtract:
                    return XKB_KEY_minus;
                case XKB_KEY_KP_Multiply:
                    return XKB_KEY_asterisk;
                case XKB_KEY_KP_Divide:
                    return XKB_KEY_slash;
                default:
                    break;
            }
            if (sym >= XKB_KEY_KP_0 && sym <= XKB_KEY_KP_9) {
                return XKB_KEY_0 + (sym - XKB_KEY_KP_0);
            }
            return xkb_keysym_to_lower(sym);
        }

        // Non-alphanumeric printable ASCII symbols whose Shift level is already baked into the keysym (e.g. '?' vs '/').
        bool is_symbol_keysym(uint32_t sym) {
            return sym >= 0x21 && sym <= 0x7e && !std::isalnum(static_cast<unsigned char>(sym));
        }

        bool is_function_keysym(uint32_t sym) {
            return (sym >= XKB_KEY_F1 && sym <= XKB_KEY_F35) || (sym >= 0x1008ff00 && sym <= 0x1008ffff);
        }

        uint32_t parse_key_token(std::string_view token) {
            token = trim(token);
            if (token.empty()) {
                return 0;
            }
            if (token.size() == 1) {
                const unsigned char ch = static_cast<unsigned char>(token[0]);
                if (ch >= 0x21 && ch <= 0x7e) {
                    return normalize_keysym(ch);
                }
                return 0;
            }
            const std::string low = ascii_lower(token);
            for (const auto &k : named_keys) {
                if (ascii_lower(k.canonical) == low || k.display == token) {
                    return k.sym;
                }
            }
            if (low == "return") {
                return XKB_KEY_Return;
            }
            if (low == "del") {
                return XKB_KEY_Delete;
            }
            if (low == "page_up" || low == "pgup" || low == "prior") {
                return XKB_KEY_Page_Up;
            }
            if (low == "page_down" || low == "pgdn" || low == "next") {
                return XKB_KEY_Page_Down;
            }
            if (low == "plus") {
                return XKB_KEY_plus;
            }
            if (low == "minus") {
                return XKB_KEY_minus;
            }
            if (low == "slash") {
                return XKB_KEY_slash;
            }
            if (low == "question") {
                return XKB_KEY_question;
            }
            if (low == "comma") {
                return XKB_KEY_comma;
            }
            if (low == "period") {
                return XKB_KEY_period;
            }
            if (low == "escape") {
                return XKB_KEY_Escape;
            }
            if (low.size() >= 2 && low[0] == 'f') {
                int n = 0;
                bool ok = true;
                for (size_t i = 1; i < low.size(); ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(low[i]))) {
                        ok = false;
                        break;
                    }
                    n = n * 10 + (low[i] - '0');
                }
                if (ok && n >= 1 && n <= 35) {
                    return XKB_KEY_F1 + static_cast<uint32_t>(n - 1);
                }
            }
            const std::string owned(token);
            const xkb_keysym_t sym = xkb_keysym_from_name(owned.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
            if (sym == XKB_KEY_NoSymbol) {
                return 0;
            }
            return normalize_keysym(sym);
        }
    } // namespace

    std::span<const ShortcutSpec> shortcut_specs() {
        return specs;
    }

    const ShortcutSpec &shortcut_spec(ShortcutAction action) {
        return specs[static_cast<size_t>(action)];
    }

    bool is_modifier_keysym(uint32_t sym) {
        switch (sym) {
            case XKB_KEY_Shift_L:
            case XKB_KEY_Shift_R:
            case XKB_KEY_Control_L:
            case XKB_KEY_Control_R:
            case XKB_KEY_Alt_L:
            case XKB_KEY_Alt_R:
            case XKB_KEY_Meta_L:
            case XKB_KEY_Meta_R:
            case XKB_KEY_Super_L:
            case XKB_KEY_Super_R:
            case XKB_KEY_Hyper_L:
            case XKB_KEY_Hyper_R:
            case XKB_KEY_ISO_Level3_Shift:
            case XKB_KEY_ISO_Level5_Shift:
            case XKB_KEY_Caps_Lock:
            case XKB_KEY_Shift_Lock:
            case XKB_KEY_Num_Lock:
            case XKB_KEY_Scroll_Lock:
            case XKB_KEY_Mode_switch:
                return true;
            default:
                return false;
        }
    }

    bool is_single_key(Shortcut s) {
        return s.valid() && (s.mods & (wl::mod_ctrl | wl::mod_alt | wl::mod_super)) == 0 && !is_function_keysym(s.keysym);
    }

    bool is_reserved_shortcut(Shortcut s) {
        if (!s.valid()) {
            return false;
        }
        const uint32_t mods = s.mods & relevant_mods;
        if (mods == 0 && (s.keysym == XKB_KEY_Escape || s.keysym == XKB_KEY_Return)) {
            return true;
        }
        if (mods == wl::mod_ctrl && s.keysym == XKB_KEY_a) {
            return true;
        }
        if (mods == wl::mod_alt && (s.keysym == XKB_KEY_Left || s.keysym == XKB_KEY_Right)) {
            return true;
        }
        return false;
    }

    std::optional<Shortcut> parse_shortcut(std::string_view spec) {
        spec = trim(spec);
        if (spec.empty()) {
            return std::nullopt;
        }
        uint32_t mods = 0;
        while (true) {
            const size_t plus = spec.find('+');
            if (plus == std::string_view::npos || (plus == 0 && spec.size() == 1)) {
                break;
            }
            const std::string part = ascii_lower(trim(spec.substr(0, plus)));
            uint32_t mod = 0;
            if (part == "ctrl" || part == "control") {
                mod = wl::mod_ctrl;
            } else if (part == "alt") {
                mod = wl::mod_alt;
            } else if (part == "shift") {
                mod = wl::mod_shift;
            } else if (part == "super" || part == "meta" || part == "win") {
                mod = wl::mod_super;
            } else {
                return std::nullopt;
            }
            mods |= mod;
            spec = trim(spec.substr(plus + 1));
            if (spec.empty()) {
                return std::nullopt;
            }
        }
        const uint32_t sym = parse_key_token(spec);
        if (sym == 0 || is_modifier_keysym(sym)) {
            return std::nullopt;
        }
        if (is_symbol_keysym(sym)) {
            mods &= ~wl::mod_shift;
        }
        return Shortcut{.keysym = sym, .mods = mods};
    }

    std::optional<Shortcut> capture_shortcut(const wl::KeyEvent &e) {
        if (e.keysym == 0 || is_modifier_keysym(e.keysym)) {
            return std::nullopt;
        }
        const uint32_t sym = normalize_keysym(e.keysym);
        uint32_t mods = e.mods & relevant_mods;
        if (sym == XKB_KEY_Escape && mods == 0) {
            return std::nullopt;
        }
        if (is_symbol_keysym(sym)) {
            mods &= ~wl::mod_shift;
        }
        return Shortcut{.keysym = sym, .mods = mods};
    }

    std::string format_shortcut(Shortcut s, bool display) {
        if (!s.valid()) {
            return {};
        }
        std::string out;
        if (s.mods & wl::mod_ctrl) {
            out += "Ctrl+";
        }
        if (s.mods & wl::mod_alt) {
            out += "Alt+";
        }
        if (s.mods & wl::mod_shift) {
            out += "Shift+";
        }
        if (s.mods & wl::mod_super) {
            out += "Super+";
        }
        for (const auto &k : named_keys) {
            if (k.sym == s.keysym) {
                out += display ? k.display : k.canonical;
                return out;
            }
        }
        if (s.keysym >= XKB_KEY_a && s.keysym <= XKB_KEY_z) {
            out.push_back(static_cast<char>('A' + (s.keysym - XKB_KEY_a)));
            return out;
        }
        if (s.keysym >= 0x21 && s.keysym <= 0x7e) {
            out.push_back(static_cast<char>(s.keysym));
            return out;
        }
        if (s.keysym >= XKB_KEY_F1 && s.keysym <= XKB_KEY_F35) {
            out += "F" + std::to_string(s.keysym - XKB_KEY_F1 + 1);
            return out;
        }
        std::array<char, 64> buf{};
        if (const int n = xkb_keysym_get_name(s.keysym, buf.data(), buf.size()); n > 0) {
            out.append(buf.data(), static_cast<size_t>(n));
        }
        return out;
    }

    bool matches_shortcut(Shortcut binding, const wl::KeyEvent &e, bool single_key_enabled) {
        if (!binding.valid()) {
            return false;
        }
        if (!single_key_enabled && is_single_key(binding)) {
            return false;
        }
        if (normalize_keysym(e.keysym) != binding.keysym) {
            return false;
        }
        uint32_t em = e.mods & relevant_mods;
        const uint32_t bm = binding.mods & relevant_mods;
        if (is_symbol_keysym(binding.keysym) && !(bm & wl::mod_shift)) {
            em &= ~wl::mod_shift;
        }
        return em == bm;
    }

    ShortcutMap ShortcutMap::from(const Config::Shortcuts &cfg) {
        ShortcutMap map{.single_key = cfg.single_key};
        for (const auto &spec : specs) {
            map.bindings[static_cast<size_t>(spec.action)] = parse_shortcut(cfg.*(spec.member));
        }
        return map;
    }

    std::optional<ShortcutAction> ShortcutMap::find(Shortcut s, std::optional<ShortcutAction> except) const {
        if (!s.valid()) {
            return std::nullopt;
        }
        for (size_t i = 0; i < bindings.size(); ++i) {
            const auto action = static_cast<ShortcutAction>(i);
            if (except && *except == action) {
                continue;
            }
            if (bindings[i] && *bindings[i] == s) {
                return action;
            }
        }
        return std::nullopt;
    }

    bool ShortcutMap::matches(ShortcutAction action, const wl::KeyEvent &e, bool has_focus) const {
        const auto &spec = shortcut_spec(action);
        if (e.repeat && !spec.repeatable) {
            return false;
        }
        const auto b = binding(action);
        if (!b || !matches_shortcut(*b, e, single_key)) {
            return false;
        }
        if (has_focus && (!spec.allow_with_focus || is_single_key(*b))) {
            return false;
        }
        return true;
    }

    bool ShortcutMap::search_alias(const wl::KeyEvent &e) const {
        if (e.repeat) {
            return false;
        }
        const auto s = binding(ShortcutAction::search);
        if (!s || *s != Shortcut{XKB_KEY_slash, 0}) {
            return false;
        }
        const uint32_t sym = normalize_keysym(e.keysym);
        const uint32_t mods = e.mods & relevant_mods;
        if (mods != wl::mod_ctrl || (sym != XKB_KEY_f && sym != XKB_KEY_k)) {
            return false;
        }
        return !find(Shortcut{sym, wl::mod_ctrl}).has_value();
    }

    std::string ShortcutMap::search_hint() const {
        const auto s = binding(ShortcutAction::search);
        if (!s) {
            return {};
        }
        if (single_key || !is_single_key(*s)) {
            return format_shortcut(*s, true);
        }
        if (*s == Shortcut{XKB_KEY_slash, 0}) {
            if (!find(Shortcut{XKB_KEY_f, wl::mod_ctrl})) {
                return "Ctrl+F";
            }
            if (!find(Shortcut{XKB_KEY_k, wl::mod_ctrl})) {
                return "Ctrl+K";
            }
        }
        return {};
    }

} // namespace lyren
