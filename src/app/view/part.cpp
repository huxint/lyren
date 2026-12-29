#include "app/view/part.hpp"

#include <algorithm>
#include <cmath>
#include <inplace_vector>
#include <numbers>
#include <utility>

#include "app/images.hpp"
#include "app/model/accounts.hpp"
#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "app/model/playback.hpp"
#include "app/view/account_dialog.hpp"
#include "app/view/dialogs.hpp"
#include "app/view/draw.hpp"
#include "app/view/pages.hpp"
#include "app/view/shell.hpp"
#include "core/i18n.hpp"
#include "local/local.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    namespace ease = ui::ease;
    namespace type = ui::type;

    namespace {
        // Track rows as the track list lays them out, in r below its header.
        void skeleton_rows(ui::Ui &ui, Rect r) {
            constexpr float row_h = 56;
            const TrackColumns head = track_columns(ui::cut_top(r, 38));
            const float radius = ui.theme().radius_s();
            for (int i = 0; r.y + static_cast<float>(i) * row_h < r.bottom(); ++i) {
                const float y = r.y + static_cast<float>(i) * row_h;
                // Each row its own lengths, so the list reads as text rather than as stripes.
                const float k = std::fmod(static_cast<float>(i) * 0.618f, 1.f);
                ui.skeleton({head.index.x + 14, y + 23, 12, 10}, 5);
                ui.skeleton({head.title.x, y + 8, 40, 40}, radius);
                const float tw = head.title.w - 62;
                ui.skeleton({head.title.x + 54, y + 13, tw * (0.4f + 0.3f * k), 12}, 6);
                ui.skeleton({head.title.x + 54, y + 33, tw * (0.22f + 0.18f * (1 - k)), 10}, 5);
                if (head.album.w > 0) {
                    ui.skeleton({head.album.x, y + 23, head.album.w * (0.35f + 0.3f * k), 10}, 5);
                }
                ui.skeleton({head.duration.right() - 32, y + 23, 32, 10}, 5);
            }
        }

        // Cards as the card grid lays them out from r's top-left; round ones are artists and listeners.
        void skeleton_cards(ui::Ui &ui, Rect r, bool round) {
            const float min_w = round ? CardGrid::round_min_w : CardGrid::min_w, gap = CardGrid::gap;
            const int cols = CardGrid::columns(r.w, min_w);
            const float cw = (r.w + gap) / static_cast<float>(cols) - gap, ch = cw + CardGrid::caption;
            for (int i = 0; r.y + static_cast<float>(i / cols) * (ch + gap) < r.bottom(); ++i) {
                const Rect c{r.x + static_cast<float>(i % cols) * (cw + gap), r.y + static_cast<float>(i / cols) * (ch + gap), cw, ch};
                const float k = std::fmod(static_cast<float>(i) * 0.618f, 1.f), tw = cw * (0.5f + 0.35f * k);
                ui.skeleton({c.x, c.y, cw, cw}, round ? cw / 2 : ui.theme().radius);
                ui.skeleton({round ? c.x + (cw - tw) / 2 : c.x, c.y + cw + 14, tw, 12}, 6);
                ui.skeleton({round ? c.x + (cw - tw * 0.6f) / 2 : c.x, c.y + cw + 35, tw * 0.6f, 10}, 5);
            }
        }
    } // namespace

    Part::Part(Shell &shell)
    : shell_(shell),
      env_(shell.env),
      images_(shell.images),
      pins_(shell.pins),
      playback_(shell.playback),
      library_(shell.library),
      social_(shell.social),
      comments_(shell.comments),
      browser_(shell.browser),
      accounts_(shell.accounts),
      local_playlists_(shell.local_playlists) {}

    Provider &Part::provider() const {
        return env_.provider(browser_.active(), browser_.active_key().instance);
    }

    LibraryShelf &Part::shelf() const {
        return library_.shelf(browser_.active(), browser_.active_key().instance);
    }

    bool Part::signed_in() const {
        return env_.signed_in(browser_.active(), browser_.active_key().instance);
    }

    bool Part::has_local_tracks() const {
        return env_.local != nullptr && !env_.local->empty();
    }

    bool Part::has_album(const Track &track) const {
        if (track.source == Source::local && env_.local) {
            return env_.local->album_card_for_track(track.id) != nullptr;
        }
        return !track.album_id.empty();
    }

    Card Part::album_card(const Track &track) const {
        if (track.source == Source::local && env_.local) {
            if (const Card *live = env_.local->album_card_for_track(track.id)) {
                return *live;
            }
            return {};
        }
        return Card{
            .kind = CardKind::album,
            .source = track.source,
            .instance = track.instance,
            .id = track.album_id,
            .title = track.album,
            .subtitle = track.artist,
            .cover = track.cover,
        };
    }

    ui::Id Part::scroll_id(ui::Ui &ui, std::string_view name) const {
        return ui::sub_id(ui.id(name), browser_.route().serial);
    }

    void Part::cover(ui::Ui &ui, Rect r, std::string_view url, float radius, std::string_view placeholder) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const int px = Images::tier(r.w * p.scale());
        const auto &e = images_.get(url, static_cast<uint32_t>(px));
        const float shown = e.ready ? ui.progress(e.ready_at, 320, ease::standard) : 0;
        if (shown < 1) {
            if (!url.empty() && !e.failed) {
                // Shimmer while a cover is in flight, then dissolve cleanly into the decoded art without flashing the
                // empty-cover icon.
                Fade fade(p, 1 - shown);
                ui.skeleton(r, radius);
            } else {
                p.rect(r, t.fill(1.4f), radius);
                if (!placeholder.empty() && std::min(r.w, r.h) >= 18) {
                    const float s = std::max(12.f, std::round(std::min(r.w, r.h) * 0.36f));
                    p.icon(placeholder, ui::center(r, s, s), t.text_dim.with_alpha(0.68f));
                }
            }
        }
        if (e.ready) {
            Fade fade(p, shown);
            p.image(r, e.tex, radius);
            p.rect(r, {}, radius, t.surface_edge(0.85f), 1);
        }
    }

    void Part::source_face(ui::Ui &ui, Rect r, Source source, std::optional<std::string_view> avatar) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const std::string_view logo = platform(source).logo;
        if (!avatar) {
            p.rect(r, t.fill(1.5f), r.w / 2);
            const float s = std::round(r.w * 0.5f);
            p.icon(logo, ui::center(r, s, s), t.text_dim);
            return;
        }
        cover(ui, r, *avatar, r.w / 2, "user");
        const float s = std::round(r.w * 0.4f);
        const Rect mark{r.right() - s + 3, r.bottom() - s + 3, s, s};
        p.rect(mark.inset(-2), t.elevated, s / 2 + 2);
        p.icon(logo, mark, t.text_dim);
    }

    float Part::cover_hue(std::string_view url, float size) {
        const auto &e = images_.get(url, static_cast<uint32_t>(Images::tier(size)));
        return e.ready ? e.hue : e.failed ? -1 : -2;
    }

    void Part::empty(ui::Ui &ui, Rect r, std::string_view icon, std::string_view title, std::string_view detail) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const Rect c = ui::center(r, std::min(r.w, 520.f), detail.empty() ? 92.f : 116.f);
        const Rect disc{c.x + (c.w - 48) / 2, c.y, 48, 48};
        p.rect(disc, t.fill(), 24);
        p.icon(icon, ui::center(disc, 20, 20), t.text_dim);
        ui.label({c.x, disc.bottom() + 16, c.w, 22}, title, t.style(type::lead, t.text, text::medium), Align::center);
        if (!detail.empty()) {
            ui.label({c.x, disc.bottom() + 42, c.w, 20}, detail, t.style(type::label, t.text_dim), Align::center);
        }
    }

    bool Part::page_status(ui::Ui &ui, Rect r, bool loading, std::string_view error, bool needs_login, Placeholder look) {
        const auto &t = ui.theme();
        if (needs_login) {
            const Rect c = ui::center(r, std::min(r.w, 360.f), 168);
            const auto &key = browser_.active_key();
            const bool is_subsonic = key.source == Source::subsonic;
            empty(ui, {c.x, c.y, c.w, 116}, is_subsonic ? "source-subsonic" : "user", lyren::tr(is_subsonic ? "Connect your Subsonic server" : "Sign in to use this page"),
                  lyren::tr(env_.source_name(key)));
            const bool qr = provider().capabilities.qr_login;
            const auto label = lyren::tr(qr ? "Scan to sign in" : is_subsonic ? "Connect server" : "Connect account");
            const float bw = ui.button_width(label, true);
            if (ui.button(ui.id("page-login"), {c.x + (c.w - bw) / 2, c.bottom() - ui::control::large, bw, ui::control::large}, label, ui::ButtonKind::primary,
                          qr ? "qr-code" : "link")) {
                shell_.account.open(ui);
                accounts_.begin(key);
            }
            return true;
        }
        if (loading) {
            ui.push_clip(r);
            switch (look) {
                case Placeholder::spinner:
                    ui.spinner(ui::center(r, 24, 24), t.text_dim, 2);
                    break;
                case Placeholder::rows:
                    skeleton_rows(ui, r);
                    break;
                case Placeholder::cards:
                case Placeholder::faces:
                    skeleton_cards(ui, r, look == Placeholder::faces);
                    break;
            }
            ui.pop_clip();
            return true;
        }
        if (!error.empty()) {
            empty(ui, r, "cloud-off", lyren::tr("Could not load this"), lyren::tr(error));
            return true;
        }
        return false;
    }

    float Part::heart_size(ui::Ui &ui, const Track &track, float size) const {
        const float motion = ui.theme().motion;
        if (motion == 0) {
            return size;
        }
        const float k = static_cast<float>(ui.now - library_.liked_at(track)) / (0.45f * motion);
        if (!(k >= 0 && k < 1)) {
            return size;
        }
        ui.keep_animating();
        // Up past its size and back, then a little under it.
        const float pi = std::numbers::pi_v<float>;
        return size * (k < 0.55f ? 1 + 0.32f * std::sin(pi * k / 0.55f) : 1 - 0.06f * std::sin(pi * (k - 0.55f) / 0.45f));
    }

    bool Part::heart(ui::Ui &ui, ui::Id id, Rect r, const Track &track, float size, std::optional<Track> *deferred) {
        if (!provider(track).capabilities.likes) {
            return false;
        }
        const bool liked = library_.liked(track);
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto it = ui.interact(id, r);
        if (it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        const auto [hot, down] = ui.feel(id, it);
        if (hot > 0) {
            const Rect bg = r.inset(down * 1.5f);
            p.rect(bg, t.fill((1.25f + 0.65f * down) * hot), t.round(std::min(bg.w, bg.h)));
        }
        const float zoom = (heart_size(ui, track, size) - down * 1.2f) / size;
        p.set_zoom(zoom, r.x + r.w / 2, r.y + r.h / 2);
        p.icon(liked ? "heart-fill" : "heart", ui::center(r, size, size), liked ? t.accent : t.text_dim.mix(t.text, hot));
        p.set_zoom(1);
        if (it.hovered && !it.held) {
            ui.tooltip(id, r, lyren::tr(liked ? "Unlike" : "Like"));
        }
        if (it.clicked) {
            if (deferred) {
                *deferred = track;
            } else {
                library_.toggle_like(track);
            }
        }
        return true;
    }

    void Part::live_equalizer(ui::Ui &ui, ui::Id id, Rect r, ui::Color color) {
        auto &p = ui.painter();
        const Rect vis = ui::intersect(r, ui.clip());
        if (vis.w <= 0.f || vis.h <= 0.f || color.a * p.alpha() <= 1.f / 512.f) {
            return;
        }
        const auto &t = ui.theme();
        const bool active = playback_.playing() && t.motion > 0;
        const float w = r.w / 5.f, live = ui.anim(id, active ? 1.f : 0.f, 300);
        const auto *lv = live > 0.f ? &playback_.levels(ui.now) : nullptr;
        constexpr float tau = 2 * std::numbers::pi_v<float>;
        constexpr std::array<float, 3> rate{1.35f, 1.85f, 1.6f}, phase{0.f, 0.37f, 0.71f}, arch{0.88f, 1.f, 0.84f};
        for (size_t i = 0; i < 3; ++i) {
            float drive = 0.f;
            if (lv) {
                const float breath = 0.14f + 0.10f * (0.5f + 0.5f * std::sin(tau * (static_cast<float>(std::fmod(ui.now * rate[i], 1.0)) + phase[i])));
                const float energy = lv->band(i);
                drive = std::clamp(breath * (1.f - 0.65f * energy) + energy * arch[i], 0.f, 1.f);
            }
            const float h = std::max(w, r.h * (0.22f + 0.78f * drive * live));
            p.rect({r.x + w * static_cast<float>(2 * i), r.bottom() - h, w, h}, color, w * 0.5f);
        }
        if (active && live >= 1.f) {
            ui.wake(ui.now + 0.033);
        }
    }

    bool Part::card(ui::Ui &ui, ui::Id id, Rect r, const Card &c, bool round, bool *play_clicked) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const bool playable = !round && play_clicked != nullptr && (c.kind == CardKind::playlist || c.kind == CardKind::album);
        const bool loading_card = playable && shell_.pages.is_card_loading(c);
        const ui::Id play_id = ui::sub_id(id, 0x91);
        const Rect play_base{r.x + r.w - 44.f, r.y + r.w - 44.f, 34.f, 34.f};
        const ui::Interaction play_it = playable ? ui.interact(play_id, play_base) : ui::Interaction{};
        const auto it = ui.interact(id, r);
        if (it.hovered || play_it.hovered) {
            ui.cursor = wl::Cursor::pointer;
        }
        ui::Interaction visual_it = it;
        visual_it.hovered |= play_it.hovered;
        const auto [hot, down] = ui.feel(id, visual_it, ui::pace::steady);
        const Rect cov = Rect{r.x, r.y - 2 * hot, r.w, r.w}.inset(down * 1.5f);
        const float radius = round ? cov.w / 2 : t.radius;
        const std::string_view placeholder = round                                                                                 ? "user"
                                             : c.kind == CardKind::album                                                           ? "disc-album"
                                             : !c.id.empty() && same(c, std::as_const(library_).shelf(c.source, c.instance).liked) ? "heart-fill"
                                                                                                                                   : "list-music";
        cover(ui, cov, c.cover, radius, placeholder);
        if (const float disc_a = loading_card ? 1.f : hot; disc_a > 0 && !round && playable) {
            // A quiet shade gathers under the play disc, which glides into place and accepts direct playback clicks.
            p.gradient({cov.x, cov.y + cov.h * 0.52f, cov.w, cov.h * 0.48f}, {0, 0, 0, 0}, {0, 0, 0, 0.28f * disc_a}, radius);
            const auto [phot, pdown] = ui.feel(play_id, play_it);
            const Rect b = Rect{cov.right() - 44.f, cov.bottom() - 44.f + 5.f * (1.f - disc_a), 34.f, 34.f}.inset(-1.2f * phot + 1.5f * pdown);
            p.rect(b, t.accent.mix(white, 0.08f * phot).with_alpha(disc_a), b.w * 0.5f);
            if (loading_card) {
                ui.spinner(ui::center(b, 14.f, 14.f), t.on_accent().with_alpha(disc_a), 2.f);
            } else {
                p.icon("play-fill", ui::center(b, 14.f, 14.f), t.on_accent().with_alpha(disc_a));
            }
            if (!loading_card && play_it.hovered && !play_it.held) {
                ui.tooltip(play_id, b, lyren::tr("Play"));
            }
        }
        const auto title_st = t.style(type::body, t.text, text::medium);
        const auto sub_st = t.style(type::caption, t.text_dim);
        const float title_y = r.y + r.w + 9.f;
        float sub_y = title_y + 21.f;
        if (round) {
            ui.label({r.x, title_y, r.w, 20.f}, c.title, title_st, Align::center);
        } else {
            const float lh = std::max(18.f, std::ceil(title_st.size * 1.28f));
            const auto &shaped = p.shape(c.title, title_st);
            card_wrap_.clear();
            if (shaped.width * title_st.size > r.w) {
                p.wrap_into(card_wrap_, c.title, title_st.size, r.w, title_st.features);
            }
            if (card_wrap_.size() <= 1) {
                p.text_in_shaped({r.x, title_y, r.w, lh}, c.title, shaped, title_st, Align::left);
                sub_y = title_y + lh + 2.f;
            } else {
                ui.label({r.x, title_y, r.w, lh}, card_wrap_[0], title_st, Align::left);
                // Pass the remaining tail into line 2 so ui.label appends an ellipsis cleanly if the title spans 3+ lines.
                const std::string_view line2 =
                    card_wrap_.size() > 2 ? std::string_view(card_wrap_[1].data(), static_cast<size_t>((c.title.data() + c.title.size()) - card_wrap_[1].data())) : card_wrap_[1];
                ui.label({r.x, title_y + lh, r.w, lh}, line2, title_st, Align::left);
                sub_y = title_y + lh * 2.f + 2.f;
            }
        }
        const Align align = round ? Align::center : Align::left;
        if (c.count_kind == Card::Count::none) {
            ui.label({r.x, sub_y, r.w, 18.f}, c.subtitle, sub_st, align);
        } else {
            ui.label({r.x, sub_y, r.w, 18.f}, card_subtitle_text(c), sub_st, align);
        }
        if (it.right_clicked || play_it.right_clicked) {
            shell_.dialogs.link_menu(ui, play_it.right_clicked ? play_it.px : it.px, play_it.right_clicked ? play_it.py : it.py, c);
        }
        if (playable && play_it.clicked) {
            if (loading_card) {
                return false;
            }
            *play_clicked = true;
            return true;
        }
        return it.clicked;
    }

    int Part::card_grid(ui::Ui &ui, Rect r, ui::Id id, std::span<const Card> cards, bool round, double since, bool *play_clicked) {
        if (play_clicked) {
            *play_clicked = false;
        }
        const CardGrid g(ui, id, r.w, round ? CardGrid::round_min_w : CardGrid::min_w);
        const Rect clip = ui.clip();
        const float step = g.ch + CardGrid::gap;
        const auto ucols = static_cast<size_t>(g.cols);
        size_t first = 0, limit = cards.size();
        if (step > 0) {
            const float margin = g.reflowing ? clip.h * 2.f : clip.h;
            const int r0 = std::max(0, static_cast<int>(std::floor((clip.y - margin - r.y) / step)));
            const int r1 = std::max(0, static_cast<int>(std::ceil((clip.bottom() + margin - r.y) / step)) + 1);
            first = std::min(cards.size(), static_cast<size_t>(r0) * ucols);
            limit = std::min(cards.size(), static_cast<size_t>(r1) * ucols);
        }
        int clicked = -1, shown = 0;
        std::inplace_vector<ui::Id, 64> seen_ids;
        ui.push_id(id);
        for (size_t i = first; i < limit; ++i) {
            const ui::Id base = item_id(ui, cards[i]);
            uint64_t occ = 0;
            for (ui::Id s : seen_ids) {
                if (s == base) {
                    ++occ;
                }
            }
            if (seen_ids.size() < seen_ids.capacity()) {
                seen_ids.push_back(base);
            }
            const ui::Id item = occ == 0 ? base : ui::sub_id(base, occ);
            Rect c = g.cell(r.x, r.y, i, item);
            if (c.bottom() < clip.y || c.y > clip.bottom()) {
                if (c.bottom() >= clip.y - clip.h && c.y <= clip.bottom() + clip.h) {
                    images_.prefetch(cards[i].cover, static_cast<uint32_t>(Images::tier(c.w * ui.painter().scale())));
                }
                continue;
            }
            const float a = ui.cascade(since, shown++, ui::pace::arrive);
            Fade fade(ui.painter(), a);
            c.y += (1 - a) * 8;
            if (card(ui, item, c, cards[i], round, play_clicked)) {
                clicked = static_cast<int>(i);
            }
        }
        ui.pop_id();
        return clicked;
    }

    double Part::seek_bar(ui::Ui &ui, ui::Id id, Rect row, SeekState &state) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto clock = playback_.timeline();
        const double duration = clock.duration(), position = playback_.position(), song_time = clock.to_song(position);
        const bool seekable = playback_.current() != nullptr && duration > 0;
        if (!seekable) {
            state.dragging = false;
        }
        const auto whole = mmss(duration);
        const auto time_st = t.style(type::micro, t.faint(), text::tabular_nums);
        const float clock_w = std::ceil(std::max(p.measure(whole, time_st), p.measure("0:00", time_st))) + 2.f;
        Rect bar = row;
        const Rect elapsed_r = ui::cut_left(bar, clock_w);
        const Rect total_r = ui::cut_right(bar, clock_w);
        bar = bar.inset(8.f, 0.f);

        const auto [from, to] = clock.playable_span();
        ui::Interaction pit;
        {
            ui::Enabled possible(ui, seekable, 1);
            pit = ui.interact(id, bar);
        }
        const float pointer = bar.w > 0 ? (pit.drag_x - bar.x) / bar.w : 0.f;
        if (pit.pressed) {
            state.dragging = pit.px >= bar.x + bar.w * from && pit.px <= bar.x + bar.w * to;
        }
        state.dragging &= pit.held || pit.released;
        if (state.dragging) {
            state.value = std::clamp(pointer, from, to);
        }
        const bool released = state.dragging && pit.released;
        if (released) {
            state.dragging = false;
            playback_.seek(state.value * duration);
        }
        const bool reaching = pit.hovered || pit.held;
        if (reaching) {
            ui.cursor = wl::Cursor::pointer;
        }
        const float hot = ui.anim(ui::sub_id(id, 1), reaching ? 1.f : 0.f, ui::pace::quick);
        const bool held = state.dragging || released;
        const bool direct = !pit.pressed && held;
        const float value = ui.spring(ui::sub_id(id, 2), held ? state.value : clock.progress(position), direct ? 0.f : 200.f);
        const float track_h = 2.5f + 1.f * hot;
        const float cy = bar.y + bar.h * 0.5f;
        p.rect({bar.x, cy - track_h * 0.5f, bar.w, track_h}, t.text.with_alpha(0.14f), track_h * 0.5f);
        const float fill_x = bar.x + bar.w * from;
        const float fill_w = std::clamp(bar.w * (value - from), 0.f, std::max(0.f, bar.w * (to - from)));
        if (fill_w > 0) {
            p.rect({fill_x, cy - track_h * 0.5f, fill_w, track_h}, t.accent, track_h * 0.5f);
        }
        if (seekable && hot > 0.01f) {
            const float dot = 6.f + 2.f * hot;
            p.rect({fill_x + fill_w - dot * 0.5f, cy - dot * 0.5f, dot, dot}, t.accent.mix(white, 0.5f * hot), dot * 0.5f);
        }
        const double song = held ? state.value * duration : song_time;
        ui.label(elapsed_r, mmss(song), time_st);
        ui.label(total_r, whole, time_st, Align::right);
        if (playback_.playing() && duration > 0) {
            const double next_wake = std::min(duration / std::max(bar.w, 1.f), 1.0 - std::fmod(song, 1.0));
            ui.wake(ui.now + std::max(playback_.wall_seconds(next_wake), 0.05));
        }
        return song;
    }

    void Part::play_mode_button(ui::Ui &ui, ui::Id id, Rect r, float icon_size) {
        static constexpr std::array<std::string_view, 3> icons{"repeat", "repeat-1", "shuffle"};
        static constexpr std::array<std::string_view, 3> names{"Repeat all", "Repeat one", "Shuffle"};
        const bool radio = playback_.radio();
        ui::Enabled live(ui, !radio);
        const auto mode = static_cast<size_t>(playback_.mode());
        if (ui.icon_button(id, r, icons[mode], icon_size, !radio && playback_.mode() != PlayMode::list, lyren::tr(names[mode]))) {
            const size_t next = (mode + 1) % icons.size();
            playback_.set_mode(static_cast<PlayMode>(next));
            ui.tooltip(id, r, lyren::tr(names[next]), true);
        }
    }

    static std::vector<ui::MenuItem> make_artist_items(Browser &browser, Source source, std::string_view instance, std::span<const ArtistRef> artists) {
        std::vector<ui::MenuItem> pick;
        pick.reserve(artists.size());
        for (const auto &a : artists) {
            pick.push_back({"mic-vocal", a.name, [&browser, source, inst = std::string(instance), a] {
                                browser.open(Page::artist, {.kind = CardKind::artist, .source = source, .instance = inst, .id = a.id, .title = a.name});
                            }});
        }
        return pick;
    }

    std::optional<ui::MenuItem> Part::view_artist_item(const Track &track) {
        std::inplace_vector<ArtistRef, 8> list;
        for_each_track_artist(track, [&](std::string_view id, std::string_view name) {
            if (!id.empty() && list.size() < list.capacity()) {
                list.emplace_back(std::string(id), std::string(name));
            }
        });
        if (list.empty()) {
            return std::nullopt;
        }
        auto pick = make_artist_items(browser_, track.source, track.instance, list);
        if (pick.size() == 1) {
            return ui::MenuItem{"mic-vocal", std::string(lyren::tr("View artist")), std::move(pick[0].action)};
        }
        return ui::MenuItem{.icon = "mic-vocal", .label = std::string(lyren::tr("View artist")), .children = std::move(pick)};
    }

    void Part::open_artist_menu(ui::Ui &ui, float x, float y, Source source, std::string_view instance, std::span<const ArtistRef> artists) {
        if (artists.empty()) {
            return;
        }
        if (artists.size() == 1) {
            browser_.open(Page::artist, {.kind = CardKind::artist, .source = source, .instance = std::string(instance), .id = artists[0].id, .title = artists[0].name});
            return;
        }
        ui.open_menu(x, y, make_artist_items(browser_, source, instance, artists));
    }

} // namespace lyren
