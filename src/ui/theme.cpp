#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <glaze/toml.hpp>

#include "core/log.hpp"
#include "sys/config.hpp"

namespace lyren::ui {

    std::optional<Color> parse_color(std::string_view s) {
        if (s.empty() || s[0] != '#') {
            return std::nullopt;
        }
        s.remove_prefix(1);
        auto hex = [&](size_t i, size_t n) {
            unsigned v = 0;
            auto r = std::from_chars(s.data() + i, s.data() + i + n, v, 16);
            return r.ec == std::errc{} && r.ptr == s.data() + i + n ? static_cast<int>(v) : -1;
        };
        std::array c = {0, 0, 0, 255};
        if (s.size() == 3) {
            for (int i = 0; i < 3; ++i) {
                c[i] = hex(static_cast<size_t>(i), 1) * 17;
            }
        } else if (s.size() == 6 || s.size() == 8) {
            for (size_t i = 0; i < s.size() / 2; ++i) {
                c[i] = hex(i * 2, 2);
            }
        } else {
            return std::nullopt;
        }
        if (std::ranges::any_of(c, [](int v) {
                return v < 0;
            })) {
            return std::nullopt;
        }
        return Color{c[0] / 255.f, c[1] / 255.f, c[2] / 255.f, c[3] / 255.f};
    }

    Color hsl(float h, float s, float l) {
        h -= std::floor(h);
        auto f = [&](float n) {
            float k = std::fmod(n + h * 12, 12.f);
            return l - s * std::min(l, 1 - l) * std::max(-1.f, std::min({k - 3, 9 - k, 1.f}));
        };
        return {f(0), f(8), f(4), 1};
    }

    // OKLab (Björn Ottosson): perceptual lightness and hue for picking accents.
    namespace {
        struct Lab {
            float l, a, b;
        };

        float linear(float c) {
            return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        float gamma(float c) {
            return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f;
        }
        Lab oklab(Color c) {
            float r = linear(c.r), g = linear(c.g), b = linear(c.b);
            float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
            float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
            float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
            return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s, 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
                    0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
        }
        std::array<float, 3> linear_rgb(Lab c) {
            float l = c.l + 0.3963377774f * c.a + 0.2158037573f * c.b;
            float m = c.l - 0.1055613458f * c.a - 0.0638541728f * c.b;
            float s = c.l - 0.0894841775f * c.a - 1.2914855480f * c.b;
            l = l * l * l, m = m * m * m, s = s * s * s;
            return {4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s, -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
                    -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s};
        }
        constexpr Color rgb(uint32_t hex) {
            return {static_cast<float>((hex >> 16) & 0xff) / 255.f, static_cast<float>((hex >> 8) & 0xff) / 255.f, static_cast<float>(hex & 0xff) / 255.f, 1.f};
        }

        struct CustomThemeFile {
            std::string name;
            std::string mode = "dark";
            struct Colors {
                std::optional<std::string> bg, surface, elevated, border, text, text_dim, danger, accent;
            } colors;
        };

        void apply_palette(auto &dst, const auto &src, std::string *errors = nullptr) {
            auto set = [&](const std::optional<std::string> &v, Color &slot, const char *key) {
                if (!v) {
                    return;
                }
                if (auto c = parse_color(*v)) {
                    slot = *c;
                } else if (errors) {
                    std::format_to(std::back_inserter(*errors), "theme.colors.{}: invalid color \"{}\"\n", key, *v);
                }
            };
            set(src.bg, dst.bg, "bg");
            set(src.surface, dst.surface, "surface");
            set(src.elevated, dst.elevated, "elevated");
            set(src.border, dst.border, "border");
            set(src.text, dst.text, "text");
            set(src.text_dim, dst.text_dim, "text_dim");
            set(src.danger, dst.danger, "danger");
        }
    } // namespace

    Color Color::mix_oklab(Color o, float t) const {
        if (t <= 0.f) {
            return *this;
        }
        if (t >= 1.f) {
            return o;
        }
        const float out_a = std::lerp(a, o.a, t);
        const float u = out_a > 1e-6f ? (o.a * t) / out_a : t;
        const Lab x = oklab(*this), y = oklab(o);
        const auto rgb_lin = linear_rgb({std::lerp(x.l, y.l, u), std::lerp(x.a, y.a, u), std::lerp(x.b, y.b, u)});
        return {gamma(std::clamp(rgb_lin[0], 0.f, 1.f)), gamma(std::clamp(rgb_lin[1], 0.f, 1.f)), gamma(std::clamp(rgb_lin[2], 0.f, 1.f)), out_a};
    }

