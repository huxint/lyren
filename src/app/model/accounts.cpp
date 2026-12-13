#include "app/model/accounts.hpp"

#include <glaze/glaze.hpp>
#include <qrencode.h>

#include <format>
#include <inplace_vector>

#include "app/model/browser.hpp"
#include "app/model/library.hpp"
#include "core/i18n.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/string_map.hpp"

namespace lyren {

    Accounts::Accounts(Env &env, Library &library, Browser &browser, std::move_only_function<void()> on_ready)
    : env_(env),
      library_(library),
      browser_(browser),
      on_ready_(std::move(on_ready)) {
        for (const auto &entry : env_.providers.entries()) {
            if (!entry.provider || !entry.provider->capabilities.accounts) {
                continue;
            }
            entry.provider->on_session_changed([this, source = entry.source, inst = entry.instance] {
                const auto &shelf = library_.shelf(source, inst);
                const bool ended = !env_.signed_in(source, inst);
                // The service ended the session: what the account showed goes with it.
                if (ended && (shelf.account || shelf.preference_gen != 0)) {
                    if (shelf.account) {
                        env_.notify(std::format("{}: {}", lyren::tr(platform(source).name), lyren::tr("Session expired; sign in again")), "user", true);
                    }
                    library_.reset(source);
                    if (source == browser_.active()) {
                        browser_.ensure();
                    }
                }
                save(ended);
            });
        }
        library.subscribe([this](const Library::Event &event) {
            if (event.kind == Library::Event::Kind::signed_out) {
                save(true);
            }
        });
        load_task_ = load_sessions();
        load_task_.await_suspend({}).resume();
    }

    Accounts::~Accounts() {
        for (const auto &entry : env_.providers.entries()) {
            if (entry.provider && entry.provider->capabilities.accounts) {
                entry.provider->on_session_changed(nullptr);
            }
        }
        flush();
    }

    Task<void> Accounts::load_sessions(std::optional<Source> connected) {
        auto saved = co_await creds::load(env_.loop);
        if (store_ == Store::ready || store_ == Store::recovering) {
            co_return;
        }
        if (saved) {
            co_return restore_sessions(std::move(*saved), connected);
        }
        store_ = Store::unreadable;
        env_.notify(lyren::trf(connected ? "Could not save credentials: {}" : "Could not read saved credentials: {}", lyren::tr(saved.error())), "triangle-alert", true);
        if (!connected) {
            for (const auto &entry : env_.providers.entries()) {
                if (entry.provider) {
                    start_initialize(entry.source);
                }
            }
            notify_ready();
        }
    }

    void Accounts::notify_ready() {
        if (auto cb = std::exchange(on_ready_, {})) {
            cb();
        }
    }

    void Accounts::restore_sessions(creds::Credentials saved, std::optional<Source> connected) {
        credentials_ = std::move(saved);
        saved_json_ = creds::to_json(credentials_);
        std::vector<Source> initialize_sources;
        initialize_sources.reserve(env_.providers.size());
        for (const auto &entry : env_.providers.entries()) {
            if (!entry.provider) {
                continue;
            }
            if (!entry.provider->capabilities.accounts) {
                initialize_sources.push_back(entry.source);
                continue;
            }
            // On recovery, keep sign-ins made in this process and restore the other accounts before writing.
            const bool live = entry.source == connected || env_.signed_in(entry.source, entry.instance) || signer_connected(entry.source);
            if (!live) {
                entry.provider->session() = credentials_[entry.id];
            }
            if (store_ == Store::loading || !live) {
                initialize_sources.push_back(entry.source);
            }
        }
        store_ = Store::ready;
        for (Source source : initialize_sources) {
            start_initialize(source);
        }
        notify_ready();
    }

    Task<void> Accounts::recover_store() {
        if (!needs_store_recovery()) {
            co_return;
        }
        store_ = Store::recovering;
        // If the decryption service is back, merge the other accounts before saving the live sessions.
        auto saved = co_await creds::load(env_.loop);
        if (saved) {
            restore_sessions(std::move(*saved), {});
        } else {
            auto current = snapshot();
            auto result = co_await creds::save(env_.loop, current, creds::SaveMode::back_up_previous);
            if (!result) {
                store_ = Store::unreadable;
                co_return env_.notify(lyren::trf("Could not save credentials: {}", lyren::tr(result.error())), "triangle-alert", true);
            }
            saved_json_ = std::move(current);
            store_ = Store::ready;
            env_.notify(std::string(lyren::tr("Current sign-ins saved")), "circle-check");
        }
        save(true);
        env_.redraw();
    }

