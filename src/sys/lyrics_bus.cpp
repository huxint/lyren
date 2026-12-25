#include "sys/lyrics_bus.hpp"

#include <systemd/sd-bus.h>

#include <chrono>
#include <cmath>
#include <inplace_vector>
#include <string_view>
#include <utility>

namespace lyren {

    int64_t monotonic_us_now() {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    }

    namespace {
        constexpr const char *obj_path = "/org/mpris/MediaPlayer2";
        constexpr const char *lyrics_iface = "lyren.Lyrics";

        const char *aux_name(LyricAux aux) {
            switch (aux) {
                case LyricAux::none:
                    return "none";
                case LyricAux::translation:
                    return "translation";
                case LyricAux::romanization:
                    return "romanization";
                case LyricAux::both:
                    return "both";
            }
            return "none";
        }

        const char *align_name(LyricAlign align) {
            return align == LyricAlign::left ? "left" : "center";
        }

        bool clock_diverged(const LyricsClock &prev, const LyricsClock &next, bool track_changed) {
            if (track_changed || prev.advancing != next.advancing || std::abs(prev.rate - next.rate) > 1e-4) {
                return true;
            }
            if (!next.advancing) {
                return std::abs(next.position_us - prev.position_us) > 25'000;
            }
            const double expected = static_cast<double>(prev.position_us) + static_cast<double>(next.monotonic_us - prev.monotonic_us) * prev.rate;
            return std::abs(static_cast<double>(next.position_us) - expected) > 80'000.0;
        }

        int append_lines(sd_bus_message *m, std::span<const LyricLine> lines) {
            int r = sd_bus_message_open_container(m, 'a', "(xsssa(uuuu))");
            for (const auto &line : lines) {
                if (r < 0) {
                    break;
                }
                const int64_t time_ms = static_cast<int64_t>(std::llround(line.time * 1000.0));
                if ((r = sd_bus_message_open_container(m, 'r', "xsssa(uuuu)")) < 0 ||
                    (r = sd_bus_message_append(m, "xsss", time_ms, line.text.c_str(), line.translation.c_str(), line.romanization.c_str())) < 0 ||
                    (r = sd_bus_message_open_container(m, 'a', "(uuuu)")) < 0) {
                    break;
                }
                for (const auto &w : line.words) {
                    if ((r = sd_bus_message_append(m, "(uuuu)", w.start_ms, w.duration_ms, w.from, w.to)) < 0) {
                        break;
                    }
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(m);
                }
                if (r >= 0) {
                    r = sd_bus_message_close_container(m);
                }
            }
            return r < 0 ? r : sd_bus_message_close_container(m);
        }

        int append_style(sd_bus_message *m, const LyricsBusState::Style &st) {
            int r = sd_bus_message_open_container(m, 'a', "{sv}");
            auto put = [&](const char *key, const char *type, auto value) {
                if (r >= 0) {
                    r = sd_bus_message_append(m, "{sv}", key, type, value);
                }
            };
            put("lines", "i", st.lines);
            put("align", "s", align_name(st.align));
            put("font_size", "d", st.font_size);
            put("font_family", "s", st.font_family.c_str());
            put("sung_color", "s", st.sung_color.c_str());
            put("text_color", "s", st.text_color.c_str());
            put("outline_color", "s", st.outline_color.c_str());
            put("accent_color", "s", st.accent_color.c_str());
            put("opacity", "d", st.opacity);
            put("auto_hide", "b", static_cast<int>(st.auto_hide));
            put("island_progress", "b", static_cast<int>(st.island_progress));
            put("island_translation", "b", static_cast<int>(st.island_translation));
            return r < 0 ? r : sd_bus_message_close_container(m);
        }

        int append_clock(sd_bus_message *m, const LyricsClock &c) {
            return sd_bus_message_append(m, "(bxdx)", static_cast<int>(c.advancing), c.position_us, c.rate, c.monotonic_us);
        }
    } // namespace

    struct LyricsBusCalls {
        static LyricsBus &self(void *u) {
            return *static_cast<LyricsBus *>(u);
        }

