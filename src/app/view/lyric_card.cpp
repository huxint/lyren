#include "app/view/stage.hpp"

#include <cmath>
#include <utility>

#include "app/images.hpp"
#include "app/model/playback.hpp"
#include "app/view/draw.hpp"
#include "app/view/shell.hpp"
#include "sys/paths.hpp"

namespace lyren {

    using ui::Rect;
    using ui::TextStyle;

    struct Stage::LyricCard {
        static constexpr float width = 440, pad = 36, content_w = width - 2 * pad;
        struct Row {
            std::string text;
            TextStyle style;
            float baseline;
        };
        struct Art {
            Images::Lookup cover;
            const Images::Entry &blur;
        };
        std::string title, subtitle, meta, cover;
        ui::Color accent;
        std::vector<Row> rows;
        float lyrics_end = pad + content_w + 30;
        uint64_t revision;
        bool done = false;

        LyricCard(ui::Painter &p, const Track &track, const Stage &stage)
        : title(track.title),
          subtitle(track.artist.empty() ? title : title + " · " + track.artist),
          meta(track.album.empty()    ? track.artist
               : track.artist.empty() ? track.album
                                      : track.artist + " · " + track.album),
          cover(track.cover),
          accent(stage.shell_.stage_theme().accent),
          revision(stage.selection_revision_) {
            std::vector<std::string_view> wrapped;
            auto append = [&](std::string_view line, TextStyle style, float leading) {
                wrapped.clear();
                p.wrap_into(wrapped, line, style.size, content_w, style.features, true);
                for (auto row : wrapped) {
                    rows.emplace_back(std::string(row), style, lyrics_end + leading * 0.72f);
                    lyrics_end += leading;
                }
            };
            for (size_t i : stage.selected_) {
                const auto &line = stage.playback_.lyrics()[i];
                append(line.text, {.size = 21, .color = white.with_alpha(0.95f), .features = text::semibold | text::lyrics}, 32);
                if (wants_romanization(stage.aux_) && !line.romanization.empty()) {
                    append(line.romanization, {.size = 12.5f, .color = white.with_alpha(0.50f), .features = text::lyrics}, 19);
                }
                if (wants_translation(stage.aux_) && !line.translation.empty()) {
                    append(line.translation, {.size = 14.5f, .color = white.with_alpha(0.68f), .features = text::lyrics}, 22);
                }
                lyrics_end += 14;
            }
            lyrics_end -= 14;
        }

        float height() const {
            return std::ceil(lyrics_end + 125);
        }

        Art artwork(Images &images) const {
            return {images.cover(cover, 512), images.get(cover, 128, true)};
        }

        void draw(ui::Painter &p, Rect box, float corner_radius, const Art &art) const {
            const float s = box.w / width;
            auto sc = [&](float v) {
                return v * s;
            };
            const ui::Color bg = ui::Color{0.045f, 0.045f, 0.055f, 1.f}.mix(accent, 0.07f);
            p.push_clip(box);
            p.rect(box, bg, corner_radius);
            if (art.blur.ready) {
                {
                    Fade f(p, 0.22f);
                    p.image(box, art.blur.tex, corner_radius, white, cover_uv(1.f, box.w / std::max(box.h, 1.f)));
                }
                p.gradient(box, bg.with_alpha(0.24f), bg.with_alpha(0.84f), corner_radius);
            }

            const float x = box.x + sc(pad), cw = sc(content_w), cov_r = sc(12.f);
            const Rect cov{x, box.y + sc(pad), cw, cw};
            p.shadow({cov.x, cov.y + sc(10.f), cov.w, cov.h}, cov_r, sc(32.f), {0, 0, 0, 0.45f});
            if (art.cover.image.ready) {
                p.image(cov, art.cover.image.tex, cov_r);
            } else {
                p.rect(cov, white.with_alpha(0.06f), cov_r);
                p.icon("music", ui::center(cov, sc(56.f), sc(56.f)), white.with_alpha(0.35f));
            }
            p.rect(cov, {}, cov_r, white.with_alpha(0.10f), 1.f);

            for (const Row &row : rows) {
                auto style = row.style;
                style.size *= s;
                p.text(x, box.y + sc(row.baseline), row.text, style, cw);
            }
            float y = box.y + sc(lyrics_end + 28.f);
            p.rect({x, y, cw, 1.f}, white.with_alpha(0.11f));
            y += 1.f + sc(20.f);

            const float title_h = sc(24.f), meta_h = sc(20.f);
            p.text_in({x, y, cw, title_h}, title, {.size = sc(16.f), .color = white.with_alpha(0.95f), .features = text::semibold});
            y += title_h;

            const TextStyle brand_st{.size = sc(11.5f), .color = white.with_alpha(0.35f), .features = text::medium};
            const float brand_text_w = p.measure("Lyren", brand_st), icon_sz = sc(13.f), brand_w = icon_sz + sc(5.f) + brand_text_w;
            p.icon("lyren", {x + cw - brand_w, y + (meta_h - icon_sz) / 2, icon_sz, icon_sz}, white.with_alpha(0.35f));
            p.text_in({x + cw - brand_text_w, y, brand_text_w + 1, meta_h}, "Lyren", brand_st);

            p.text_in({x, y, std::max(0.f, cw - brand_w - sc(16.f)), meta_h}, meta, {.size = sc(13.f), .color = white.with_alpha(0.58f)});
            p.pop_clip();
        }
    };

