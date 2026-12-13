#include "app/view/account_dialog.hpp"

#include <algorithm>

#include "app/view/draw.hpp"
#include "core/i18n.hpp"
#include "gfx/image.hpp"

namespace lyren {

    using ui::Align;
    using ui::Rect;
    namespace type = ui::type;
    namespace pace = ui::pace;
    namespace control = ui::control;

    void AccountDialog::clear_qr() {
        if (qr_gen_ != 0) {
            images_.erase("qr");
            qr_gen_ = 0;
            qr_ready_ = false;
            qr_error_.clear();
        }
    }

    void AccountDialog::open(ui::Ui &ui) {
        had_feedback_ = false;
        scroll_feedback_ = false;
        clear_qr();
        accounts_.cancel();
        accounts_.refresh(Source::spotify);
        ui.open_modal(460, std::min(540.f, ui.height - 40), [this](ui::Ui &u, Rect r) {
            body(u, r);
        });
    }

    void AccountDialog::body(ui::Ui &ui, Rect r) {
        const auto &sign_in = accounts_.sign_in();
        // Steps slide sideways: forward into the sign-in, back to the list.
        const float in = ui.progress(sign_in.since, pace::arrive);
        Fade fade(ui.painter(), in);
        r.x += (1 - in) * 32 * (sign_in.source ? 1 : -1);
        if (!sign_in.source) {
            clear_qr();
            ui.resize_modal(460, std::min(540.f, ui.height - 40));
            return list(ui, r);
        }
        const Source source = *sign_in.source;
        const bool imported = provider(source).capabilities.session_import;
        ui.resize_modal(imported ? 540 : 400, std::min(imported ? 600.f : 540.f, ui.height - 40));
        if (ui.icon_button(ui.id("login-back"), {r.x - 8, r.y, 30, 30}, "arrow-left", 16, false, lyren::tr("Back"))) {
            return accounts_.cancel();
        }
        if (imported) {
            if (source == Source::spotify) {
                spotify_import(ui, r, source);
            } else {
                import(ui, r, source);
            }
        } else {
            scan(ui, r, source);
        }
    }