    void Accounts::start_initialize(Source source) {
        const auto index = static_cast<size_t>(source);
        if (index < init_tasks_.size()) {
            auto &task = init_tasks_[index];
            task = initialize(source);
            task.await_suspend({}).resume();
        } else {
            spawn(initialize(source));
        }
    }

    Task<void> Accounts::initialize(Source source) {
        auto &provider = env_.provider(source);
        auto r = co_await provider.initialize();
        if (!r) {
            env_.notify(std::format("{}: {}", lyren::tr(platform(source).name), r.error()), "user", true);
        }
        const bool active = source == browser_.active();
        if (active) {
            browser_.ensure();
            browser_.warm(source);
        }
        if (!env_.signed_in(source)) {
            if (source == Source::spotify && library_.shelf(source).account) {
                library_.reset(source);
            }
            co_return;
        }
        if (!active) {
            if (provider.on_demand) {
                if (auto account = co_await provider.account()) {
                    library_.set_account(source, std::move(*account));
                }
                co_return;
            }
            // Give the active platform's initial views and visible covers the network first.
            co_await lyren::sleep{env_.loop, 300ms};
            if (!env_.signed_in(source)) {
                co_return;
            }
        } else if (provider.on_demand) {
            // Browser::ensure() starts the on-demand library load for the active source.
            co_return;
        }
        co_await library_.load(source, source == browser_.active());
    }

    std::string Accounts::snapshot() {
        for (const auto &entry : env_.providers.entries()) {
            if (entry.provider && entry.provider->capabilities.accounts) {
                credentials_[entry.id] = entry.provider->session();
            }
        }
        return creds::to_json(credentials_);
    }

    Task<void> Accounts::write() {
        while (dirty_) {
            const uint64_t gen = save_gen_;
            std::string json = snapshot();
            if (json == saved_json_) {
                dirty_ = false;
                continue;
            }
            auto r = co_await creds::save(env_.loop, json);
            if (!r) {
                env_.notify(lyren::trf("Could not save credentials: {}", r.error()), "triangle-alert", true);
                co_return;
            }
            saved_json_ = std::move(json);
            if (gen == save_gen_) {
                dirty_ = false;
            }
        }
    }

    void Accounts::save(bool immediate) {
        if (store_ != Store::ready) {
            return;
        }
        dirty_ = true;
        ++save_gen_;
        env_.loop.cancel(save_timer_);
        auto start = [this] {
            save_timer_ = 0;
            if (write_task_.done()) {
                write_task_ = write();
                write_task_.await_suspend({}).resume();
            }
        };
        if (immediate) {
            start();
        } else {
            // Routine responses often set several cookies in a row; write once they settle.
            save_timer_ = env_.loop.after(1s, start);
        }
    }

    void Accounts::flush() {
        env_.loop.cancel(save_timer_);
        save_timer_ = 0;
        if (store_ != Store::ready || !dirty_) {
            return;
        }
        std::string json = snapshot();
        if (write_task_.done() && json == saved_json_) {
            dirty_ = false;
            return;
        }
        write_task_ = {};
        if (auto r = creds::save_sync(json); !r) {
            log::warn("credentials: {}", r.error());
        } else {
            saved_json_ = std::move(json);
            dirty_ = false;
        }
    }

    bool Accounts::signer_connected(Source source) const {
        if (env_.signed_in(source) || !env_.provider(source).capabilities.session_import) {
            return false;
        }
        const auto &session = env_.provider(source).session();
        if (source == Source::spotify) {
            const auto it = session.find("service_url");
            return it != session.end() && !it->second.empty();
        }
        const auto it = session.find("signer_url");
        return it != session.end() && !it->second.empty();
    }