    void Stage::show_lyric_card(ui::Ui &ui) {
        const Track *track = playback_.current();
        if (!track || selected_.empty() || layout_serial_ != playback_.lyrics_serial()) {
            return;
        }
        auto card = std::make_shared<LyricCard>(ui.painter(), *track, *this);
        ui.open_modal(420, 560, [this, card](ui::Ui &u, Rect r) {
            if (card->done) {
                u.close_modal();
            }
            auto &p = u.painter();
            const auto &t = u.theme();
            dialog_title(u, r, lyren::tr("Lyric card"), card->subtitle);
            p.rect({r.x, r.y + 58, r.w, 1}, t.line(0.8f));

            const float modal_w = std::min(420.f, u.width - 40);
            const float preview_w = std::min(340.f, modal_w - 68);
            const float preview_h = std::ceil(card->height() * (preview_w / LyricCard::width));
            const float chrome_h = 70.f + 56.f + 48.f;
            u.resize_modal(modal_w, std::clamp(chrome_h + preview_h + 12.f, 320.f, std::max(320.f, u.height - 64)));

            const auto art = card->artwork(images_);
            const bool loading = art.cover.loading || (!art.blur.ready && !art.blur.failed);

            const Rect view{r.x, r.y + 70, r.w, std::max(80.f, r.h - 70 - 56)};
            const float draw_w = std::min(preview_w, std::max(160.f, view.w - 14));
            const float draw_h = std::ceil(card->height() * (draw_w / LyricCard::width));
            const float off = u.begin_scroll(u.id("lyric-card-preview"), view, draw_h + 8);
            const Rect box{std::round(view.x + std::max(0.f, (view.w - (draw_h + 8 > view.h ? 10.f : 0.f) - draw_w) / 2)), std::round(view.y + 4 - off), draw_w, draw_h};
            p.shadow({box.x, box.y + 6, box.w, box.h}, t.radius_l(), 24, t.shadow.with_alpha(0.55f));
            card->draw(p, box, t.radius_l(), art);
            if (loading) {
                const float s = box.w / LyricCard::width;
                const Rect cov_r{box.x + LyricCard::pad * s, box.y + LyricCard::pad * s, LyricCard::content_w * s, LyricCard::content_w * s};
                u.spinner(ui::center(cov_r, 24, 24), white.with_alpha(0.65f), 2);
            }
            p.rect(box, {}, t.radius_l(), t.surface_edge(1.4f), 1);
            u.end_scroll();

            const auto copy_lbl = lyren::tr("Copy image"), save_lbl = lyren::tr("Save image");
            const float bh = ui::control::large, by = r.bottom() - bh;
            const float copy_w = std::max(108.f, u.button_width(copy_lbl, true));
            const float save_w = std::max(108.f, u.button_width(save_lbl, true));
            const Rect copy_r{r.right() - copy_w, by, copy_w, bh};
            const Rect save_r{copy_r.x - save_w - 8, by, save_w, bh};
            ui::Enabled ready(u, u.modal_open() && !loading && !exporting_);
            if (u.button(u.id("lyric-card-save"), save_r, save_lbl, ui::ButtonKind::secondary, "download")) {
                export_lyric_card(card, false, 0);
            }
            if (u.button(u.id("lyric-card-copy"), copy_r, copy_lbl, ui::ButtonKind::primary, "copy")) {
                export_lyric_card(card, true, shell_.window.input_serial());
            }
        });
    }

    void Stage::export_lyric_card(std::shared_ptr<LyricCard> card, bool copy, uint32_t serial) {
        if (std::exchange(exporting_, true)) {
            return;
        }
        const std::weak_ptr<int> alive = life_;
        env_.loop.defer([this, alive, card = std::move(card), copy, serial] {
            if (alive.expired()) {
                return;
            }
            const float logical_h = card->height();
            const float export_scale = std::min(2.f, 4096.f / std::max(LyricCard::width, logical_h));
            const uint32_t bw = std::max(1u, static_cast<uint32_t>(std::lround(LyricCard::width * export_scale)));
            const uint32_t bh = std::max(1u, static_cast<uint32_t>(std::lround(logical_h * export_scale)));
            const auto art = card->artwork(images_);
            auto img = shell_.window.render_offscreen(bw, bh, export_scale, [&](ui::Painter &p) {
                const Rect canvas{0, 0, static_cast<float>(bw) / export_scale, static_cast<float>(bh) / export_scale};
                card->draw(p, canvas, 0.f, art);
            });
            if (!img.data) {
                exporting_ = false;
                env_.notify(std::string(lyren::tr(copy ? "Could not copy image" : "Could not save image")), "triangle-alert", true);
                return;
            }
            Loop *loop = &env_.loop;
            export_thread_ = std::jthread([this, loop, alive, card, img = std::move(img), copy, serial]() mutable {
                std::string result = gfx::encode_png(img.w, img.h, img.pixels());
                img = {};
                if (!copy && !result.empty()) {
                    result = paths::save_unique_file(paths::pictures_dir(), "lyren-lyrics", "png", result);
                }
                loop->post([this, alive, card, copy, serial, result = std::move(result)]() mutable {
                    if (alive.expired()) {
                        return;
                    }
                    exporting_ = false;
                    if (result.empty() || (copy && !shell_.window.copy_png(std::move(result), serial))) {
                        return env_.notify(std::string(lyren::tr(copy ? "Could not copy image" : "Could not save image")), "triangle-alert", true);
                    }
                    card->done = true;
                    if (card->revision == selection_revision_) {
                        cancel_selection();
                    }
                    env_.notify(copy ? std::string(lyren::tr("Image copied")) : lyren::trf("Image saved: {}", result), copy ? "copy" : "download");
                });
            });
        });
    }

} // namespace lyren