    float Color::luminance() const {
        return 0.2126f * linear(r) + 0.7152f * linear(g) + 0.0722f * linear(b);
    }

    Color accent_for_hue(float hue, bool dark) {
        const float h = hue - std::floor(hue);
        auto band = [&](float center, float width) {
            float d = std::abs(h - center);
            const float t = std::clamp(1.f - std::min(d, 1.f - d) / width, 0.f, 1.f);
            return t * t * (3.f - 2.f * t);
        };
        const float neon = band(0.28f, 0.24f), cool = band(0.66f, 0.16f);
        const Lab seed = oklab(hsl(h, 0.7f, 0.5f));
        const float angle = std::atan2(seed.b, seed.a);
        const float ca = std::cos(angle), sa = std::sin(angle);
        const float lightness = dark ? (0.72f - 0.03f * neon + 0.03f * cool) : (0.50f - 0.04f * neon);
        const float max_chroma = dark ? (0.108f - 0.024f * neon) : (0.142f - 0.028f * neon);
        std::array<float, 3> rgb_lin{};
        for (float chroma = max_chroma; chroma >= 0; chroma -= 0.004f) {
            rgb_lin = linear_rgb({lightness, chroma * ca, chroma * sa});
            if (std::ranges::all_of(rgb_lin, [](float v) {
                    return v >= 0 && v <= 1;
                })) {
                break;
            }
        }
        return {gamma(std::clamp(rgb_lin[0], 0.f, 1.f)), gamma(std::clamp(rgb_lin[1], 0.f, 1.f)), gamma(std::clamp(rgb_lin[2], 0.f, 1.f)), 1};
    }

    Color backdrop_tone(Color c, float min_l, float max_l, float max_c) {
        const Lab src = oklab(c);
        const float lightness = std::clamp(src.l, min_l, max_l);
        const float src_c = std::hypot(src.a, src.b);
        if (src_c <= 0.008f) {
            const auto rgb_lin = linear_rgb({lightness, 0.f, 0.f});
            return {gamma(std::clamp(rgb_lin[0], 0.f, 1.f)), gamma(std::clamp(rgb_lin[1], 0.f, 1.f)), gamma(std::clamp(rgb_lin[2], 0.f, 1.f)), 1.f};
        }
        const float inv_c = 1.f / src_c;
        const float dir_a = src.a * inv_c, dir_b = src.b * inv_c;
        const float want_c = std::min(max_c, src_c * 1.35f);
        std::array<float, 3> rgb_lin{};
        for (float chroma = want_c; chroma >= 0; chroma -= 0.004f) {
            rgb_lin = linear_rgb({lightness, chroma * dir_a, chroma * dir_b});
            if (std::ranges::all_of(rgb_lin, [](float v) {
                    return v >= 0 && v <= 1;
                })) {
                break;
            }
        }
        return {gamma(std::clamp(rgb_lin[0], 0.f, 1.f)), gamma(std::clamp(rgb_lin[1], 0.f, 1.f)), gamma(std::clamp(rgb_lin[2], 0.f, 1.f)), 1.f};
    }