    bool Accounts::unpack_json_settings(std::string_view json_text) {
        const auto first = json_text.find_first_not_of(" \t\r\n");
        if (first == json_text.npos || json_text[first] != '{') {
            return false;
        }
        const auto last = json_text.find_last_not_of(" \t\r\n");
        if (json_text[last] != '}') {
            return false;
        }
        StringMap<std::string> map;
        if (glz::read_json(map, json_text.substr(first, last - first + 1))) {
            return false;
        }
        auto first_val = [&](std::string_view a, std::string_view b) {
            const auto v = get(map, a);
            return std::string(v.empty() ? get(map, b) : v);
        };
        if (sign_in_.source == Source::spotify) {
            sign_in_.signer_url = std::string(get(map, "service_url"));
            sign_in_.signer_token = std::string(get(map, "service_token"));
            sign_in_.error.clear();
            sign_in_.check.reset();
            sign_in_.settings = compose_settings();
            return true;
        }
        sign_in_.signer_url = std::string(get(map, "signer_url"));
        sign_in_.signer_token = std::string(get(map, "signer_token"));
        sign_in_.cookie = first_val("cookie", "cookie_jar");
        sign_in_.device_id = first_val("device_id", "custom_device_id");
        sign_in_.iid = first_val("iid", "custom_iid");
        sign_in_.fp = first_val("fp", "custom_fp");
        if (!sign_in_.device_id.empty() || !sign_in_.iid.empty() || !sign_in_.fp.empty()) {
            sign_in_.show_advanced = true;
        }
        sign_in_.error.clear();
        sign_in_.check.reset();
        sign_in_.settings = compose_settings();
        return true;
    }

    std::string Accounts::compose_settings() const {
        StringMap<std::string> out;
        if (sign_in_.source == Source::spotify) {
            out["service_url"] = sign_in_.signer_url;
            if (!sign_in_.signer_token.empty()) {
                out["service_token"] = sign_in_.signer_token;
            }
            return *glz::write_json(out);
        }
        out["signer_url"] = sign_in_.signer_url;
        if (!sign_in_.signer_token.empty()) {
            out["signer_token"] = sign_in_.signer_token;
        }
        if (!sign_in_.cookie.empty()) {
            out["cookie"] = sign_in_.cookie;
        }
        if (!sign_in_.device_id.empty()) {
            out["device_id"] = sign_in_.device_id;
        }
        if (!sign_in_.iid.empty()) {
            out["iid"] = sign_in_.iid;
        }
        if (!sign_in_.fp.empty()) {
            out["fp"] = sign_in_.fp;
        }
        return json::write(out);
    }

    void Accounts::begin(Source source) {
        sign_in_ = {.source = source, .since = env_.now()};
        auto &p = env_.provider(source);
        if (p.capabilities.session_import) {
            const auto &s = p.session();
            if (source == Source::spotify) {
                sign_in_.signer_url = std::string(get(s, "service_url"));
                if (sign_in_.signer_url.empty()) {
                    sign_in_.signer_url = "http://127.0.0.1:8787";
                }
                sign_in_.signer_token = std::string(get(s, "service_token"));
            } else {
                sign_in_.signer_url = std::string(get(s, "signer_url"));
                sign_in_.signer_token = std::string(get(s, "signer_token"));
                sign_in_.cookie = std::string(get(s, "cookie_jar"));
                sign_in_.device_id = std::string(get(s, "custom_device_id"));
                sign_in_.iid = std::string(get(s, "custom_iid"));
                sign_in_.fp = std::string(get(s, "custom_fp"));
                sign_in_.show_advanced = !sign_in_.device_id.empty() || !sign_in_.iid.empty() || !sign_in_.fp.empty();
            }
        } else if (p.capabilities.qr_login) {
            spawn(scan());
        }
    }

    void Accounts::cancel() {
        ++gen_;
        if (sign_in_.source) {
            env_.provider(*sign_in_.source).cancel_login();
        }
        sign_in_ = {.since = env_.now()};
    }

    void Accounts::refresh_code() {
        if (sign_in_.source) {
            spawn(scan());
        }
    }

    void Accounts::import_settings() {
        if (sign_in_.source && !sign_in_.importing) {
            sign_in_.settings = compose_settings();
            spawn(import(*sign_in_.source));
        }
    }

    void Accounts::test_settings() {
        if (sign_in_.source && !sign_in_.importing && !sign_in_.checking) {
            sign_in_.settings = compose_settings();
            spawn(check(*sign_in_.source));
        }
    }

    void Accounts::refresh(Source source) {
        start_initialize(source);
    }