    void AccountDialog::list(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        dialog_title(ui, r, lyren::tr("Accounts"), lyren::tr("Sign in to each platform to see its music"));
        std::vector<const SourceEntry *> entries;
        for (const auto &entry : env_.providers.entries()) {
            if (entry.provider->capabilities.accounts) {
                entries.push_back(&entry);
            }
        }
        constexpr float row_h = 64, step = 72;
        const Rect view{r.x, r.y + 70, r.w, r.h - 100};
        const float content_h = entries.empty() ? 0.f : step * static_cast<float>(entries.size()) - (step - row_h);
        const float off = ui.begin_scroll(ui.id("accounts-list"), view, content_h);
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto &entry = *entries[i];
            const Rect row{r.x, view.y + static_cast<float>(i) * step - off, r.w, row_h};
            p.rect(row, t.fill(0.95f), t.radius);
            const Rect face{row.x + 14, row.y + 12, 40, 40};
            const auto &account = library_.shelf(entry.source, entry.instance).account;
            const auto &caps = entry.provider->capabilities;
            const bool in = env_.signed_in(entry.source, entry.instance), qr = caps.qr_login, signer_only = accounts_.signer_connected(entry.source);
            const bool spotify_offline = entry.source == Source::spotify && signer_only && !env_.provider(entry.source, entry.instance).service_online();
            source_face(ui, face, entry.source, account ? std::optional<std::string_view>(account->avatar) : std::nullopt);
            const ui::Id id = ui.id(entry.id);
            float right = row.right() - 14;
            if (in) {
                const auto label = lyren::tr("Sign out");
                const float bw = ui.button_width(label, true);
                const Rect button{right - bw, row.y + (row.h - control::medium) / 2, bw, control::medium};
                if (ui.button(id, button, label, ui::ButtonKind::ghost, "log-out")) {
                    accounts_.sign_out(entry.source);
                }
                right = button.x - 8;
                if (caps.session_import) {
                    const Rect edit_r{right - control::medium, row.y + (row.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui::sub_id(id, 2), edit_r, "pencil", 15, false, lyren::tr("Edit connection"))) {
                        accounts_.begin(entry.source);
                    }
                    right = edit_r.x - 8;
                }
            } else {
                if (signer_only) {
                    const Rect disc_r{right - control::medium, row.y + (row.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui::sub_id(id, 3), disc_r, "log-out", 15, false,
                                       lyren::tr(entry.source == Source::spotify ? "Disconnect Spotify service" : "Disconnect signing service"))) {
                        accounts_.sign_out(entry.source);
                    }
                    right = disc_r.x - 8;
                }
                const auto label = lyren::tr(qr ? "Scan to sign in" : "Connect account");
                const float bw = ui.button_width(label, true);
                const Rect button{right - bw, row.y + (row.h - control::medium) / 2, bw, control::medium};
                if (ui.button(id, button, label, ui::ButtonKind::secondary, qr ? "qr-code" : "link")) {
                    accounts_.begin(entry.source);
                }
                right = button.x - 8;
            }
            const float text_w = std::max(0.f, right - face.right() - 18);
            const auto [b1, b2] = two_line_baselines(p, row, t.fs(type::lead), t.fs(type::caption), 3.f);
            p.text(face.right() + 14, b1, lyren::tr(entry.name), t.style(type::lead, t.text, text::medium), text_w);
            const std::string_view status =
                (account && in)   ? std::string_view(account->name)
                : spotify_offline ? lyren::tr("Spotify service is not running")
                : in              ? lyren::tr("Signed in")
                : signer_only ? (entry.source == Source::spotify ? lyren::tr("Spotify service connected, not signed in") : lyren::tr("Signing service connected, not signed in"))
                : caps.session_import ? (entry.source == Source::spotify ? lyren::tr("Spotify service not connected") : lyren::tr("Not signed in, anonymous playback ready"))
                                      : lyren::tr("Not signed in");
            p.text(face.right() + 14, b2, status, t.style(type::caption, (account && in) || signer_only ? t.accent : t.text_dim), text_w);
        }
        scroll_fade(p, view, t.elevated, off);
        scroll_fade(p, view, t.elevated, content_h - view.h - off, 18.f, 0.95f, true);
        ui.end_scroll();
        if (accounts_.needs_store_recovery()) {
            if (ui.button(ui.id("recover-sign-ins"), {r.x, r.bottom() - control::small, r.w, control::small}, lyren::tr("Back up old file and save current sign-ins"),
                          ui::ButtonKind::secondary, "rotate-ccw")) {
                spawn(accounts_.recover_store());
            }
            return;
        }
        p.icon("lock", {r.x, r.bottom() - 16, 13, 13}, t.faint());
        ui.label({r.x + 20, r.bottom() - 19, r.w - 20, 18}, lyren::tr("Sign-ins are encrypted on this device"), t.style(type::caption, t.faint()));
    }

    void AccountDialog::import(ui::Ui &ui, Rect r, Source source) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        auto &sign_in = accounts_.sign_in();
        ui.label({r.x + 32, r.y, r.w - 72, 30}, lyren::trf("Connect {}", lyren::tr(platform(source).name)), t.style(type::title, t.text, text::semibold));

        const Rect view{r.x, r.y + 42, r.w, std::max(0.f, r.h - 42 - control::large - 14)};
        const ui::Id scroll_id = ui.id("account-import-scroll");
        float off = ui.begin_scroll(scroll_id, view, std::max(import_h_, view.h));
        if (std::exchange(scroll_feedback_, false) && import_h_ > view.h) {
            ui.scroll_to(scroll_id, import_h_ - view.h, true);
            off = ui.scroll_offset(scroll_id);
        }
        const float x = view.x, w = std::max(120.f, view.w - 6);
        float y = view.y - off;

        // 1. Anonymous availability callout.
        {
            const auto note_lines = p.wrap_lines(
                lyren::tr("Anonymous search, playback, and charts work without signing in. Connect a signing service and Cookie to sync your library, likes, and comments."),
                t.fs(type::caption), w - 42);
            const float note_h = std::max(38.f, static_cast<float>(note_lines.size()) * 17 + 16);
            const Rect banner{x, y, w, note_h};
            p.rect(banner, t.accent.with_alpha(t.dark ? 0.12f : 0.08f), t.radius_s());
            p.icon("info", {banner.x + 12, banner.y + 11, 15, 15}, t.accent);
            float ly = banner.y + 8;
            for (const auto &line : note_lines) {
                ui.label({banner.x + 34, ly, banner.w - 42, 17}, line, t.style(type::caption, t.text_dim));
                ly += 17;
            }
            y += note_h + 14;
        }

        const bool busy = sign_in.importing || sign_in.checking;
        auto field_hashes = [&] {
            const auto hash = std::hash<std::string_view>{};
            return std::array{hash(sign_in.signer_url), hash(sign_in.signer_token), hash(sign_in.cookie), hash(sign_in.device_id), hash(sign_in.iid), hash(sign_in.fp)};
        };
        const auto snapshot = !busy && (sign_in.check || !sign_in.error.empty()) ? std::optional(field_hashes()) : std::nullopt;
        {
            ui::Enabled editable(ui, !busy, 0.6f);

            // 2. Signing service URL & optional token.
            ui.label({x, y, w, 18}, lyren::tr("Signing service URL"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_box(ui.id("qs-signer-url"), {x, y, w, control::medium}, sign_in.signer_url, "http://127.0.0.1:8000", "link");
            y += control::medium + 12;

            ui.label({x, y, w, 18}, lyren::tr("Access token (optional)"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_box(ui.id("qs-signer-token"), {x, y, w, control::medium}, sign_in.signer_token, lyren::tr("Bearer token if your signing service requires one"));
            y += control::medium + 12;

            // 3. Cookie / Netscape cookie_jar / JSON paste.
            ui.label({x, y, w, 18}, lyren::tr("Account Cookie (optional)"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_area(ui.id("qs-cookie"), {x, y, w, 82}, sign_in.cookie, lyren::tr("sessionid=…; sid_tt=… (also accepts Cookie: header, Netscape cookie_jar, or full JSON)"));
            y += 88;

            if (accounts_.unpack_json_settings(sign_in.signer_url) || accounts_.unpack_json_settings(sign_in.cookie)) {
                ui.toast(std::string(lyren::tr("Imported JSON settings")), "circle-check");
            }
        }

        auto section_toggle = [&](std::string_view key, std::string_view label, bool &open) {
            const Rect bar{x, y, w, 28};
            const ui::Id tid = ui.id(key);
            const auto it = ui.interact(tid, bar);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            if (it.clicked) {
                open = !open;
            }
            const float hot = ui.anim(tid, it.hovered ? 1.f : 0.f, pace::quick);
            const ui::Color ink = t.text_dim.mix(t.text, hot);
            p.icon(open ? "chevron-down" : "chevron-right", {bar.x + 2, bar.y + 7, 14, 14}, ink);
            ui.label({bar.x + 20, bar.y, bar.w - 20, bar.h}, label, t.style(type::caption, ink, text::medium));
            y += 30;
        };

        // 4. Collapsible advanced device identity overrides.
        section_toggle("qs-adv-toggle", lyren::tr("Advanced device identity (optional)"), sign_in.show_advanced);
        if (const float adv_k = std::clamp(ui.spring(ui.id("qs-adv-open"), sign_in.show_advanced ? 1.f : 0.f, 220.f), 0.f, 1.f); adv_k > 0.01f) {
            const float adv_full = 20.f + (control::small + 8.f) + (control::small + 10.f);
            const float adv_h = std::round(adv_full * adv_k);
            ui.push_clip({x, y, w, adv_h});
            Fade adv_fade(p, adv_k);
            ui::Enabled adv_live(ui, sign_in.show_advanced && adv_k >= 0.5f, 1.f);
            ui::Enabled editable(ui, !busy, 0.6f);
            float ay = y;
            ui.label({x + 20, ay, w - 20, 16}, lyren::tr("Overrides GET /config when set; leave blank to use the signing service's identity"), t.style(type::micro, t.faint()));
            ay += 20;
            const float half = std::floor((w - 20 - 8) / 2);
            ui.text_box(ui.id("qs-did"), {x + 20, ay, half, control::small}, sign_in.device_id, "device_id");
            ui.text_box(ui.id("qs-iid"), {x + 20 + half + 8, ay, w - 20 - half - 8, control::small}, sign_in.iid, "iid");
            ay += control::small + 8;
            ui.text_box(ui.id("qs-fp"), {x + 20, ay, w - 20, control::small}, sign_in.fp, "fp (optional)");
            ui.pop_clip();
            y += adv_h;
        }
        if (snapshot && field_hashes() != *snapshot) {
            sign_in.error.clear();
            sign_in.check.reset();
        }

        // 5. Collapsible 3-step connection guide + protocol snippet copy.
        section_toggle("qs-guide-toggle", lyren::tr("How to connect (3 steps)"), sign_in.show_guide);
        if (const float guide_k = std::clamp(ui.spring(ui.id("qs-guide-open"), sign_in.show_guide ? 1.f : 0.f, 220.f), 0.f, 1.f); guide_k > 0.01f) {
            constexpr std::array<std::string_view, 3> steps{
                "1. Run a signing service that serves GET /config and POST /sign.",
                "2. Sign in on Qishui web/app and copy Cookie from DevTools Network (optional).",
                "3. Click Test connection to check each step, then click Connect.",
            };
            std::array<std::vector<std::string_view>, 3> wrapped;
            float guide_full = control::small + 12.f;
            for (size_t i = 0; i < steps.size(); ++i) {
                wrapped[i] = p.wrap_lines(lyren::tr(steps[i]), t.fs(type::caption), w - 24);
                guide_full += static_cast<float>(wrapped[i].size()) * 18.f + 2.f;
            }
            const float guide_h = std::round(guide_full * guide_k);
            ui.push_clip({x, y, w, guide_h});
            Fade guide_fade(p, guide_k);
            ui::Enabled guide_live(ui, sign_in.show_guide && guide_k >= 0.5f, 1.f);
            float gy = y;
            for (const auto &lines : wrapped) {
                for (const auto &line : lines) {
                    ui.label({x + 20, gy, w - 24, 18}, line, t.style(type::caption, t.text_dim));
                    gy += 18;
                }
                gy += 2;
            }
            const auto copy_lbl = lyren::tr("Copy protocol example");
            const float cbw = ui.button_width(copy_lbl, true);
            if (ui.button(ui.id("qs-copy-proto"), {x + 20, gy + 4, cbw, control::small}, copy_lbl, ui::ButtonKind::ghost, "copy")) {
                ui.copy = "{\n  \"signer_url\": \"http://127.0.0.1:8000\",\n  \"signer_token\": \"\",\n  \"cookie\": \"sessionid=...; sid_tt=...\"\n}\n";
                ui.toast(std::string(lyren::tr("Copied to clipboard")), "copy");
            }
            ui.pop_clip();
            y += guide_h;
        }

        // 6. Diagnostic 3-step result card.
        if (sign_in.checking || sign_in.check) {
            y += 4;
            static const SessionCheck pending;
            const auto &check = sign_in.check ? *sign_in.check : pending;
            const std::array<std::pair<std::string_view, const SessionCheck::Step *>, 3> rows{{
                {lyren::tr("Signing service"), &check.signer},
                {lyren::tr("Device identity"), &check.identity},
                {lyren::tr("Account session"), &check.account},
            }};
            const Rect card_r{x, y, w, 86};
            p.rect(card_r, t.fill(0.95f), t.radius_s());
            float ry = card_r.y + 8;
            for (const auto &[name, step_ptr] : rows) {
                const auto state = step_ptr->state;
                const Rect ic{card_r.x + 12, ry + 3, 14, 14};
                if (sign_in.checking && state == SessionCheck::State::pending) {
                    ui.spinner(ic, t.accent, 1.8f);
                } else {
                    const char *glyph = state == SessionCheck::State::ok ? "circle-check" : state == SessionCheck::State::failed ? "circle-x" : "minus";
                    const ui::Color col = state == SessionCheck::State::ok ? t.accent : state == SessionCheck::State::failed ? t.danger : t.faint();
                    p.icon(glyph, ic, col);
                }
                const float label_w = 116;
                ui.label({card_r.x + 32, ry, label_w, 20}, name, t.style(type::caption, t.text, text::medium));
                const std::string_view detail = step_ptr->detail.empty() ? std::string_view{} : lyren::tr(step_ptr->detail);
                ui.label({card_r.x + 32 + label_w + 6, ry, std::max(0.f, card_r.w - 44 - label_w), 20}, detail,
                         t.style(type::caption, state == SessionCheck::State::failed ? t.danger : t.text_dim));
                ry += 24;
            }
            y += card_r.h + 10;
        }

        // 7. Localized error message if import failed.
        if (!sign_in.error.empty()) {
            y += 2;
            for (const auto &line : p.wrap_lines(lyren::tr(sign_in.error), t.fs(type::caption), w)) {
                ui.label({x, y, w, 18}, line, t.style(type::caption, t.danger));
                y += 18;
            }
            y += 4;
        }

        const float total_h = (y - (view.y - off)) + 6;
        const bool has_feedback = sign_in.checking || sign_in.check.has_value() || !sign_in.error.empty();
        if (std::abs(import_h_ - total_h) > 0.5f) {
            import_h_ = total_h;
            ui.redraw();
        }
        if (has_feedback && !had_feedback_ && total_h > view.h) {
            scroll_feedback_ = true;
            ui.redraw();
        }
        had_feedback_ = has_feedback;
        ui.end_scroll();

        const bool has_input = !sign_in.signer_url.empty();
        const auto connect_lbl = lyren::tr("Connect");
        const auto test_lbl = lyren::tr("Test connection");
        const float connect_w = std::max(96.f, ui.button_width(connect_lbl, true));
        const float test_w = ui.button_width(test_lbl, true);
        const Rect connect_btn{r.right() - connect_w, r.bottom() - control::large, connect_w, control::large};
        const Rect test_btn{connect_btn.x - 8 - test_w, connect_btn.y, test_w, control::large};
        if (test_btn.x - r.x > 130) {
            p.icon("lock", {r.x, connect_btn.y + (connect_btn.h - 13) / 2, 13, 13}, t.faint());
            ui.label({r.x + 20, connect_btn.y, test_btn.x - r.x - 36, connect_btn.h}, lyren::tr("Sign-ins are encrypted on this device"), t.style(type::caption, t.faint()));
        }
        if (sign_in.importing || sign_in.checking) {
            ui.spinner({test_btn.x - 26, connect_btn.y + (connect_btn.h - 16) / 2, 16, 16}, t.accent, 2);
        }
        {
            ui::Enabled can_test(ui, !busy && has_input);
            if (ui.button(ui.id("account-test"), test_btn, test_lbl, ui::ButtonKind::secondary, "link")) {
                accounts_.test_settings();
            }
            if (ui.button(ui.id("account-connect"), connect_btn, connect_lbl, ui::ButtonKind::primary, "link")) {
                accounts_.import_settings();
            }
        }
    }

    void AccountDialog::spotify_import(ui::Ui &ui, Rect r, Source source) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        auto &sign_in = accounts_.sign_in();
        ui.label({r.x + 32, r.y, r.w - 72, 30}, lyren::trf("Connect {}", lyren::tr(platform(source).name)), t.style(type::title, t.text, text::semibold));

        const float x = r.x + 32, w = std::max(120.f, r.w - 64);
        float y = r.y + 52;
        const auto note_lines = p.wrap_lines(
            lyren::tr(
                "Spotify playback needs a local service that implements the Lyren Spotify service contract. Start it, sign in there, then paste its address and optional token."),
            t.fs(type::caption), w - 42);
        const float note_h = std::max(38.f, static_cast<float>(note_lines.size()) * 17 + 16);
        const Rect banner{x, y, w, note_h};
        p.rect(banner, t.accent.with_alpha(t.dark ? 0.12f : 0.08f), t.radius_s());
        p.icon("info", {banner.x + 12, banner.y + 11, 15, 15}, t.accent);
        float ly = banner.y + 8;
        for (const auto &line : note_lines) {
            ui.label({banner.x + 34, ly, banner.w - 42, 17}, line, t.style(type::caption, t.text_dim));
            ly += 17;
        }
        y += note_h + 22;

        const bool busy = sign_in.importing || sign_in.checking;
        {
            ui::Enabled editable(ui, !busy, 0.6f);
            ui.label({x, y, w, 18}, lyren::tr("Service URL"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_box(ui.id("sp-service-url"), {x, y, w, control::medium}, sign_in.signer_url, "http://127.0.0.1:8787", "link");
            y += control::medium + 14;

            ui.label({x, y, w, 18}, lyren::tr("Access token (required if the service uses auth)"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_box(ui.id("sp-service-token"), {x, y, w, control::medium}, sign_in.signer_token, lyren::tr("Bearer token if your service requires one"));
            y += control::medium + 18;
        }

        if (sign_in.checking || sign_in.check) {
            static const SessionCheck pending;
            const auto &check = sign_in.check ? *sign_in.check : pending;
            const std::array<std::pair<std::string_view, const SessionCheck::Step *>, 2> rows{{
                {lyren::tr("Service"), &check.signer},
                {lyren::tr("Spotify account"), &check.account},
            }};
            const Rect card{x, y, w, 62};
            p.rect(card, t.fill(0.95f), t.radius_s());
            float ry = card.y + 10;
            for (const auto &[name, step] : rows) {
                const Rect icon{card.x + 12, ry + 3, 14, 14};
                if (sign_in.checking && step->state == SessionCheck::State::pending) {
                    ui.spinner(icon, t.accent, 1.8f);
                } else {
                    const char *glyph = step->state == SessionCheck::State::ok ? "circle-check" : step->state == SessionCheck::State::failed ? "circle-x" : "minus";
                    const ui::Color color = step->state == SessionCheck::State::ok ? t.accent : step->state == SessionCheck::State::failed ? t.danger : t.faint();
                    p.icon(glyph, icon, color);
                }
                ui.label({card.x + 34, ry, 112, 20}, name, t.style(type::caption, t.text, text::medium));
                const std::string_view detail = step->detail.empty() ? std::string_view{} : lyren::tr(step->detail);
                ui.label({card.x + 34 + 112 + 6, ry, std::max(0.f, card.w - 46 - 112), 20}, detail,
                         t.style(type::caption, step->state == SessionCheck::State::failed ? t.danger : t.text_dim));
                ry += 24;
            }
            y += card.h + 12;
        }

        if (!sign_in.error.empty()) {
            for (const auto &line : p.wrap_lines(lyren::tr(sign_in.error), t.fs(type::caption), w)) {
                ui.label({x, y, w, 18}, line, t.style(type::caption, t.danger));
                y += 18;
            }
        }

        const bool has_input = !sign_in.signer_url.empty();
        const auto connect_lbl = lyren::tr("Connect");
        const auto test_lbl = lyren::tr("Test connection");
        const float connect_w = std::max(96.f, ui.button_width(connect_lbl, true));
        const float test_w = ui.button_width(test_lbl, true);
        const Rect connect_btn{r.right() - connect_w, r.bottom() - control::large, connect_w, control::large};
        const Rect test_btn{connect_btn.x - 8 - test_w, connect_btn.y, test_w, control::large};
        p.icon("lock", {r.x, connect_btn.y + (connect_btn.h - 13) / 2, 13, 13}, t.faint());
        ui.label({r.x + 20, connect_btn.y, test_btn.x - r.x - 36, connect_btn.h}, lyren::tr("Connection settings are encrypted on this device"), t.style(type::caption, t.faint()));
        if (busy) {
            ui.spinner({test_btn.x - 26, connect_btn.y + (connect_btn.h - 16) / 2, 16, 16}, t.accent, 2);
        }
        {
            ui::Enabled can_test(ui, !busy && has_input);
            if (ui.button(ui.id("sp-test"), test_btn, test_lbl, ui::ButtonKind::secondary, "link")) {
                accounts_.test_settings();
            }
            if (ui.button(ui.id("sp-connect"), connect_btn, connect_lbl, ui::ButtonKind::primary, "link")) {
                accounts_.import_settings();
            }
        }
    }

    void AccountDialog::scan(ui::Ui &ui, Rect r, Source source) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &sign_in = accounts_.sign_in();
        ui.label({r.x + 32, r.y, r.w - 72, 30}, lyren::tr("Scan to sign in"), t.style(type::title, t.text, text::semibold));
        ui.label({r.x, r.y + 40, r.w, 20}, lyren::tr(platform(source).scan_hint), t.style(type::label, t.text_dim), Align::center);
        // The code keeps its white card in every theme: phones read dark modules on white.
        const Rect card = ui::center({r.x, r.y + 76, r.w, 240}, 228, 228);
        p.rect(card, white, 14);
        if (!sign_in.image_bytes.empty()) {
            if (qr_gen_ != sign_in.image_gen) {
                qr_gen_ = sign_in.image_gen;
                qr_ready_ = false;
                qr_error_.clear();
                auto picture = gfx::decode_square({reinterpret_cast<const uint8_t *>(sign_in.image_bytes.data()), sign_in.image_bytes.size()}, 512, qr_error_);
                if (picture.w) {
                    images_.put("qr", 512, picture);
                    qr_ready_ = true;
                } else {
                    images_.erase("qr");
                }
            }
        } else {
            clear_qr();
        }
        const QrState state = sign_in.status ? sign_in.status->state : QrState::waiting;
        const std::string_view error_text = !sign_in.error.empty() ? std::string_view(sign_in.error) : std::string_view(qr_error_);
        const bool failed = !error_text.empty();
        const bool has_code = !sign_in.image_bytes.empty() ? qr_ready_ : sign_in.has_code();
        const float qr_a = ui.anim_zero(ui.id("qr-code-a"), has_code ? 1.f : 0.f, 240.f);
        if (qr_a < 0.99f && !failed) {
            Fade sp_fade(p, 1.f - qr_a);
            ui.spinner(ui::center(card, 28, 28), ink.with_alpha(0.6f), 2.5f);
        }
        if (has_code) {
            Fade qr_fade(p, qr_a);
            const Rect code = card.inset(14);
            if (!sign_in.image_bytes.empty()) {
                p.image(code, images_.get("qr", 512).tex, 0);
            } else {
                // Modules as horizontal runs, so a row is a few rectangles.
                const int n = sign_in.size;
                const float m = code.w / static_cast<float>(n);
                auto module = [&](int x, int y) {
                    return sign_in.modules[static_cast<size_t>(y * n + x)] != 0;
                };
                for (int y = 0; y < n; ++y) {
                    for (int x = 0; x < n;) {
                        if (!module(x, y)) {
                            ++x;
                            continue;
                        }
                        int end = x;
                        while (end < n && module(end, y)) {
                            ++end;
                        }
                        p.rect({code.x + static_cast<float>(x) * m, code.y + static_cast<float>(y) * m, static_cast<float>(end - x) * m, m}, ink);
                        x = end;
                    }
                }
                const Rect logo = ui::center(card, 40, 40);
                p.rect(logo.inset(-4), white, 12);
                p.rect(logo, t.accent, 10);
                p.icon("lyren", ui::center(logo, 22, 22), t.on_accent());
            }
            // Scanned, expired or failed: the code fades under the state.
            const float veil = ui.anim(ui.id("qr-veil"), failed || state == QrState::scanned || state == QrState::expired ? 1 : 0, 240);
            if (veil > 0) {
                p.rect(card, white.with_alpha(0.9f * veil), 14);
                Fade fade(p, veil);
                if (failed) {
                    p.icon("circle-x", ui::center(card, 48, 48), ink.with_alpha(0.7f));
                } else if (state == QrState::scanned && !sign_in.status->avatar.empty()) {
                    cover(ui, ui::center(card, 72, 72), sign_in.status->avatar, 36, "user");
                } else {
                    p.icon(state == QrState::expired ? "rotate-ccw" : "circle-check", ui::center(card, 48, 48), ink.with_alpha(0.7f));
                }
            }
        }

        std::string_view headline;
        std::string detail;
        bool busy = false;
        if (failed) {
            headline = sign_in.status ? lyren::tr("Sign-in incomplete") : lyren::tr("Could not get a QR code"), detail = lyren::tr(error_text);
        } else if (!has_code) {
            headline = lyren::tr("Generating QR code"), busy = true;
        } else if (state == QrState::waiting) {
            headline = lyren::tr("Waiting for scan"), detail = lyren::tr("Scan, then confirm on your phone"), busy = true;
        } else if (state == QrState::scanned) {
            const auto &name = sign_in.status->nickname;
            headline = lyren::tr("Scanned"), busy = true;
            detail = name.empty() ? std::string(lyren::tr("Confirm sign-in on your phone")) : lyren::trf("{}, confirm sign-in on your phone", name);
        } else if (state == QrState::expired) {
            headline = lyren::tr("QR code expired"), detail = lyren::tr("Refresh to scan again");
        } else {
            headline = lyren::tr("Signing in"), busy = true;
        }
        const float y = card.bottom() + 28;
        const auto style = t.style(type::body, t.text, text::medium);
        const float tw = p.measure(headline, style), x = r.x + (r.w - tw - (busy ? 26 : 0)) / 2;
        if (busy) {
            ui.spinner({x, y + 2, 16, 16}, t.accent, 2);
        }
        ui.label({x + (busy ? 26 : 0), y, tw + 1, 20}, headline, style);
        ui.label({r.x, y + 28, r.w, 20}, detail, t.style(type::caption, failed ? t.danger : t.text_dim), Align::center);
        const auto refresh = lyren::tr("Refresh QR code");
        const float bw = ui.button_width(refresh, true);
        if (ui.button(ui.id("qr-refresh"), {r.x + (r.w - bw) / 2, r.bottom() - control::medium, bw, control::medium}, refresh, ui::ButtonKind::secondary, "refresh-cw")) {
            accounts_.refresh_code();
        }
    }

} // namespace lyren