    std::span<const ColorScheme> builtin_schemes() {
        // Complete calibrated palettes with distinct surface depth, colour temperature, and signature accents.
        static const std::array<ColorScheme, 6> schemes{{
            {"obsidian", "Obsidian", true, rgb(0x08080a), rgb(0x111114), rgb(0x1a1a1f), rgb(0x26262e), rgb(0xf5f5f7), rgb(0x8e8e98), rgb(0xef5b60), rgb(0xe4e4ea)},
            {"mocha", "Mocha", true, rgb(0x13111c), rgb(0x1b1826), rgb(0x262235), rgb(0x35304a), rgb(0xece7f6), rgb(0x9c94b8), rgb(0xf2728c), rgb(0xc4a7e7)},
            {"twilight", "Twilight", true, rgb(0x111524), rgb(0x181d30), rgb(0x222942), rgb(0x313b5c), rgb(0xe6ecfa), rgb(0x8e9cc2), rgb(0xf46b7d), rgb(0x7aa2f7)},
            {"espresso", "Espresso", true, rgb(0x161311), rgb(0x1f1b18), rgb(0x2b2520), rgb(0x3d352e), rgb(0xf2eae0), rgb(0xa69a8c), rgb(0xe86252), rgb(0xdfa76c)},
            {"paper", "Paper", false, rgb(0xededf2), rgb(0xfafafc), rgb(0xffffff), rgb(0xdfdfe8), rgb(0x141419), rgb(0x666674), rgb(0xd1293d), rgb(0xc4323b)},
            {"ivory", "Ivory", false, rgb(0xefeae1), rgb(0xfaf6ef), rgb(0xfffdf9), rgb(0xe0d8c8), rgb(0x211c17), rgb(0x73695d), rgb(0xc9373f), rgb(0xb35230)},
        }};
        return schemes;
    }

    std::span<const AccentPreset> accent_presets() {
        static constexpr std::array<AccentPreset, 8> presets{{
            {"crimson", "Crimson", rgb(0xe06c70), rgb(0xc4323b)},
            {"coral", "Coral", rgb(0xe28962), rgb(0xba4d18)},
            {"amber", "Amber", rgb(0xd4a857), rgb(0x8f620e)},
            {"emerald", "Emerald", rgb(0x5fb58a), rgb(0x1d754b)},
            {"teal", "Teal", rgb(0x54b0a6), rgb(0x117469)},
            {"cobalt", "Cobalt", rgb(0x66a3e6), rgb(0x1c66bd)},
            {"indigo", "Indigo", rgb(0x9788de), rgb(0x5641b3)},
            {"rose", "Rose", rgb(0xd978b0), rgb(0xad3178)},
        }};
        return presets;
    }

    const AccentPreset *find_accent_preset(std::string_view id) {
        const auto it = std::ranges::find(accent_presets(), id, &AccentPreset::id);
        return it == accent_presets().end() ? nullptr : &*it;
    }

    const ColorScheme &ThemeEnv::selected(std::string_view id, bool dark) const {
        auto choices = schemes(dark);
        const auto it = std::ranges::find(choices, id, &ColorScheme::id);
        return it == choices.end() ? choices.front() : *it;
    }

