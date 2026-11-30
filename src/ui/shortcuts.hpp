#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "sys/config.hpp"
#include "wl/input.hpp"

namespace lyren {

    struct Shortcut {
        uint32_t keysym = 0;
        uint32_t mods = 0;

        bool valid() const {
            return keysym != 0;
        }
        bool operator==(const Shortcut &) const = default;
    };

    enum class ShortcutAction : uint8_t {
        play_pause,
        seek_back,
        seek_forward,
        previous,
        next,
        volume_up,
        volume_down,
        mute,
        stage,
        fullscreen,
        mini_player,
        queue,
        comments,
        desktop_lyrics,
        search,
        shortcuts,
        quit,
        count
    };

    struct ShortcutSpec {
        ShortcutAction action;
        std::string_view group;
        std::string_view key;
        std::string_view label;
        std::string_view default_binding;
        bool repeatable;
        bool allow_with_focus;
        std::string Config::Shortcuts::*member;
    };

    std::span<const ShortcutSpec> shortcut_specs();
    const ShortcutSpec &shortcut_spec(ShortcutAction action);

    bool is_modifier_keysym(uint32_t keysym);
    bool is_single_key(Shortcut s);
    // Structural bindings (Alt+Left/Right, Ctrl+A, bare Enter/Esc) that cannot be assigned to customizable actions.
    bool is_reserved_shortcut(Shortcut s);

    // Parses a human-readable keybinding such as "Ctrl+Left", "Space", "F11", or "?".
    std::optional<Shortcut> parse_shortcut(std::string_view spec);
    // Captures a binding from a live Wayland key press; returns nullopt for bare modifiers or Escape.
    std::optional<Shortcut> capture_shortcut(const wl::KeyEvent &e);
    // Formats a binding as canonical TOML text (display = false) or UI keycap labels (display = true).
    std::string format_shortcut(Shortcut s, bool display = false);

    bool matches_shortcut(Shortcut binding, const wl::KeyEvent &e, bool single_key_enabled);

    // Pre-parsed shortcut table shared across key dispatch, the shortcut recorder, and UI keycap hints.
    struct ShortcutMap {
        bool single_key = true;
        std::array<std::optional<Shortcut>, std::to_underlying(ShortcutAction::count)> bindings{};

        static ShortcutMap from(const Config::Shortcuts &cfg);

        std::optional<Shortcut> binding(ShortcutAction action) const {
            return bindings[static_cast<size_t>(action)];
        }
        // Returns the first action bound to s (excluding except), if any.
        std::optional<ShortcutAction> find(Shortcut s, std::optional<ShortcutAction> except = {}) const;
        bool matches(ShortcutAction action, const wl::KeyEvent &e, bool has_focus = false) const;
        // True when default "/" search keeps Ctrl+F / Ctrl+K aliases (only if no other action claims that combo).
        bool search_alias(const wl::KeyEvent &e) const;
        // Returns the effective search-box keycap hint (empty when unbound).
        std::string search_hint() const;
    };

} // namespace lyren
