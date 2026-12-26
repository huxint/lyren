#include "app/view/player_bar.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numbers>

#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    namespace ease = ui::ease;
    namespace type = ui::type;
    namespace pace = ui::pace;

    namespace {
        struct QualityTier {
            Quality value;
            std::string_view name;
            std::string_view spec;
            std::string_view toml;
        };
        constexpr std::array<QualityTier, 6> quality_tiers{{
            {Quality::standard, "Standard", "128 kbps", "\"standard\""},
            {Quality::higher, "High", "192 kbps", "\"higher\""},
            {Quality::exhigh, "Very high", "320 kbps", "\"exhigh\""},
            {Quality::lossless, "Lossless", "FLAC 16-bit", "\"lossless\""},
            {Quality::hires, "Hi-Res", "FLAC 24-bit", "\"hires\""},
            {Quality::master, "Master", "24-bit / 192 kHz", "\"master\""},
        }};
    } // namespace

    PlayerBar::Layout PlayerBar::layout(Rect strip) {
        Layout l;
        l.card = {strip.x + margin, strip.y + margin, strip.w - 2 * margin, strip.h - 2 * margin};
        Rect r = l.card.inset(12, 0);
        // Both sides are equally wide, so the transport stands dead-centre in the window.
        const float max_side = std::max(0.f, std::floor((r.w - 120.f) * 0.5f));
        const float side = std::min(max_side, std::clamp(std::round(l.card.w * 0.29f), 216.f, 340.f));
        l.left = ui::cut_left(r, side);
        l.tools = ui::cut_right(r, side);
        l.centre = r;
        l.cover = {l.left.x, l.card.y + (l.card.h - 48) / 2, 48, 48};
        l.caption = {l.cover.right() + 12, l.cover.y, std::max(0.f, l.left.right() - l.cover.right() - 24), l.cover.h};
        return l;
    }

    void PlayerBar::draw(ui::Ui &ui, Rect strip, float stage, float chrome) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Layout l = layout(strip);
        // The floating card dissolves seamlessly as the stage container takes over the window.
        const float card_a = 1 - smooth01(stage / 0.3f);
        if (card_a > 0.005f) {
            p.rect(l.card, t.surface.with_alpha(card_a), t.radius_sheet());
        }
        if (chrome <= 0.005f) {
            return;
        }
        Fade fade(p, chrome);
        ui::Enabled live(ui, chrome >= 0.5f, 1.f);
        stage_left(ui, l.left, stage * (1 - shell_.stage.immersive()));
        const Rect centre = ui::center(l.centre, std::min(std::max(120.f, l.centre.w - 16.f), 600.f), l.centre.h);
        transport(ui, {centre.x, l.card.y + 8, centre.w, 36});
        string(ui, {centre.x, l.card.y + 46, centre.w, 20}, l.card.y - 6, stage);
        tools(ui, l.tools, stage);
    }

    void PlayerBar::open_sleep_menu(ui::Ui &ui, Rect anchor) {
        const auto smode = playback_.sleep_mode();
        std::vector<ui::MenuItem> menu;
        for (int mins : {15, 30, 45, 60}) {
            menu.push_back({"clock", lyren::trf("{} min", mins), [this, &ui, mins] {
                                playback_.set_sleep_timer(std::chrono::minutes(mins));
                                ui.replace_toast("sleep", lyren::trf("Sleep timer set for {} min", mins), "clock");
                            }});
        }
        menu.push_back({.icon = "skip-forward",
                        .label = std::string(lyren::tr("After current song")),
                        .action =
                            [this, &ui] {
                                playback_.set_sleep_after_track();
                                ui.replace_toast("sleep", std::string(lyren::tr("Will pause after current song")), "clock");
                            },
                        .checked = smode == Playback::SleepMode::after_track});
        menu.push_back({"pencil", std::string(lyren::tr("Custom...")), [this, &ui] {
                            shell_.dialogs.sleep_timer(ui);
                        }});
        if (smode != Playback::SleepMode::off) {
            menu.push_back({});
            menu.push_back({"x", std::string(lyren::tr("Cancel timer")),
                            [this, &ui] {
                                playback_.cancel_sleep_timer();
                                ui.replace_toast("sleep", std::string(lyren::tr("Sleep timer cancelled")), "clock");
                            },
                            true});
        }
        ui.open_menu(anchor.x, anchor.y - 6, std::move(menu));
    }

    std::string_view PlayerBar::quality_label() const {
        if (!playback_.level().empty()) {
            return quality_name(playback_.level());
        }
        const auto idx = std::min(static_cast<size_t>(env_.config.playback.quality), quality_tiers.size() - 1);
        return lyren::tr(quality_tiers[idx].name);
    }

    void PlayerBar::open_quality_menu(ui::Ui &ui, float x, float y) {
        const Quality current = env_.config.playback.quality;
        std::vector<ui::MenuItem> menu;
        menu.reserve(quality_tiers.size());
        for (const auto &tier : quality_tiers) {
            menu.push_back({.label = std::format("{} ({})", lyren::tr(tier.name), tier.spec),
                            .action =
                                [this, tier] {
                                    if (env_.config.playback.quality != tier.value) {
                                        shell_.set_setting("playback", "quality", tier.toml);
                                    }
                                },
                            .checked = current == tier.value});
        }
        ui.open_menu(x, y, std::move(menu));
    }

    void PlayerBar::stage_left(ui::Ui &ui, Rect r, float stage) {
        // Once the cover and title rise onto the stage, the left slot holds only an active sleep countdown.
        const float shown = smooth01((stage - 0.7f) / 0.3f);
        if (shown <= 0.01f) {
            return;
        }
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const float cy = r.y + r.h / 2;
        const float x = r.x + 2 - 8 * (1 - shown);

        Fade fade(p, shown);
        ui::Enabled reachable(ui, shown >= 0.9f, 1);

        const auto smode = playback_.sleep_mode();
        const bool sleep_active = smode != Playback::SleepMode::off;
        const float sleep_present = ui.spring(ui.id("stage-sleep-present"), sleep_active ? 1.f : 0.f, 240);
        if (sleep_present <= 0.01f) {
            sleep_roller_.reset();
            return;
        }
        if (smode != Playback::SleepMode::timed) {
            sleep_roller_.reset();
        }
        Fade appear(p, std::clamp(sleep_present, 0.f, 1.f));
        ui::Enabled there(ui, sleep_active && sleep_present >= 0.5f, 1);

        const bool timed = smode == Playback::SleepMode::timed;
        SmallText<16> clock_text;
        SmallText<64> tip_buf;
        std::string_view text_label;
        std::string_view tip;
        if (timed) {
            const double rem_exact = playback_.sleep_remaining();
            const int rem = rem_exact > 0.0 ? static_cast<int>(std::ceil(rem_exact)) : 0;
            clock_text = mmss(rem);
            text_label = clock_text;
            tip_buf = small_trf<64>("Sleep timer: {}", text_label);
            tip = tip_buf;
            if (rem > 0) {
                const double until_next = rem_exact - static_cast<double>(rem - 1);
                ui.wake(ui.now + std::clamp(until_next, 0.02, 1.0) + 0.008);
            }
            const bool snap_now = sleep_roller_.last_sec < 0 || ui.now - sleep_roller_.last_seen > 2.5;
            const size_t cur_n = std::min(text_label.size(), SleepRoller::max_slots);
            if (snap_now) {
                sleep_roller_.slots = {};
                sleep_roller_.last_sec = rem;
            } else if (rem != sleep_roller_.last_sec) {
                const float dir = rem < sleep_roller_.last_sec ? -1.f : 1.f;
                const std::string_view prev(sleep_roller_.chars.data(), sleep_roller_.len);
                int changed_rank = 0;
                for (size_t ri = 0; ri < cur_n; ++ri) {
                    const char next_ch = text_label[cur_n - 1 - ri];
                    const char prev_ch = ri < prev.size() ? prev[prev.size() - 1 - ri] : '\0';
                    if (next_ch != prev_ch) {
                        const double delay = 0.045 * t.motion * std::min(changed_rank, 3);
                        sleep_roller_.slots[ri] = {prev_ch, ui.now + delay, dir};
                        ++changed_rank;
                    }
                }
                for (size_t ri = cur_n; ri < SleepRoller::max_slots; ++ri) {
                    sleep_roller_.slots[ri] = {};
                }
                sleep_roller_.last_sec = rem;
            }
            std::ranges::copy_n(text_label.begin(), cur_n, sleep_roller_.chars.begin());
            sleep_roller_.len = cur_n;
            sleep_roller_.last_seen = ui.now;
        } else if (smode == Playback::SleepMode::after_track) {
            text_label = lyren::tr("After current song");
            tip = lyren::tr("Sleep timer: after current song");
        } else {
            tip = lyren::tr("Sleep timer");
        }

        const auto num_style = t.style(type::label, t.accent, text::medium | text::tabular_nums | text::mono);
        const auto txt_style = t.style(type::caption, t.accent, text::medium);
        const float digit_w = timed ? p.measure("0", num_style) : 0.f;
        const float raw_colon_w = timed ? p.measure(":", num_style) : 0.f;
        const float colon_w = timed ? std::min(raw_colon_w, std::round(digit_w * 0.62f)) : 0.f;
        float text_w = 0.f;
        if (timed) {
            for (char ch : text_label) {
                text_w += ch == ':' ? colon_w : digit_w;
            }
            text_w = std::ceil(text_w);
        } else if (!text_label.empty()) {
            text_w = std::ceil(p.measure(text_label, txt_style));
        }

        constexpr float pad_x = 8.f, icon_sz = 15.f, icon_gap = 6.f;
        const float target_w = text_w > 0 ? pad_x + icon_sz + icon_gap + text_w + pad_x : 32.f;
        const float avail = r.right() - x - 4.f;
        const bool show_label = text_w > 0 && target_w <= avail;
        if (!show_label) {
            const Rect at{x, cy - 16, 32, 32};
            if (ui.icon_button(ui.id("stage-sleep"), at, "clock", 17, true, tip)) {
                open_sleep_menu(ui, at);
            }
            return;
        }
        const ui::Id sid = ui.id("stage-sleep");
        const float hit_w = timed ? ui.spring(ui::sub_id(sid, 0x51), target_w, 200) : target_w;
        const Rect hit{x, cy - 16, hit_w, 32};
        const auto it = ui.interact(sid, hit);
        if (it.hovered) {
            ui.cursor = wl::Cursor::pointer;
            if (!it.held) {
                ui.tooltip(sid, hit, tip);
            }
        }
        const auto [hot, down] = ui.feel(sid, it);
        const Rect box = hit.inset(down * 1.0f);
        // No resting background block: stay clean on the player bar and show only a soft hover fill like icon_button.
        if (hot > 0.005f) {
            p.rect(box, t.fill((1.25f + 0.65f * down) * hot), t.round(box.h));
        }
        const ui::Color fg = t.accent.mix(white, 0.14f * hot);
        p.icon("clock", {box.x + pad_x, box.y + (box.h - icon_sz) / 2, icon_sz, icon_sz}, fg);
        const float text_x = box.x + pad_x + icon_sz + icon_gap;
        if (!timed) {
            auto st = txt_style;
            st.color = fg;
            ui.label({text_x, box.y, text_w + 2, box.h}, text_label, st);
        } else {
            auto st = num_style;
            st.color = fg;
            const float a = p.ascent(st.size), d = p.descent(st.size);
            const float base_y = box.y + (box.h - a - d) / 2 + a;
            // Pitch exceeds cap height so outgoing and incoming digits glide as one connected reel strip without overlapping.
            const float pitch = std::ceil(st.size * 1.38f);
            const float clip_h = std::ceil(st.size * 1.62f);
            const float digit_center = base_y - st.size * 0.36f;
            static constexpr ui::Bezier roll_ease{0.42f, 0.f, 0.32f, 1.f};

            p.push_clip({text_x - 2.f, digit_center - clip_h * 0.5f, text_w + 4.f, clip_h});
            float gx = text_x;
            for (size_t i = 0; i < text_label.size(); ++i) {
                const char cur_ch = text_label[i];
                const bool is_colon = cur_ch == ':';
                const float cell_w = is_colon ? colon_w : digit_w;
                const size_t ri = text_label.size() - 1 - i;

                auto draw_glyph = [&](char ch, float dy, float alpha) {
                    if (ch == '\0' || alpha <= 0.005f) {
                        return;
                    }
                    const std::string_view sv(&ch, 1);
                    auto glyph_style = st;
                    glyph_style.color = (ch == ':' ? fg.with_alpha(0.72f) : fg).with_alpha(alpha);
                    const float draw_x = gx + (ch == ':' ? (colon_w - raw_colon_w) * 0.5f : 0.f);
                    // Use Painter::Lift for continuous sub-pixel vertical glide instead of baseline pixel snapping.
                    if (dy != 0.f) {
                        const ui::Painter::Lift lift{0, -dy};
                        p.set_lifts(std::span(&lift, 1));
                        p.text(draw_x, base_y, sv, glyph_style);
                        p.set_lifts({});
                    } else {
                        p.text(draw_x, base_y, sv, glyph_style);
                    }
                };
                auto drum_alpha = [&](float dy) {
                    const float u = std::clamp(std::abs(dy) / pitch, 0.f, 1.f);
                    return 1.f - smooth01((u - 0.14f) / 0.86f);
                };

                const SleepRoller::Slot slot = ri < SleepRoller::max_slots ? sleep_roller_.slots[ri] : SleepRoller::Slot{};
                const float k = slot.since >= 0.0 ? ui.progress(slot.since, 480.f, roll_ease) : 1.f;
                if (k >= 1.f || is_colon) {
                    draw_glyph(cur_ch, 0.f, 1.f);
                } else {
                    const float out_dy = -slot.dir * pitch * k;
                    const float in_dy = out_dy + slot.dir * pitch;
                    draw_glyph(slot.prev, out_dy, drum_alpha(out_dy));
                    draw_glyph(cur_ch, in_dy, drum_alpha(in_dy));
                }
                gx += cell_w;
            }
            p.pop_clip();
        }
        if (it.clicked) {
            open_sleep_menu(ui, hit);
        }
    }

    void PlayerBar::transport(ui::Ui &ui, Rect r) {
        const float cx = std::round(r.x + r.w / 2), cy = r.y + r.h / 2;
        // With nothing queued the transport is dimmed and does not respond.
        ui::Enabled live(ui, playback_.current() != nullptr);
        if (ui.icon_button(ui.id("prev"), {cx - 66, cy - 16, 32, 32}, "skip-back-fill", 16, false, lyren::tr("Previous"))) {
            playback_.skip(-1);
        }
        // Play and pause turn into each other; a ring turns round them while the song is on its way.
        if (play_morph_button(ui, ui.id("play"), {cx - 18, cy - 18, 36, 36}, playback_.playing(), 15, false, playback_.waiting())) {
            playback_.toggle();
        }
        if (ui.icon_button(ui.id("next"), {cx + 34, cy - 16, 32, 32}, "skip-forward-fill", 16, false, lyren::tr("Next"))) {
            playback_.skip(1);
        }
    }

    void PlayerBar::string(ui::Ui &ui, Rect r, float above, float stage) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto clock = playback_.timeline();
        const double duration = clock.duration(), file_duration = clock.file_duration(), position = playback_.position();
        const bool seekable = playback_.current() && duration > 0;

        // The clock stands at the string's ends: where the song is, and how long it is.
        const auto whole = mmss(duration);
        const auto numbers = t.style(type::micro, t.faint(), text::tabular_nums);
        const float clock_w = std::ceil(std::max(p.measure(whole, numbers), p.measure("0:00", numbers))) + 2;
        const Rect elapsed = ui::cut_left(r, clock_w), total = ui::cut_right(r, clock_w);
        r = r.inset(10, 0);
        r.w = std::max(0.f, r.w);
        const auto [from, to] = clock.playable_span();
        const float sx = r.x + r.w * from, width = std::max(0.f, r.w * (to - from)), cy = r.y + r.h / 2;

        const auto [chorus_from, chorus_to] = playback_.highlight();
        const bool has_chorus = chorus_to > chorus_from && duration > 0;
        const float chorus_left = has_chorus ? std::clamp(r.x + r.w * clock.fraction(chorus_from), sx, sx + width) : 0.f;
        const float chorus_right = has_chorus ? std::clamp(r.x + r.w * clock.fraction(chorus_to), chorus_left, sx + width) : 0.f;

        const ui::Id id = ui.id("progress");
        ui::Interaction it;
        {
            ui::Enabled possible(ui, seekable, 1);
            it = ui.interact(id, r);
        }
        const float pointer = r.w > 0 ? (it.drag_x - r.x) / r.w : 0.f;
        const bool in_playable = pointer >= from && pointer <= to;
        if (it.pressed) {
            dragging_ = it.px >= sx && it.px <= sx + width;
            dragged_ = false;
            press_x_ = it.px;
        }
        dragging_ &= it.held || it.released;
        if (dragging_) {
            dragged_ |= std::abs(it.drag_x - press_x_) > 3.f;
            drag_v_ = std::clamp(pointer, from, to);
        }
        const bool snap_chorus = has_chorus && !(dragging_ && dragged_) && std::abs((dragging_ ? press_x_ : ui.input().x) - chorus_left) <= 10.f;
        const float active_v = snap_chorus ? std::clamp(clock.fraction(chorus_from), from, to) : drag_v_;
        const bool released = dragging_ && it.released;
        if (released) {
            dragging_ = false;
            const double target_sec = snap_chorus ? std::clamp(chorus_from, static_cast<double>(from) * duration, static_cast<double>(to) * duration) : drag_v_ * duration;
            pluck_time_ = ui.now;
            pluck_at_ = static_cast<float>(target_sec / duration);
            playback_.seek(target_sec);
        }
        const bool reaching = (it.hovered && in_playable) || dragging_;
        if (reaching) {
            ui.cursor = wl::Cursor::pointer;
        }
        const float hot = ui.spring(ui.id("string-hover"), reaching ? 1.f : 0.f, 190, 0.28f);
        const float press = ui.spring(ui.id("string-press"), dragging_ ? 1.f : 0.f, 170, 0.36f);
        const float hot_clamped = std::clamp(hot, 0.f, 1.f);
        const bool held = dragging_ || released;
        const bool direct_drag = (dragging_ || released) && dragged_;
        const float value = ui.spring(ui.id("progress-v"), held ? active_v : clock.progress(position), direct_drag ? 0.f : 250.f, direct_drag ? 0.f : 0.22f);
        const float filled = std::clamp(r.w * (value - from), 0.f, width);
        const float thickness = 1.8f + 1.1f * std::clamp(hot, 0.f, 1.25f);

        // While the music sounds the played part is a taut acoustic string that swells with the audio, and letting go plucks it.
        const bool wave = env_.config.interface.progress == ProgressStyle::wave && t.motion > 0;
        const float live = ui.anim(ui.id("string-live"), playback_.playing() && !playback_.player().buffering() && wave ? 1.f : 0.f, 460, ease::standard);
        const float strength = live > 0 ? (2.3f + 0.8f * stage + 1.9f * playback_.levels(ui.now).all()) * live : 0.f;
        const float amplitude = ui.spring(ui.id("string-amplitude"), strength, 220, 0.16f);
        const float phase = amplitude > 0 ? -static_cast<float>(std::fmod(ui.now * 0.7, 1.0)) * 2 * std::numbers::pi_v<float> : 0.f;
        ui::Pluck pluck;
        const float age = t.motion > 0 ? static_cast<float>((ui.now - pluck_time_) / t.motion) : 1.f;
        if (t.motion > 0 && age >= 0 && age < 0.78f) {
            pluck = {r.w * (pluck_at_ - from), 8.5f * std::exp(-age * 6.2f) * std::sin(age * 31.f), 34.f};
            ui.keep_animating();
        }
        if (amplitude > 0.01f && filled > 0) {
            ui.keep_animating();
        }
        // What a preview's file leaves out of the song is dotted.
        for (float x = r.x; x + 3 <= sx; x += 7) {
            p.rect({x, cy - 1, 3, 2}, t.text.with_alpha(0.12f), 1);
        }
        for (float x = sx + width + 4; x + 3 <= r.right(); x += 7) {
            p.rect({x, cy - 1, 3, 2}, t.text.with_alpha(0.12f), 1);
        }
        const Rect rail{sx, cy - thickness / 2, width, thickness};
        p.wave(rail, filled, std::max(0.f, amplitude), 42, phase, t.accent, t.text.with_alpha(0.15f), pluck);
        // What has been fetched ahead of the song.
        if (const audio::Spool *spool = playback_.player().spool(); spool && file_duration > 0) {
            const uint64_t size = spool->progress(&buffered_).second;
            const ui::Color buf_col = t.text.with_alpha(0.14f);
            for (const auto [begin, end] : buffered_) {
                auto x = [&](uint64_t byte) {
                    return r.x + r.w * clock.progress(file_duration * static_cast<double>(byte) / static_cast<double>(size));
                };
                const float left = std::max({x(begin), sx + filled, sx}), right = std::min(x(end), sx + width);
                if (right > left) {
                    p.wave(rail, 0, 0, 42, 0, buf_col, buf_col, pluck, left - sx, right - sx);
                }
            }
        }
        const float bead = std::max(3.5f, 4.4f + 6.0f * hot + 2.2f * press);
        const auto string_lift = [&](float px) {
            constexpr float wl = 42.f;
            const float x0 = sx + thickness * 0.5f, x1 = sx + width - thickness * 0.5f;
            if (x1 <= x0) {
                return 0.f;
            }
            const float end = std::clamp(sx + filled, x0, x1), span = end - x0;
            const float x = std::clamp(px, x0, x1);
            const auto cubic = [](float v) {
                v = std::clamp(v, 0.f, 1.f);
                return v * v * (3.f - 2.f * v);
            };
            float lift = 0.f;
            const float amp = std::max(0.f, amplitude) * cubic(span / (2.f * wl));
            if (amp > 0.f && x < end && span > 0.f) {
                const float taper = std::min(wl, span * 0.5f);
                const auto quintic = [](float u) {
                    u = std::clamp(u, 0.f, 1.f);
                    return u * u * u * (u * (6.f * u - 15.f) + 10.f);
                };
                const float env = quintic((x - x0) / taper) * quintic((end - x) / taper);
                lift += amp * env * std::sin((x - x0) * (2.f * std::numbers::pi_v<float> / wl) + phase);
            }
            if (pluck.lift != 0.f) {
                const float spread = std::max(pluck.spread, 1.f);
                const float u = (x - sx - pluck.at) / spread;
                lift += pluck.lift * std::exp(-u * u) * cubic((x - x0) / (2.f * spread)) * cubic((x1 - x) / (2.f * spread));
            }
            return lift;
        };

        const float light = smooth01((t.bg.luminance() - 0.18f) / 0.32f);
        // Chorus span integrated directly onto the rail: a subtle accent tint along the unplayed chorus segment and a
        // cue pearl riding the string's exact curve (fading out on an active idle wave so nothing bobs in the periphery).
        const float chorus_snap = ui.anim_zero(ui.id("chorus-snap"), has_chorus && snap_chorus && reaching ? 1.f : 0.f, pace::quick);
        if (has_chorus && chorus_right > chorus_left) {
            const float unplayed_l = std::max(chorus_left, sx + filled);
            if (chorus_right > unplayed_l) {
                const ui::Color chorus_col = t.accent.with_alpha(0.28f + 0.22f * hot_clamped);
                p.wave(rail, 0, 0, 42, 0, chorus_col, chorus_col, pluck, unplayed_l - sx, chorus_right - sx);
            }
            const bool played = chorus_left < sx + filled;
            const float clear = seekable ? smooth01((std::abs(chorus_left - (sx + filled)) - (bead * 0.5f + 1.f)) / 3.5f) : 1.f;
            const float vis = clear * (played ? std::max(1.f - live, hot_clamped) : 1.f);
            if (vis > 0.01f) {
                const float dot = 3.8f + 1.6f * std::max(chorus_snap, hot_clamped * 0.5f);
                const float dy = string_lift(chorus_left);
                const Rect dot_r{chorus_left - dot / 2, cy - dy - dot / 2, dot, dot};
                if (played) {
                    const ui::Color halo = t.bg.mix(t.surface, light).with_alpha(std::lerp(0.45f, 0.92f, light) * vis);
                    const ui::Color pearl = t.accent.mix(white, 0.68f + 0.32f * chorus_snap).mix(t.accent.mix(t.text, 0.25f * chorus_snap), light);
                    p.rect(dot_r.inset(-1.f), halo, (dot + 2.f) / 2);
                    p.rect(dot_r, pearl.with_alpha(vis), dot / 2);
                } else {
                    p.rect(dot_r, t.accent.with_alpha((0.74f + 0.26f * hot_clamped) * vis), dot / 2);
                }
            }
        }
        if (seekable) {
            // An elastic bead rides the string where the song stands, swelling under the pointer and rebounding on release.
            const float lift = string_lift(sx + filled);
            const Rect knob{sx + filled - bead / 2, cy - lift - bead / 2, bead, bead};
            if (hot_clamped > 0.01f) {
                p.shadow(knob, bead / 2, 8, t.shadow.with_alpha(hot_clamped));
            }
            const ui::Color fill = t.accent.mix(white, hot_clamped);
            p.rect(knob, fill, bead / 2, fill.mix(t.accent, light), light > 0.01f ? 1.8f : 0.f);
        }
        const double song = held ? active_v * duration : clock.to_song(position);
        ui.label(elapsed, mmss(song), t.style(type::micro, t.faint().mix(t.text, 0.5f * hot_clamped), text::tabular_nums));
        ui.label(total, whole, numbers, Align::right);
        // The next frame is due when the string has moved a pixel or the clock a second.
        if (playback_.playing() && duration > 0) {
            ui.wake(ui.now + std::max(playback_.wall_seconds(std::min(duration / std::max(r.w, 1.f), 1 - std::fmod(song, 1.0))), 0.02));
        }

        // The time under the pointer (with chorus cue when over the chorus) and the line sung then stand over the console.
        const float preview = ui.anim(ui.id("seek-preview"), reaching && seekable ? 1.f : 0.f, 140);
        if (preview <= 0) {
            preview_shown_ = false;
            preview_lyric_.clear();
            preview_prev_.clear();
            return;
        }
        const double at = snap_chorus ? chorus_from : std::clamp(pointer, from, to) * duration;
        const bool in_chorus = has_chorus && (snap_chorus || (at >= chorus_from - 0.5 && at <= chorus_to));
        const auto raw_time = mmss(at);
        SmallText<32> chorus_buf;
        if (in_chorus) {
            chorus_buf = small_trf<32>("Chorus {}", std::string_view(raw_time));
        }
        const std::string_view time_label = in_chorus ? std::string_view(chorus_buf) : std::string_view(raw_time);
        const Track *cur = playback_.current();
        const LyricLine *line = cur ? playback_.line_at(*cur, at) : nullptr;
        const std::string_view words = line ? std::string_view(line->text) : std::string_view{};
        const auto time_style = t.style(type::caption, in_chorus ? t.accent : t.text_dim, (in_chorus ? text::medium : 0) | text::tabular_nums);
        const auto words_style = t.style(type::label, t.text, text::medium);
        const float max_w = std::max(74.f, std::min(360.f, ui.width - 32.f));
        const float target_w = std::clamp(std::ceil(std::max(p.measure(time_label, time_style), p.measure(words, words_style))) + 28.f, 74.f, max_w);
        const float target_h = words.empty() ? 30.f : 54.f;
        if (!preview_shown_) {
            preview_lyric_.assign(words);
            preview_prev_.clear();
            preview_lyric_since_ = -10.0;
        } else if (words != preview_lyric_) {
            std::swap(preview_prev_, preview_lyric_);
            preview_lyric_.assign(words);
            preview_lyric_since_ = ui.now;
        }
        const float glide_ms = preview_shown_ ? 120.f : 0.f;
        const float w = ui.spring(ui.id("seek-preview-w"), target_w, glide_ms);
        const float h = ui.spring(ui.id("seek-preview-h"), target_h, glide_ms);
        preview_shown_ = true;

        const float guide_x = snap_chorus ? chorus_left : std::clamp(it.drag_x, sx, sx + width);
        const Rect bubble{std::clamp(guide_x - w * 0.5f, 16.f, std::max(16.f, ui.width - 16.f - w)), above - h + 4.f * (1.f - preview), w, h};
        ui.toast_bottom = std::lerp(ui.toast_bottom, std::max(ui.toast_bottom, ui.height - bubble.y + 8.f), preview);
        Fade fade(p, preview);
        p.shadow({bubble.x, bubble.y + 4.f, bubble.w, bubble.h}, t.radius, 18.f, t.shadow.with_alpha(0.6f));
        ui::Color paper = t.elevated;
        paper.a = 1.f;
        p.rect(bubble, paper, t.radius, t.surface_edge(1.3f), 1.f);
        {
            ui.push_clip(bubble.inset(6.f, 1.f));
            const float bcx = bubble.x + bubble.w * 0.5f;
            const float time_w = std::max(bubble.w, target_w) - 28.f;
            ui.label({bcx - time_w * 0.5f, bubble.y + 5.f, time_w, 20.f}, time_label, time_style, Align::center);
            const float lk = ui.progress(preview_lyric_since_, 110.f, ease::standard);
            if (lk < 1.f && !preview_prev_.empty()) {
                Fade out_f(p, 1.f - lk);
                const float prev_w = max_w - 28.f;
                ui.label({bcx - prev_w * 0.5f, bubble.y + 27.f - 2.f * lk, prev_w, 20.f}, preview_prev_, words_style, Align::center);
            }
            if (!preview_lyric_.empty()) {
                Fade in_f(p, lk);
                const float cur_w = std::max(bubble.w, target_w) - 28.f;
                ui.label({bcx - cur_w * 0.5f, bubble.y + 27.f + 2.f * (1.f - lk), cur_w, 20.f}, preview_lyric_, words_style, Align::center);
            }
            ui.pop_clip();
        }
        const float guide_clear = smooth01((std::abs(guide_x - (sx + filled)) - (bead * 0.5f + 1.f)) / 3.5f);
        if (const float guide_a = (1.f - std::clamp(press, 0.f, 1.f)) * guide_clear; guide_a > 0.01f) {
            p.rect({guide_x - 0.5f, cy - 7.f, 1.f, 14.f}, (in_chorus ? t.accent : t.text).with_alpha(0.35f * guide_a));
        }
    }

    void PlayerBar::tools(ui::Ui &ui, Rect r, float stage) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const float cy = r.y + r.h / 2;
        const Track *track = playback_.current();
        const bool compact = shell_.compact();

        const float keep = 1 - shell_.stage.immersive();
        const float stage_shown = smooth01((stage - 0.7f) / 0.3f);
        const bool has_t = playback_.has_translation(), has_r = playback_.has_romanization();
        const float aux_target = track && (has_t || has_r) ? stage_shown : 0.f;
        const float aux_present = ui.spring(ui.id("stage-aux-present"), aux_target, 220);
        const bool has_comments = track != nullptr && provider(*track).capabilities.comments[0];
        const float comment_target = stage_shown > 0.f && has_comments ? stage_shown : 0.f;
        const float comment_present = ui.spring(ui.id("stage-comment-present"), comment_target, 220);
        const auto smode = playback_.sleep_mode();
        const bool sleep_active = smode != Playback::SleepMode::off;
        const bool sleep_here = sleep_active && stage < 0.7f;
        const float sleep_target = sleep_here ? 1.f : 0.f;
        const float sleep_present = ui.spring(ui.id("sleep-present"), sleep_target, 240);
        const bool has_quality = track != nullptr && track->source != Source::local;

        // Group 1: Volume (compresses or folds to icon-only before any tool or quality control drops out).
        constexpr float min_slider_w = 36.f;
        const float target_slots = (3.f + (track ? comment_target : 0.f) + sleep_target) * keep + aux_target;
        const float expanded_tools_w = 46.f + target_slots * 34.f + (has_quality && keep > 0.5f ? 32.f : 0.f);
        const float slider_room = r.w - expanded_tools_w;
        const float target_slider_w = compact || slider_room < min_slider_w ? 0.f : std::min(72.f, std::floor(slider_room));
        const float slider_w = ui.spring(ui.id("volume-w"), target_slider_w, pace::glide);
        const float vol_k = std::clamp(slider_w / min_slider_w, 0.f, 1.f);
        const float btn = std::lerp(28.f, 32.f, vol_k);
        const float step = std::lerp(30.f, 34.f, vol_k);
        const float group_gap = std::lerp(8.f, 12.f, vol_k);
        const Rect slider{r.right() - slider_w, cy - 10, slider_w, 20};
        float volume = playback_.volume();
        if (slider_w > 8) {
            Fade fade(p, vol_k);
            if (ui.slider(ui.id("volume"), slider, volume, false)) {
                playback_.set_volume(volume);
            }
        }
        const Rect speaker{slider.x - std::lerp(btn, btn + 2.f, vol_k), cy - btn * 0.5f, btn, btn};
        const bool silent = volume == 0;
        if (ui.icon_button(ui.id("mute"), speaker, silent ? "volume-x" : volume < 0.5f ? "volume-1" : "volume-2", 16, false, lyren::tr(silent ? "Unmute" : "Mute"))) {
            playback_.toggle_mute();
        }
        if (auto &wheel = ui.input().scroll_y; wheel != 0 && ui.hovering({speaker.x, speaker.y, r.right() - speaker.x, speaker.h})) {
            // A notch of the wheel is a twentieth of the range.
            playback_.set_volume(playback_.volume() - wheel / 48 * 0.05f);
            wheel = 0;
            ui.redraw();
        }

        // Group 2: Right-sliding panels (queue + stage comments), play mode, stage lyric translation, desktop lyrics,
        // and the active page-mode sleep indicator. Immersive fullscreen keeps only translation beside volume.
        p.rect({std::round(speaker.x - group_gap * 0.5f), std::round(cy - 7), 1, 14}, t.line(0.75f * std::max(keep, std::clamp(aux_present, 0.f, 1.f))));
        float x = speaker.x - group_gap;
        // A tool that steps aside in immersive fullscreen: it fades out within the first half of the way, so the row
        // closes up behind it without anything sliding over it.
        auto leaving = [&](float present, auto draw) {
            if (const float shown = std::clamp(present, 0.f, 1.f) * smooth01((keep - 0.5f) / 0.5f); shown > 0.01f) {
                Fade appear(p, shown);
                ui::Enabled there(ui, shown >= 0.5f, 1);
                draw(Rect{x - btn, cy - btn * 0.5f, btn, btn});
            }
            x -= step * std::clamp(present, 0.f, 1.f) * keep;
        };
        leaving(1.f, [&](Rect at) {
            if (ui.icon_button(ui.id("queue"), at, "list-music", 16, shell_.panel.kind() == SidePanel::Kind::queue, lyren::tr("Queue"))) {
                shell_.panel.toggle(SidePanel::Kind::queue);
            }
        });

        leaving(track ? comment_present : 0.f, [&](Rect at) {
            const bool on = shell_.comments_open(track->source, Subject::song, track->id, true);
            if (ui.icon_button(ui.id("comments"), at, "message-square", 16, on, lyren::tr("Comments"))) {
                shell_.toggle_comments(track->source, Subject::song, track->id, track->title + " · " + track->artist, track->cover, true);
            }
        });
        leaving(1.f, [&](Rect at) {
            play_mode_button(ui, ui.id("mode"), at, 16);
        });
        if (aux_present > 0.01f) {
            // The lyrics' translation and romanization, on the stage only: a click steps through them, a right click picks.
            Fade appear(p, std::clamp(aux_present, 0.f, 1.f));
            ui::Enabled there(ui, stage_shown >= 0.9f && aux_present >= 0.5f, 1);
            const Rect at{x - btn, cy - btn * 0.5f, btn, btn};
            const LyricAux aux = shell_.stage.aux();
            const bool on = (wants_translation(aux) && has_t) || (wants_romanization(aux) && has_r);
            const std::string_view tip = aux == LyricAux::both           ? lyren::tr("Translation & Romanization")
                                         : aux == LyricAux::romanization ? lyren::tr("Romanization")
                                         : aux == LyricAux::translation  ? lyren::tr("Translation")
                                                                         : lyren::tr("Secondary lyrics");
            const bool pick = ui.context_click(at);
            if (ui.icon_button(ui.id("translation"), at, "languages", 16, on, tip)) {
                shell_.stage.cycle_aux();
            }
            if (pick) {
                shell_.stage.aux_menu(ui, at);
            }
            x -= step * std::clamp(aux_present, 0.f, 1.f);
        }
        leaving(1.f, [&](Rect at) {
            // The lyrics on the desktop: a click turns them on and off, a right click picks how they show.
            auto &desktop = shell_.desktop;
            const bool pick = ui.context_click(at);
            if (ui.icon_button(ui.id("desktop-lyrics"), at, "captions", 16, desktop.enabled(), lyren::tr("Desktop lyrics"))) {
                desktop.set_enabled(!desktop.enabled());
            }
            if (pick) {
                std::vector<ui::MenuItem> menu;
                for (bool island : {false, true}) {
                    menu.push_back({.icon = island ? "panel-top" : "panel-bottom",
                                    .label = std::string(lyren::tr(island ? "Dynamic Island" : "Floating lyrics")),
                                    .action =
                                        [this, island] {
                                            shell_.desktop.set_island(island);
                                            shell_.desktop.set_enabled(true);
                                        },
                                    .checked = desktop.enabled() && desktop.is_island() == island});
                }
                if (desktop.enabled()) {
                    menu.push_back({"x", std::string(lyren::tr("Hide desktop lyrics")), [this] {
                                        shell_.desktop.set_enabled(false);
                                    }});
                }
                ui.open_menu(at.x, at.y - 6, std::move(menu));
            }
        });
        {
            // While on normal pages, an active sleep timer surfaces here (on the stage it sits in the left slot with its countdown).
            if (sleep_present > 0.01f) {
                Fade appear(p, std::clamp(sleep_present, 0.f, 1.f));
                ui::Enabled there(ui, sleep_here && sleep_present >= 0.5f, 1);
                const Rect at{x - btn, cy - btn * 0.5f, btn, btn};
                SmallText<64> tip_buf;
                std::string_view tip;
                if (smode == Playback::SleepMode::after_track) {
                    tip = lyren::tr("Sleep timer: after current song");
                } else if (smode == Playback::SleepMode::timed) {
                    const double rem_exact = playback_.sleep_remaining();
                    const int rem = rem_exact > 0.0 ? static_cast<int>(std::ceil(rem_exact)) : 0;
                    tip_buf = small_trf<64>("Sleep timer: {}", std::string_view(mmss(rem)));
                    tip = tip_buf;
                    if (ui.hovering(at) && rem > 0) {
                        const double until_next = rem_exact - static_cast<double>(rem - 1);
                        ui.wake(ui.now + std::clamp(until_next, 0.02, 1.0) + 0.008);
                    }
                } else {
                    tip = lyren::tr("Sleep timer");
                }
                if (ui.icon_button(ui.id("sleep-timer"), at, "clock", 16, sleep_active, tip)) {
                    open_sleep_menu(ui, at);
                }
            }
            x -= step * std::clamp(sleep_present, 0.f, 1.f) * keep;
        }
        if (has_quality) {
            const float avail = x - r.x;
            const std::string_view label = quality_label();
            const auto st = t.style(type::caption, t.text_dim, text::medium);
            constexpr float pad_x = 8.f;
            const float label_w = std::ceil(p.measure(label, st)) + pad_x * 2.f;
            const bool show_text = stage < 0.7f && label_w <= avail;
            const bool show_icon = !show_text && avail + 0.5f >= btn;
            const float shown = (show_text || show_icon) ? smooth01((keep - 0.5f) / 0.5f) : 0.f;
            if (shown > 0.01f) {
                Fade appear(p, shown);
                ui::Enabled there(ui, shown >= 0.5f, 1.f);
                if (show_text) {
                    const ui::Id qid = ui.id("audio-quality");
                    const Rect hit{x - label_w, cy - btn * 0.5f, label_w, btn};
                    const auto it = ui.interact(qid, hit);
                    if (it.hovered) {
                        ui.cursor = wl::Cursor::pointer;
                        if (!it.held) {
                            ui.tooltip(qid, hit, lyren::tr("Audio quality"));
                        }
                    }
                    const auto [hot, down] = ui.feel(qid, it);
                    const Rect box = hit.inset(down * 1.0f);
                    if (hot > 0.005f) {
                        p.rect(box, t.fill((1.25f + 0.65f * down) * hot), t.round(box.h));
                    }
                    auto lbl_st = st;
                    lbl_st.color = t.text_dim.mix(t.text, hot);
                    ui.label(box, label, lbl_st, Align::center);
                    if (it.clicked) {
                        open_quality_menu(ui, hit.x, hit.y - 6.f);
                    }
                } else {
                    const Rect at{x - btn, cy - btn * 0.5f, btn, btn};
                    const auto tip = small_format<64>("{}: {}", lyren::tr("Audio quality"), label);
                    if (ui.icon_button(ui.id("audio-quality"), at, "audio-lines", 16, false, tip)) {
                        open_quality_menu(ui, at.x, at.y - 6.f);
                    }
                }
            }
        }
    }

} // namespace lyren
