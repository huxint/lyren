#include "app/view/account_dialog.hpp"

#include <algorithm>

#include "app/images.hpp"
#include "app/model/accounts.hpp"
#include "app/model/library.hpp"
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

    namespace {
        constexpr float account_h = 64, account_step = 72;

        // Room for every account without scrolling, as far as the window allows.
        float list_height(const Providers &providers, float window_h) {
            const auto accounts = std::ranges::count_if(providers.entries(), [](const SourceEntry &entry) {
                return entry.provider->capabilities.accounts;
            });
            return std::min(148.f + account_step * static_cast<float>(accounts), window_h - 40.f);
        }
    } // namespace

    void AccountDialog::open(ui::Ui &ui) {
        had_feedback_ = false;
        scroll_feedback_ = false;
        clear_qr();
        accounts_.cancel();
        ui.open_modal(460, list_height(env_.providers, ui.height), [this](ui::Ui &u, Rect r) {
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
            ui.resize_modal(460, list_height(env_.providers, ui.height));
            return list(ui, r);
        }
        const Source source = *sign_in.source;
        const bool is_subsonic = source == Source::subsonic;
        const bool imported = is_subsonic || provider(sign_in.source_key()).capabilities.session_import;
        ui.resize_modal(imported ? 540 : 400, std::min(imported ? 600.f : 540.f, ui.height - 40));
        if (ui.icon_button(ui.id("login-back"), {r.x - 8, r.y, 30, 30}, "arrow-left", 16, false, lyren::tr("Back"))) {
            return accounts_.cancel();
        }
        if (is_subsonic) {
            import_subsonic(ui, r);
        } else if (imported) {
            import(ui, r, source);
        } else {
            scan(ui, r, source);
        }
    }

    void AccountDialog::list(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        if (dialog_title(ui, r, lyren::tr("Accounts"), lyren::tr("Sign in to each platform to see its music"), ui.id("add-subsonic-btn"),
                         accounts_.on_upsert_subsonic ? lyren::tr("Add Subsonic") : std::string_view{}, ui::ButtonKind::secondary, "plus")) {
            accounts_.begin_add_subsonic();
            return;
        }
        std::inplace_vector<const SourceEntry *, 16> entries;
        for (const auto &entry : env_.providers.entries()) {
            if (entry.provider->capabilities.accounts && entries.size() < entries.capacity()) {
                entries.push_back(&entry);
            }
        }
        const Rect view{r.x, r.y + 70, r.w, r.h - 100};
        const float content_h = entries.empty() ? 0.f : account_step * static_cast<float>(entries.size()) - (account_step - account_h);
        const float off = ui.begin_scroll(ui.id("accounts-list"), view, content_h);
        std::optional<SourceKey> begin_key, sign_out_key;
        std::optional<std::pair<std::string, std::string>> remove_subsonic;
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto &entry = *entries[i];
            const Rect row{r.x, view.y + static_cast<float>(i) * account_step - off, r.w, account_h};
            p.rect(row, t.fill(0.95f), t.radius);
            const Rect face{row.x + 14, row.y + 12, 40, 40};
            const auto &account = library_.shelf(entry.source, entry.instance).account;
            const auto &caps = entry.provider->capabilities;
            const bool is_subsonic = entry.source == Source::subsonic;
            const bool in = env_.signed_in(entry.source, entry.instance), qr = caps.qr_login, signer_only = accounts_.signer_connected(entry.source, entry.instance);
            source_face(ui, face, entry.source, account ? std::optional<std::string_view>(account->avatar) : std::nullopt);
            const ui::Id id = ui.id(entry.id);
            float right = row.right() - 14;
            if (is_subsonic && accounts_.on_remove_subsonic) {
                const Rect del_r{right - control::medium, row.y + (row.h - control::medium) / 2, control::medium, control::medium};
                if (ui.icon_button(ui::sub_id(id, 4), del_r, "trash", 15, false, lyren::tr("Remove server"))) {
                    remove_subsonic = {entry.instance, entry.name};
                }
                right = del_r.x - 6;
            }
            if (in) {
                const auto label = lyren::tr("Sign out");
                const float bw = ui.button_width(label, true);
                const Rect button{right - bw, row.y + (row.h - control::medium) / 2, bw, control::medium};
                if (ui.button(id, button, label, ui::ButtonKind::ghost, "log-out")) {
                    sign_out_key = SourceKey{entry.source, entry.instance};
                }
                right = button.x - 8;
                if (caps.session_import) {
                    const Rect edit_r{right - control::medium, row.y + (row.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui::sub_id(id, 2), edit_r, "pencil", 15, false, lyren::tr("Edit connection"))) {
                        begin_key = SourceKey{entry.source, entry.instance};
                    }
                    right = edit_r.x - 8;
                }
            } else {
                if (signer_only) {
                    const Rect disc_r{right - control::medium, row.y + (row.h - control::medium) / 2, control::medium, control::medium};
                    if (ui.icon_button(ui::sub_id(id, 3), disc_r, "log-out", 15, false, lyren::tr("Disconnect signing service"))) {
                        sign_out_key = SourceKey{entry.source, entry.instance};
                    }
                    right = disc_r.x - 8;
                }
                const auto label = lyren::tr(qr ? "Scan to sign in" : is_subsonic ? "Connect server" : "Connect account");
                const float bw = ui.button_width(label, true);
                const Rect button{right - bw, row.y + (row.h - control::medium) / 2, bw, control::medium};
                if (ui.button(id, button, label, ui::ButtonKind::secondary, qr ? "qr-code" : "link")) {
                    begin_key = SourceKey{entry.source, entry.instance};
                }
                right = button.x - 8;
            }
            const float tx = face.right() + 14, text_w = std::max(0.f, right - tx - 4);
            const auto [b1, b2] = two_line_baselines(p, row, t.fs(type::lead), t.fs(type::caption), 3.f);
            const auto name_st = t.style(type::lead, t.text, text::medium);
            const float nw = p.text(tx, b1, lyren::tr(entry.name), name_st, text_w);
            if (account && account->vip) {
                const auto vip_st = t.style(type::micro, t.accent, text::semibold);
                if (nw + 8.f + p.measure("VIP", vip_st) <= text_w) {
                    p.text(tx + nw + 8.f, b1, "VIP", vip_st);
                }
            }
            const std::string_view status = account               ? std::string_view(account->name)
                                            : in                  ? lyren::tr("Loading account")
                                            : is_subsonic         ? lyren::tr("Not connected")
                                            : signer_only         ? lyren::tr("Signing service connected, not signed in")
                                            : caps.session_import ? lyren::tr("Not signed in, anonymous playback ready")
                                                                  : lyren::tr("Not signed in");
            p.text(tx, b2, status, t.style(type::caption, account || signer_only ? t.accent : t.text_dim), text_w);
        }
        ui.end_scroll();
        if (remove_subsonic) {
            auto [inst, name] = std::move(*remove_subsonic);
            ui.confirm(std::string(lyren::tr("Remove Subsonic server")), lyren::trf("{} will be removed from Lyren.", name), std::string(lyren::tr("Remove")), "trash",
                       [this, inst = std::move(inst)] {
                           accounts_.remove_subsonic(inst);
                       });
            return;
        }
        if (begin_key) {
            accounts_.begin(std::move(*begin_key));
            return;
        }
        if (sign_out_key) {
            accounts_.sign_out(std::move(*sign_out_key));
        }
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
            ui.text_box(ui.id("qs-signer-token"), {x, y, w, control::medium}, sign_in.signer_token, lyren::tr("Bearer token if your signing service requires one"), {}, {}, true);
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

    void AccountDialog::import_subsonic(ui::Ui &ui, Rect r) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        auto &sign_in = accounts_.sign_in();
        const std::string heading = sign_in.subsonic_creating
                                        ? std::string(lyren::tr("Add Subsonic server"))
                                        : lyren::trf("Connect {}", sign_in.subsonic_name.empty() ? std::string_view("Subsonic") : std::string_view(sign_in.subsonic_name));
        ui.label({r.x + 32, r.y, r.w - 72, 30}, heading, t.style(type::title, t.text, text::semibold));

        const Rect view{r.x, r.y + 42, r.w, std::max(0.f, r.h - 42 - control::large - 14)};
        const ui::Id scroll_id = ui.id("subsonic-import-scroll");
        float off = ui.begin_scroll(scroll_id, view, std::max(import_h_, view.h));
        if (std::exchange(scroll_feedback_, false) && import_h_ > view.h) {
            ui.scroll_to(scroll_id, import_h_ - view.h, true);
            off = ui.scroll_offset(scroll_id);
        }
        const float x = view.x, w = std::max(120.f, view.w - 6);
        float y = view.y - off;

        {
            const auto note_lines =
                p.wrap_lines(lyren::tr("Connect any OpenSubsonic or Subsonic server (Navidrome, Gonic, Subsonic). Passwords and API keys stay encrypted on this device."),
                             t.fs(type::caption), w - 42);
            const float note_h = std::max(38.f, static_cast<float>(note_lines.size()) * 17 + 16);
            const Rect banner{x, y, w, note_h};
            p.rect(banner, t.fill(0.95f), t.radius_s());
            p.icon("source-subsonic", {banner.x + 12, banner.y + 11, 15, 15}, t.text_dim);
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
            return std::array{hash(sign_in.subsonic_name),     hash(sign_in.subsonic_url),     hash(sign_in.subsonic_username),
                              hash(sign_in.subsonic_password), hash(sign_in.subsonic_api_key), static_cast<size_t>(sign_in.subsonic_legacy_auth)};
        };
        const auto snapshot = !busy && (sign_in.check || !sign_in.error.empty()) ? std::optional(field_hashes()) : std::nullopt;
        {
            ui::Enabled editable(ui, !busy, 0.6f);

            ui.label({x, y, w, 18}, lyren::tr("Server name (optional)"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_box(ui.id("sub-name"), {x, y, w, control::medium}, sign_in.subsonic_name, "Navidrome");
            y += control::medium + 12;

            ui.label({x, y, w, 18}, lyren::tr("Server URL"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_box(ui.id("sub-url"), {x, y, w, control::medium}, sign_in.subsonic_url, "https://music.example.com", "link");
            y += control::medium + 12;

            const float half = std::floor((w - 10) / 2);
            ui.label({x, y, half, 18}, lyren::tr("Username"), t.style(type::label, t.text, text::medium));
            ui.label({x + half + 10, y, w - half - 10, 18}, lyren::tr("Password"), t.style(type::label, t.text, text::medium));
            y += 22;
            ui.text_box(ui.id("sub-user"), {x, y, half, control::medium}, sign_in.subsonic_username, "alice", "user");
            ui.text_box(ui.id("sub-pass"), {x + half + 10, y, w - half - 10, control::medium}, sign_in.subsonic_password, lyren::tr("Password"), "lock", {}, true);
            y += control::medium + 12;
        }

        // Collapsible advanced authentication (API key / legacy auth).
        {
            const Rect bar{x, y, w, 28};
            const ui::Id tid = ui.id("sub-adv-toggle");
            const auto it = ui.interact(tid, bar);
            if (it.hovered) {
                ui.cursor = wl::Cursor::pointer;
            }
            if (it.clicked) {
                sign_in.show_advanced = !sign_in.show_advanced;
            }
            const float hot = ui.anim(tid, it.hovered ? 1.f : 0.f, pace::quick);
            const ui::Color ink = t.text_dim.mix(t.text, hot);
            p.icon(sign_in.show_advanced ? "chevron-down" : "chevron-right", {bar.x + 2, bar.y + 7, 14, 14}, ink);
            ui.label({bar.x + 20, bar.y, bar.w - 20, bar.h}, lyren::tr("Advanced authentication (optional)"), t.style(type::caption, ink, text::medium));
            y += 30;
        }
        if (const float adv_k = std::clamp(ui.spring(ui.id("sub-adv-open"), sign_in.show_advanced ? 1.f : 0.f, 220.f), 0.f, 1.f); adv_k > 0.01f) {
            const float adv_full = 20.f + control::small + 14.f + 38.f;
            const float adv_h = std::round(adv_full * adv_k);
            ui.push_clip({x, y, w, adv_h});
            Fade adv_fade(p, adv_k);
            ui::Enabled adv_live(ui, sign_in.show_advanced && adv_k >= 0.5f, 1.f);
            ui::Enabled editable(ui, !busy, 0.6f);
            float ay = y;
            ui.label({x + 20, ay, w - 20, 16}, lyren::tr("OpenSubsonic API key (replaces username and password when set)"), t.style(type::micro, t.faint()));
            ay += 20;
            ui.text_box(ui.id("sub-apikey"), {x + 20, ay, w - 20, control::small}, sign_in.subsonic_api_key, lyren::tr("API key (optional)"), {}, {}, true);
            ay += control::small + 14;
            ui.label({x + 20, ay, w - 80, 18}, lyren::tr("Legacy password auth"), t.style(type::caption, t.text, text::medium));
            ui.label({x + 20, ay + 18, w - 80, 16}, lyren::tr("Send hex-encoded password instead of salted MD5 token"), t.style(type::micro, t.faint()));
            ui.toggle(ui.id("sub-legacy"), {x + w - 44, ay + 6, 44, 24}, sign_in.subsonic_legacy_auth);
            ui.pop_clip();
            y += adv_h;
        }
        if (snapshot && field_hashes() != *snapshot) {
            sign_in.error.clear();
            sign_in.check.reset();
        }

        if (sign_in.checking || sign_in.check) {
            y += 6;
            static const SessionCheck pending;
            const auto &check = sign_in.check ? *sign_in.check : pending;
            const std::array<std::pair<std::string_view, const SessionCheck::Step *>, 3> rows{{
                {lyren::tr("Server"), &check.signer},
                {lyren::tr("Protocol"), &check.identity},
                {lyren::tr("Account"), &check.account},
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
                const float label_w = 100;
                ui.label({card_r.x + 32, ry, label_w, 20}, name, t.style(type::caption, t.text, text::medium));
                const std::string_view detail = step_ptr->detail.empty() ? std::string_view{} : lyren::tr(step_ptr->detail);
                ui.label({card_r.x + 32 + label_w + 6, ry, std::max(0.f, card_r.w - 44 - label_w), 20}, detail,
                         t.style(type::caption, state == SessionCheck::State::failed ? t.danger : t.text_dim));
                ry += 24;
            }
            y += card_r.h + 10;
        }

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

        const bool has_auth = !trim(sign_in.subsonic_api_key).empty() || (!trim(sign_in.subsonic_username).empty() && !sign_in.subsonic_password.empty());
        const bool has_input = !trim(sign_in.subsonic_url).empty() && has_auth;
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
            if (ui.button(ui.id("subsonic-test"), test_btn, test_lbl, ui::ButtonKind::secondary, "link")) {
                accounts_.test_settings();
            }
            if (ui.button(ui.id("subsonic-connect"), connect_btn, connect_lbl, ui::ButtonKind::primary, "link")) {
                accounts_.import_settings();
            }
        }
    }

    void AccountDialog::scan(ui::Ui &ui, Rect r, Source source) {
        auto &p = ui.painter();
        const auto &t = ui.theme();
        const auto &sign_in = accounts_.sign_in();
        const auto &methods = provider(source).qr_methods;
        const bool multi_method = methods.size() > 1;
        ui.label({r.x + 32, r.y, r.w - 72, 30}, lyren::tr("Scan to sign in"), t.style(type::title, t.text, text::semibold));
        float top = r.y + 40;
        if (multi_method) {
            std::inplace_vector<std::string_view, 4> labels;
            for (const auto &m : methods) {
                if (labels.size() < labels.capacity()) {
                    labels.push_back(lyren::tr_ctx("qr", m.label));
                }
            }
            const float seg_w = std::min(r.w, 196.f);
            int chosen = sign_in.qr_method;
            if (ui.segmented(ui.id("qr-method"), {r.x + (r.w - seg_w) / 2, top, seg_w, control::small}, labels, chosen)) {
                accounts_.set_qr_method(chosen);
            }
            top += control::small + 10;
        }
        const std::string_view hint = multi_method && sign_in.qr_method >= 0 && static_cast<size_t>(sign_in.qr_method) < methods.size()
                                          ? methods[static_cast<size_t>(sign_in.qr_method)].scan_hint
                                          : platform(source).scan_hint;
        ui.label({r.x, top, r.w, 20}, lyren::tr(hint), t.style(type::label, t.text_dim), Align::center);
        // The code keeps its white card in every theme: phones read dark modules on white.
        const Rect card = ui::center({r.x, top + 28, r.w, multi_method ? 228.f : 240.f}, multi_method ? 212.f : 228.f, multi_method ? 212.f : 228.f);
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