    std::vector<ColorScheme> load_custom_schemes(const std::filesystem::path &dir) {
        std::vector<ColorScheme> out;
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) {
            return out;
        }
        std::vector<std::filesystem::path> files;
        for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code item_ec;
            if (it->is_regular_file(item_ec) && !item_ec && it->path().extension() == ".toml" && !it->path().stem().string().starts_with('.')) {
                files.push_back(it->path());
            }
        }
        std::ranges::sort(files);
        for (const auto &path : files) {
            const std::string id = path.stem().string();
            if (std::ranges::contains(builtin_schemes(), id, &ColorScheme::id)) {
                log::warn("theme: ignoring {} (conflicts with built-in scheme '{}')", path.string(), id);
                continue;
            }
            std::ifstream in(path);
            std::string buf{std::istreambuf_iterator<char>(in), {}};
            CustomThemeFile parsed;
            if (auto err = glz::read<glz::opts{.format = glz::TOML, .error_on_unknown_keys = false}>(parsed, buf)) {
                log::warn("theme: ignoring invalid {}: {}", path.string(), glz::format_error(err, buf));
                continue;
            }
            const bool dark = parsed.mode != "light";
            ColorScheme s = *std::ranges::find(builtin_schemes(), dark, &ColorScheme::dark);
            s.id = id;
            s.name = parsed.name.empty() ? id : parsed.name;
            s.custom = true;
            apply_palette(s, parsed.colors);
            if (parsed.colors.accent) {
                s.accent = parse_color(*parsed.colors.accent).value_or(accent_for_hue(0.98f, dark));
            }
            out.push_back(std::move(s));
        }
        return out;
    }

    Theme Theme::mix(const Theme &o, float k) const {
        if (k <= 0.f) {
            return *this;
        }
        if (k >= 1.f) {
            return o;
        }
        Theme t = *this;
        for (auto member : {&Theme::bg, &Theme::surface, &Theme::elevated, &Theme::border, &Theme::text, &Theme::text_dim, &Theme::accent, &Theme::stage_accent, &Theme::danger}) {
            t.*member = (this->*member).mix_oklab(o.*member, k);
        }
        for (auto member : {&Theme::hover, &Theme::press, &Theme::shadow}) {
            t.*member = (this->*member).mix(o.*member, k);
        }
        t.dark = k < 0.5f ? dark : o.dark;
        return t;
    }

    Theme Theme::stage(Color accent_color) const {
        constexpr Color white{1, 1, 1, 1};
        Theme t = *this;
        t.dark = true;
        t.bg = {0.03f, 0.03f, 0.04f, 1}, t.surface = white.with_alpha(0.08f), t.elevated = {0.13f, 0.13f, 0.15f, 0.94f}, t.border = white.with_alpha(0.1f);
        t.text = white.with_alpha(0.96f), t.text_dim = white.with_alpha(0.6f), t.danger = rgb(0xff6b6b);
        t.accent = t.stage_accent = accent_color;
        t.hover = white.with_alpha(0.1f), t.press = white.with_alpha(0.16f), t.shadow = {0, 0, 0, 0.35f};
        return t;
    }

    Theme Theme::from(const Config &config, std::string &errors, const ThemeEnv &env) {
        const auto &t = config.theme;
        Theme th;
        th.dark = t.mode == ThemeMode::system ? env.system_dark : t.mode == ThemeMode::dark;
        const ColorScheme &scheme = env.selected(th.dark ? t.dark_scheme : t.light_scheme, th.dark);
        th.bg = scheme.bg, th.surface = scheme.surface, th.elevated = scheme.elevated, th.border = scheme.border;
        th.text = scheme.text, th.text_dim = scheme.text_dim, th.danger = scheme.danger;
        apply_palette(th, t.colors, &errors);

        Color accent = scheme.accent;
        Color stage_accent = th.dark ? accent : accent_for_hue(0.98f, true);
        th.auto_accent = t.accent == "auto";
        th.neutral_accent = t.accent == "neutral";
        if (th.neutral_accent) {
            accent = th.dark ? th.text.mix(th.bg, 0.08f) : th.text.mix(th.surface, 0.10f);
            stage_accent = Color{0.92f, 0.92f, 0.94f, 1.f};
        } else if (!th.auto_accent) {
            if (const auto *preset = find_accent_preset(t.accent)) {
                accent = preset->for_mode(th.dark);
                stage_accent = preset->dark;
            } else if (auto c = parse_color(t.accent)) {
                accent = stage_accent = *c;
            } else {
                std::format_to(std::back_inserter(errors), "theme.accent: invalid color \"{}\"\n", t.accent);
            }
        }
        th.accent = accent;
        th.stage_accent = stage_accent;
        th.shadow = th.dark ? Color{0, 0, 0, 0.58f} : Color{0.08f, 0.08f, 0.14f, 0.16f};
        th.hover = th.text.with_alpha(th.dark ? 0.07f : 0.05f);
        th.press = th.text.with_alpha(th.dark ? 0.12f : 0.09f);
        th.font_size = static_cast<float>(std::clamp(t.font_size, 9.0, 32.0));
        th.radius = static_cast<float>(std::clamp(t.radius, 0.0, 24.0));
        th.motion = static_cast<float>(std::clamp(t.motion, 0.0, 4.0));

        const auto &d = config.desktop_lyrics;
        th.lyric_text = rgb(0xffffff), th.lyric_outline = Color{0, 0, 0, 160.f / 255.f};
        auto lyric = [&](const std::string &v, Color &dst, const char *key) {
            if (auto c = parse_color(v)) {
                dst = *c;
            } else {
                std::format_to(std::back_inserter(errors), "desktop_lyrics.{}: invalid color \"{}\"\n", key, v);
            }
        };
        lyric(d.color, th.lyric_text, "color");
        lyric(d.outline, th.lyric_outline, "outline");
        if (d.highlight != "accent") {
            Color c = stage_accent;
            lyric(d.highlight, c, "highlight");
            th.lyric_sung = c;
        }
        th.lyric_size = static_cast<float>(std::clamp(d.font_size, 16.0, 72.0));
        th.lyric_opacity = static_cast<float>(std::clamp(d.opacity, 0.2, 1.0));
        return th;
    }

} // namespace lyren::ui