        static int set_enabled(sd_bus_message *m, void *u, sd_bus_error *) {
            int enabled = 0;
            if (int r = sd_bus_message_read(m, "b", &enabled); r < 0) {
                return r;
            }
            if (self(u).h_.set_enabled) {
                self(u).h_.set_enabled(enabled != 0);
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int set_mode(sd_bus_message *m, void *u, sd_bus_error *) {
            const char *mode = nullptr;
            if (int r = sd_bus_message_read(m, "s", &mode); r < 0) {
                return r;
            }
            if (mode && self(u).h_.set_island) {
                self(u).h_.set_island(std::string_view(mode) == "island");
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int cycle_aux(sd_bus_message *m, void *u, sd_bus_error *) {
            if (self(u).h_.cycle_aux) {
                self(u).h_.cycle_aux();
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int toggle_like(sd_bus_message *m, void *u, sd_bus_error *) {
            if (self(u).h_.toggle_like) {
                self(u).h_.toggle_like();
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int adjust_offset(sd_bus_message *m, void *u, sd_bus_error *) {
            int32_t delta_ms = 0;
            if (int r = sd_bus_message_read(m, "i", &delta_ms); r < 0) {
                return r;
            }
            if (self(u).h_.adjust_offset) {
                self(u).h_.adjust_offset(delta_ms);
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int show_window(sd_bus_message *m, void *u, sd_bus_error *) {
            if (self(u).h_.show_window) {
                self(u).h_.show_window();
            }
            return sd_bus_reply_method_return(m, "");
        }

        static int get(sd_bus *, const char *, const char *, const char *property, sd_bus_message *m, void *u, sd_bus_error *) {
            LyricsBus &b = self(u);
            const LyricsBusState &s = b.state_;
            const std::string_view p = property;
            if (p == "Enabled") {
                return sd_bus_message_append(m, "b", static_cast<int>(s.enabled));
            }
            if (p == "Mode") {
                return sd_bus_message_append(m, "s", s.island ? "island" : "floating");
            }
            if (p == "Aux") {
                return sd_bus_message_append(m, "s", aux_name(s.aux));
            }
            if (p == "Title") {
                return sd_bus_message_append(m, "s", s.title.c_str());
            }
            if (p == "Artist") {
                return sd_bus_message_append(m, "s", s.artist.c_str());
            }
            if (p == "Duration") {
                return sd_bus_message_append(m, "x", s.duration_us);
            }
            if (p == "Liked") {
                return sd_bus_message_append(m, "b", static_cast<int>(s.liked));
            }
            if (p == "CanLike") {
                return sd_bus_message_append(m, "b", static_cast<int>(s.can_like));
            }
            if (p == "Loading") {
                return sd_bus_message_append(m, "b", static_cast<int>(s.loading));
            }
            if (p == "OffsetMs") {
                return sd_bus_message_append(m, "i", s.offset_ms);
            }
            if (p == "Lines") {
                return append_lines(m, b.lines_);
            }
            if (p == "Style") {
                return append_style(m, s.style);
            }
            if (p == "Clock") {
                // While emitting PropertiesChanged, serialize the exact anchor we just committed;
                // only external Get/GetAll requests sample a fresh live clock.
                const LyricsClock c = !b.emitting_ && b.h_.live_clock ? b.h_.live_clock() : s.clock;
                return append_clock(m, c);
            }
            return sd_bus_message_append(m, "s", "");
        }

        static int on_name_has_owner(sd_bus_message *m, void *u, sd_bus_error *) {
            LyricsBus &b = self(u);
            b.check_slot_.reset();
            int has = 0;
            if (!sd_bus_message_is_method_error(m, nullptr)) {
                sd_bus_message_read(m, "b", &has);
            }
            b.set_presenter_state(has != 0, true);
            return 0;
        }
    };

    using LC = LyricsBusCalls;
    constexpr auto emits = SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE;

    static const sd_bus_vtable lyrics_vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD_WITH_NAMES("SetEnabled", "b", SD_BUS_PARAM(enabled), "", , LC::set_enabled, 0),
        SD_BUS_METHOD_WITH_NAMES("SetMode", "s", SD_BUS_PARAM(mode), "", , LC::set_mode, 0),
        SD_BUS_METHOD("CycleAux", "", "", LC::cycle_aux, 0),
        SD_BUS_METHOD("ToggleLike", "", "", LC::toggle_like, 0),
        SD_BUS_METHOD_WITH_NAMES("AdjustOffset", "i", SD_BUS_PARAM(delta_ms), "", , LC::adjust_offset, 0),
        SD_BUS_METHOD("ShowWindow", "", "", LC::show_window, 0),
        SD_BUS_PROPERTY("Enabled", "b", LC::get, 0, emits),
        SD_BUS_PROPERTY("Mode", "s", LC::get, 0, emits),
        SD_BUS_PROPERTY("Aux", "s", LC::get, 0, emits),
        SD_BUS_PROPERTY("Title", "s", LC::get, 0, emits),
        SD_BUS_PROPERTY("Artist", "s", LC::get, 0, emits),
        SD_BUS_PROPERTY("Duration", "x", LC::get, 0, emits),
        SD_BUS_PROPERTY("Liked", "b", LC::get, 0, emits),
        SD_BUS_PROPERTY("CanLike", "b", LC::get, 0, emits),
        SD_BUS_PROPERTY("Loading", "b", LC::get, 0, emits),
        SD_BUS_PROPERTY("OffsetMs", "i", LC::get, 0, emits),
        SD_BUS_PROPERTY("Lines", "a(xsssa(uuuu))", LC::get, 0, emits),
        SD_BUS_PROPERTY("Style", "a{sv}", LC::get, 0, emits),
        SD_BUS_PROPERTY("Clock", "(bxdx)", LC::get, 0, emits),
        SD_BUS_VTABLE_END,
    };

    std::unique_ptr<LyricsBus> LyricsBus::create(Bus &bus, Handlers h) {
        if (!bus.get()) {
            return nullptr;
        }
        std::unique_ptr<LyricsBus> lb(new LyricsBus(bus, std::move(h)));
        if (sd_bus_add_object_vtable(bus.get(), std::out_ptr(lb->slot_), obj_path, lyrics_iface, lyrics_vtable, lb.get()) < 0) {
            return nullptr;
        }
        lb->watcher_slot_ = bus.watch_owner(presenter_bus_name, [p = lb.get()](std::string_view, std::string_view new_owner) {
            p->check_slot_.reset();
            p->set_presenter_state(!new_owner.empty(), false);
        });
        if (sd_bus_call_method_async(bus.get(), std::out_ptr(lb->check_slot_), "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                                     LC::on_name_has_owner, lb.get(), "s", presenter_bus_name) < 0) {
            lb->presenter_pending_ = false;
        }
        bus.arm();
        return lb;
    }

    void LyricsBus::set_presenter_state(bool available, bool notify_always) {
        const bool was_pending = std::exchange(presenter_pending_, false);
        const bool changed = std::exchange(presenter_available_, available) != available;
        if ((changed || was_pending || notify_always) && h_.on_presenter_changed) {
            h_.on_presenter_changed(presenter_available_);
        }
    }

    void LyricsBus::update(const LyricsBusState &next, std::span<const LyricLine> lines) {
        std::inplace_vector<const char *, 14> changed;
        auto check = [&](bool differs, const char *prop) {
            if (differs) {
                changed.push_back(prop);
            }
        };
        const LyricsBusState &prev = state_;
        const bool track_changed = next.track_at != prev.track_at || next.title != prev.title || next.artist != prev.artist;
        check(next.enabled != prev.enabled, "Enabled");
        check(next.island != prev.island, "Mode");
        check(next.aux != prev.aux, "Aux");
        check(next.title != prev.title, "Title");
        check(next.artist != prev.artist, "Artist");
        check(next.duration_us != prev.duration_us, "Duration");
        check(next.liked != prev.liked, "Liked");
        check(next.can_like != prev.can_like, "CanLike");
        check(next.loading != prev.loading, "Loading");
        check(next.offset_ms != prev.offset_ms, "OffsetMs");

        const bool lines_changed = !lines_synced_ ? !lines.empty() : next.lyrics_serial != prev.lyrics_serial;
        check(lines_changed, "Lines");
        check(next.style != prev.style, "Style");
        const bool clk_changed = clock_diverged(prev.clock, next.clock, track_changed);
        check(clk_changed, "Clock");

        if (changed.empty()) {
            return;
        }
        const LyricsClock kept_clock = state_.clock;
        state_ = next;
        if (!clk_changed) {
            state_.clock = kept_clock;
        }
        if (lines_changed || !lines_synced_) {
            lines_.assign(lines.begin(), lines.end());
            lines_synced_ = true;
        }
        changed.push_back(nullptr);
        emitting_ = true;
        sd_bus_emit_properties_changed_strv(bus_.get(), obj_path, lyrics_iface, const_cast<char **>(changed.data()));
        emitting_ = false;
        bus_.arm();
    }

    void LyricsBus::sync_clock(const LyricsClock &clock) {
        state_.clock = clock;
        if (!bus_.get()) {
            return;
        }
        emitting_ = true;
        sd_bus_emit_properties_changed(bus_.get(), obj_path, lyrics_iface, "Clock", nullptr);
        emitting_ = false;
        bus_.arm();
    }

    void LyricsBus::check_clock(const LyricsClock &clock) {
        if (clock_diverged(state_.clock, clock, false)) {
            sync_clock(clock);
        }
    }

} // namespace lyren