    void Accounts::sign_out(Source source) {
        if (!env_.signed_in(source) && signer_connected(source)) {
            spawn([](Accounts *self, Source source) -> Task<void> {
                self->library_.reset(source);
                co_await self->env_.provider(source).logout();
                self->save(true);
                if (source == self->browser_.active()) {
                    self->browser_.ensure();
                }
                self->env_.notify(std::string(lyren::tr(source == Source::spotify ? "Disconnected Spotify service" : "Disconnected signing service")), "log-out");
                self->env_.redraw();
            }(this, source));
            return;
        }
        spawn(library_.sign_out(source));
    }

    Task<void> Accounts::arrived(Source source, uint64_t gen) {
        if (store_ == Store::loading || store_ == Store::unreadable) {
            co_await load_sessions(source);
            if (gen != gen_) {
                co_return;
            }
        }
        if (const auto index = static_cast<size_t>(source); index < init_tasks_.size()) {
            init_tasks_[index] = {};
        }
        library_.reset(source);
        save(true);
        co_await library_.load(source, source == browser_.active());
        if (gen != gen_) {
            co_return;
        }
        sign_in_ = {.since = env_.now()};
        const auto &account = library_.shelf(source).account;
        if (account) {
            env_.notify(lyren::trf("Signed in as {}", account->name), "circle-check");
        } else if (store_ == Store::ready && env_.provider(source).capabilities.session_import) {
            env_.notify(std::string(lyren::tr("Connection settings saved")), "circle-check");
        }
        if (source == browser_.active()) {
            browser_.ensure();
            browser_.warm(source);
        }
        env_.redraw();
    }

    Task<void> Accounts::import(Source source) {
        const uint64_t gen = ++gen_;
        sign_in_.importing = true;
        sign_in_.error.clear();
        auto result = co_await env_.provider(source).import_session(sign_in_.settings);
        if (gen != gen_) {
            co_return;
        }
        sign_in_.importing = false;
        if (!result) {
            sign_in_.error = result.error();
            co_return env_.redraw();
        }
        co_await arrived(source, gen);
    }

    Task<void> Accounts::check(Source source) {
        const uint64_t gen = ++gen_;
        sign_in_.checking = true;
        sign_in_.error.clear();
        sign_in_.check = SessionCheck{};
        env_.redraw();
        auto result = co_await env_.provider(source).check_session(sign_in_.settings);
        if (gen != gen_) {
            co_return;
        }
        sign_in_.checking = false;
        sign_in_.check = std::move(result);
        env_.redraw();
    }

    Task<void> Accounts::scan() {
        const uint64_t gen = ++gen_;
        const Source source = *sign_in_.source;
        Provider &provider = env_.provider(source);
        provider.cancel_login();
        sign_in_ = {.source = source, .since = sign_in_.since};
        auto code = co_await provider.qr_start();
        if (gen != gen_) {
            co_return;
        }
        if (!code) {
            sign_in_.error = code.error();
            co_return env_.redraw();
        }
        if (!code->image.empty()) {
            sign_in_.image_bytes = std::move(code->image);
            sign_in_.image_gen = ++qr_image_gen_;
        } else if (QRcode *q = QRcode_encodeString(code->text.c_str(), 0, QR_ECLEVEL_H, QR_MODE_8, 1)) {
            sign_in_.size = q->width;
            sign_in_.modules.resize(static_cast<size_t>(q->width) * static_cast<size_t>(q->width));
            for (size_t i = 0; i < sign_in_.modules.size(); ++i) {
                sign_in_.modules[i] = q->data[i] & 1;
            }
            QRcode_free(q);
        } else {
            sign_in_.error = lyren::tr("Could not get a QR code");
            co_return env_.redraw();
        }
        sign_in_.status = QrStatus{};
        env_.redraw();
        while (true) {
            co_await sleep{env_.loop, 2s};
            if (gen != gen_) {
                co_return;
            }
            auto status = co_await provider.qr_poll();
            if (gen != gen_) {
                co_return;
            }
            if (!status) {
                sign_in_.error = status.error();
                co_return env_.redraw();
            }
            sign_in_.status = *status;
            env_.redraw();
            if (status->state == QrState::expired) {
                co_return;
            }
            if (status->state == QrState::confirmed) {
                break;
            }
        }
        co_await arrived(source, gen);
    }

} // namespace lyren
