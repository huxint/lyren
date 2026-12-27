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

    namespace {
        std::string url_host_name(std::string_view url) {
            if (const auto scheme = url.find("://"); scheme != url.npos) {
                url.remove_prefix(scheme + 3);
            }
            return std::string(url.substr(0, url.find('/')));
        }
    } // namespace

    Accounts::Accounts(Env &env, Library &library, Browser &browser, std::move_only_function<void()> on_ready)
    : env_(env),
      library_(library),
      browser_(browser),
      on_ready_(std::move(on_ready)) {
        for (const auto &entry : env_.providers.entries()) {
            if (entry.provider && entry.provider->capabilities.accounts) {
                attach_provider({entry.source, entry.instance}, *entry.provider);
            }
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

    void Accounts::attach_provider(const SourceKey &source, Provider &provider) {
        provider.on_session_changed([this, source] {
            if (!env_.providers.contains(source.source, source.instance)) {
                return;
            }
            const auto &shelf = library_.shelf(source);
            const bool ended = !env_.signed_in(source);
            // The service ended the session: what the account showed goes with it.
            if (ended && (shelf.account || shelf.preference_gen != 0)) {
                if (shelf.account) {
                    env_.notify(std::format("{}: {}", lyren::tr(env_.source_name(source)), lyren::tr("Session expired; sign in again")), "user", true);
                }
                library_.reset(source);
                if (source == browser_.active_key()) {
                    browser_.ensure();
                }
            }
            save(ended);
        });
    }

    bool Accounts::sync_subsonic_config(const SourceKey &source, Provider &provider) const {
        if (source.source != Source::subsonic) {
            return false;
        }
        auto &s = provider.session();
        bool changed = false;
        for (const auto &cfg : env_.config.subsonic) {
            if (cfg.id != source.instance) {
                continue;
            }
            if (!cfg.url.empty() && lyren::get(s, "url") != cfg.url) {
                s["url"] = cfg.url;
                changed = true;
            }
            if (!cfg.username.empty() && lyren::get(s, "username") != cfg.username) {
                s["username"] = cfg.username;
                changed = true;
            }
            break;
        }
        return changed;
    }

    void Accounts::on_provider_added(const SourceKey &source, bool initialize_now) {
        Provider *p = env_.providers.find(source.source, source.instance);
        if (!p) {
            return;
        }
        if (p->capabilities.accounts) {
            attach_provider(source, *p);
            if (store_ == Store::ready && !p->logged_in()) {
                if (auto it = credentials_.find(source.id()); it != credentials_.end()) {
                    p->session() = it->second;
                }
            }
            sync_subsonic_config(source, *p);
        }
        if (initialize_now && store_ != Store::loading) {
            start_initialize(source);
        }
    }

    void Accounts::on_provider_updated(const SourceKey &source, bool initialize_now) {
        Provider *p = env_.providers.find(source.source, source.instance);
        if (!p) {
            return;
        }
        const bool changed = sync_subsonic_config(source, *p);
        if (changed) {
            save(false);
            if (initialize_now && store_ != Store::loading) {
                start_initialize(source);
            }
        }
    }

    void Accounts::on_provider_removed(const SourceKey &source, bool erase_credentials) {
        if (sign_in_.source == source.source && sign_in_.instance == source.instance && !sign_in_.subsonic_creating) {
            cancel();
        }
        init_tasks_.erase(source.id());
        if (Provider *p = env_.providers.find(source.source, source.instance)) {
            p->on_session_changed(nullptr);
            p->cancel_login();
            env_.providers.remove(source.source, source.instance);
        }
        if (erase_credentials) {
            if (credentials_.erase(source.id()) > 0) {
                save(true);
            }
        }
    }

    Task<void> Accounts::load_sessions(std::optional<SourceKey> connected) {
        auto saved = co_await creds::load(env_.loop);
        if (store_ == Store::ready || store_ == Store::recovering) {
            co_return;
        }
        if (saved) {
            co_return restore_sessions(std::move(*saved), std::move(connected));
        }
        store_ = Store::unreadable;
        env_.notify(lyren::trf(connected ? "Could not save credentials: {}" : "Could not read saved credentials: {}", lyren::tr(saved.error())), "triangle-alert", true);
        if (!connected) {
            for (const auto &entry : env_.providers.entries()) {
                if (entry.provider) {
                    sync_subsonic_config({entry.source, entry.instance}, *entry.provider);
                    start_initialize({entry.source, entry.instance});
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

    void Accounts::restore_sessions(creds::Credentials saved, std::optional<SourceKey> connected) {
        credentials_ = std::move(saved);
        saved_json_ = creds::to_json(credentials_);
        std::vector<SourceKey> initialize_sources;
        initialize_sources.reserve(env_.providers.size());
        for (const auto &entry : env_.providers.entries()) {
            if (!entry.provider) {
                continue;
            }
            const SourceKey sk{entry.source, entry.instance};
            if (!entry.provider->capabilities.accounts) {
                initialize_sources.push_back(sk);
                continue;
            }
            // On recovery, keep sign-ins made in this process and restore the other accounts before writing.
            const bool live = (connected && *connected == sk) || env_.signed_in(sk) || signer_connected(sk.source, sk.instance);
            if (!live) {
                entry.provider->session() = credentials_[entry.id];
            }
            sync_subsonic_config(sk, *entry.provider);
            if (store_ == Store::loading || !live) {
                initialize_sources.push_back(sk);
            }
        }
        store_ = Store::ready;
        for (const SourceKey &sk : initialize_sources) {
            start_initialize(sk);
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

    void Accounts::start_initialize(SourceKey source) {
        auto &task = init_tasks_[source.id()];
        task = initialize(std::move(source));
        task.await_suspend({}).resume();
    }

    Task<void> Accounts::initialize(SourceKey source) {
        if (!env_.providers.contains(source.source, source.instance)) {
            co_return;
        }
        auto r = co_await env_.provider(source).initialize();
        if (!env_.providers.contains(source.source, source.instance)) {
            co_return;
        }
        if (!r) {
            env_.notify(std::format("{}: {}", lyren::tr(env_.source_name(source)), r.error()), "user", true);
        }
        const bool active = source == browser_.active_key();
        if (active) {
            browser_.ensure();
            browser_.warm(source);
        }
        if (env_.signed_in(source)) {
            if (!active) {
                // Give the active platform's initial views and visible covers the network first.
                co_await lyren::sleep{env_.loop, 300ms};
                if (!env_.providers.contains(source.source, source.instance) || !env_.signed_in(source)) {
                    co_return;
                }
            }
            co_await library_.load(source, source == browser_.active_key());
        }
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

    bool Accounts::signer_connected(Source source, std::string_view instance) const {
        if (source == Source::subsonic || env_.signed_in(source, instance) || !env_.provider(source, instance).capabilities.session_import) {
            return false;
        }
        const auto &session = env_.provider(source, instance).session();
        const auto it = session.find("signer_url");
        return it != session.end() && !it->second.empty();
    }

    bool Accounts::unpack_json_settings(std::string_view json_text) {
        if (sign_in_.source == Source::subsonic) {
            return false;
        }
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
        if (sign_in_.source == Source::subsonic) {
            out["url"] = sign_in_.subsonic_url;
            if (!sign_in_.subsonic_username.empty()) {
                out["username"] = sign_in_.subsonic_username;
            }
            if (!sign_in_.subsonic_password.empty()) {
                out["password"] = sign_in_.subsonic_password;
            }
            if (!sign_in_.subsonic_api_key.empty()) {
                out["api_key"] = sign_in_.subsonic_api_key;
            }
            if (sign_in_.subsonic_legacy_auth) {
                out["legacy_auth"] = "1";
            }
            return json::write(out);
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

    void Accounts::begin(SourceKey source) {
        sign_in_ = {.source = source.source, .instance = source.instance, .since = env_.now()};
        auto &p = env_.provider(source);
        if (source.source == Source::subsonic) {
            const auto &s = p.session();
            sign_in_.subsonic_name = std::string(env_.source_name(source));
            sign_in_.subsonic_url = std::string(get(s, "url"));
            sign_in_.subsonic_username = std::string(get(s, "username"));
            sign_in_.subsonic_password = std::string(get(s, "password"));
            sign_in_.subsonic_api_key = std::string(get(s, "api_key"));
            sign_in_.subsonic_legacy_auth = get(s, "legacy_auth") == "1";
            if (sign_in_.subsonic_url.empty() || sign_in_.subsonic_username.empty()) {
                for (const auto &cfg : env_.config.subsonic) {
                    if (cfg.id == source.instance) {
                        if (sign_in_.subsonic_url.empty()) {
                            sign_in_.subsonic_url = cfg.url;
                        }
                        if (sign_in_.subsonic_username.empty()) {
                            sign_in_.subsonic_username = cfg.username;
                        }
                        break;
                    }
                }
            }
            sign_in_.show_advanced = !sign_in_.subsonic_api_key.empty() || sign_in_.subsonic_legacy_auth;
        } else if (p.capabilities.session_import) {
            const auto &s = p.session();
            sign_in_.signer_url = std::string(get(s, "signer_url"));
            sign_in_.signer_token = std::string(get(s, "signer_token"));
            sign_in_.cookie = std::string(get(s, "cookie_jar"));
            sign_in_.device_id = std::string(get(s, "custom_device_id"));
            sign_in_.iid = std::string(get(s, "custom_iid"));
            sign_in_.fp = std::string(get(s, "custom_fp"));
            sign_in_.show_advanced = !sign_in_.device_id.empty() || !sign_in_.iid.empty() || !sign_in_.fp.empty();
        } else if (p.capabilities.qr_login) {
            spawn(scan());
        }
    }

    void Accounts::begin_add_subsonic() {
        sign_in_ = {.source = Source::subsonic, .subsonic_creating = true, .since = env_.now()};
    }

    void Accounts::cancel() {
        ++gen_;
        if (sign_in_.source && !sign_in_.subsonic_creating) {
            if (Provider *p = env_.providers.find(*sign_in_.source, sign_in_.instance)) {
                p->cancel_login();
            }
        }
        sign_in_ = {.since = env_.now()};
    }

    void Accounts::set_qr_method(int index) {
        if (!sign_in_.source) {
            return;
        }
        const auto &methods = env_.provider(*sign_in_.source, sign_in_.instance).qr_methods;
        if (index < 0 || static_cast<size_t>(index) >= methods.size() || index == sign_in_.qr_method) {
            return;
        }
        sign_in_.qr_method = index;
        spawn(scan());
    }

    void Accounts::refresh_code() {
        if (sign_in_.source) {
            spawn(scan());
        }
    }

    void Accounts::import_settings() {
        if (sign_in_.source && !sign_in_.importing) {
            sign_in_.settings = compose_settings();
            spawn(import(sign_in_.source_key(), sign_in_.subsonic_creating));
        }
    }

    void Accounts::test_settings() {
        if (sign_in_.source && !sign_in_.importing && !sign_in_.checking) {
            sign_in_.settings = compose_settings();
            spawn(check(sign_in_.source_key(), sign_in_.subsonic_creating));
        }
    }

    void Accounts::sign_out(SourceKey source) {
        if (!env_.signed_in(source) && signer_connected(source.source, source.instance)) {
            spawn([](Accounts *self, SourceKey source) -> Task<void> {
                self->library_.reset(source);
                co_await self->env_.provider(source).logout();
                self->save(true);
                if (source == self->browser_.active_key()) {
                    self->browser_.ensure();
                }
                self->env_.notify(std::string(lyren::tr("Disconnected signing service")), "log-out");
                self->env_.redraw();
            }(this, std::move(source)));
            return;
        }
        spawn(library_.sign_out(std::move(source)));
    }

    void Accounts::remove_subsonic(std::string_view id) {
        if (on_remove_subsonic) {
            on_remove_subsonic(id);
        }
    }

    Task<void> Accounts::arrived(SourceKey source, uint64_t gen) {
        if (store_ == Store::loading || store_ == Store::unreadable) {
            co_await load_sessions(source);
            if (gen != gen_) {
                co_return;
            }
        }
        init_tasks_.erase(source.id());
        library_.reset(source);
        save(true);
        co_await library_.load(source, source == browser_.active_key());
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
        if (source == browser_.active_key()) {
            browser_.ensure();
            browser_.warm(source);
        }
        env_.redraw();
    }

    Task<void> Accounts::import(SourceKey source, bool creating_subsonic) {
        const uint64_t gen = ++gen_;
        sign_in_.importing = true;
        sign_in_.error.clear();
        const std::string settings = sign_in_.settings;
        const std::string display_name = std::string(trim(sign_in_.subsonic_name));
        const std::string username = std::string(trim(sign_in_.subsonic_username));

        if (source.source == Source::subsonic && creating_subsonic) {
            if (!on_probe_subsonic || !on_upsert_subsonic) {
                sign_in_.importing = false;
                sign_in_.error = "Cannot add Subsonic server here";
                co_return env_.redraw();
            }
            auto probe = on_probe_subsonic();
            auto result = co_await probe->import_session(settings);
            if (gen != gen_) {
                co_return;
            }
            if (!result) {
                sign_in_.importing = false;
                sign_in_.error = result.error();
                co_return env_.redraw();
            }
            const std::string norm_url = std::string(lyren::get(probe->session(), "url"));
            Config::SubsonicServer srv{.name = display_name.empty() ? url_host_name(norm_url) : display_name, .url = norm_url, .username = username};
            auto added = on_upsert_subsonic(std::move(srv));
            if (!added) {
                sign_in_.importing = false;
                sign_in_.error = added.error();
                co_return env_.redraw();
            }
            source = {Source::subsonic, std::move(*added)};
            if (Provider *p = env_.providers.find(source.source, source.instance)) {
                p->session() = std::move(probe->session());
            }
            co_await arrived(std::move(source), gen);
            co_return;
        }

        auto result = co_await env_.provider(source).import_session(settings);
        if (gen != gen_) {
            co_return;
        }
        if (!result) {
            sign_in_.importing = false;
            sign_in_.error = result.error();
            co_return env_.redraw();
        }
        if (source.source == Source::subsonic && on_upsert_subsonic) {
            const std::string norm_url = std::string(lyren::get(env_.provider(source).session(), "url"));
            Config::SubsonicServer srv{.id = source.instance, .name = display_name.empty() ? url_host_name(norm_url) : display_name, .url = norm_url, .username = username};
            if (auto updated = on_upsert_subsonic(std::move(srv)); !updated) {
                env_.notify(updated.error(), "triangle-alert", true);
            }
        }
        co_await arrived(std::move(source), gen);
    }

    Task<void> Accounts::check(SourceKey source, bool creating_subsonic) {
        const uint64_t gen = ++gen_;
        sign_in_.checking = true;
        sign_in_.error.clear();
        sign_in_.check = SessionCheck{};
        env_.redraw();
        SessionCheck result;
        if (source.source == Source::subsonic && creating_subsonic) {
            if (!on_probe_subsonic) {
                sign_in_.checking = false;
                sign_in_.error = "Cannot check Subsonic server here";
                co_return env_.redraw();
            }
            auto probe = on_probe_subsonic();
            result = co_await probe->check_session(sign_in_.settings);
        } else {
            result = co_await env_.provider(source).check_session(sign_in_.settings);
        }
        if (gen != gen_) {
            co_return;
        }
        sign_in_.checking = false;
        sign_in_.check = std::move(result);
        env_.redraw();
    }

    Task<void> Accounts::scan() {
        const uint64_t gen = ++gen_;
        const SourceKey source = sign_in_.source_key();
        const int method_idx = sign_in_.qr_method;
        Provider &provider = env_.provider(source);
        provider.cancel_login();
        sign_in_ = {.source = source.source, .instance = source.instance, .since = sign_in_.since, .qr_method = method_idx};
        const std::string_view method =
            method_idx >= 0 && static_cast<size_t>(method_idx) < provider.qr_methods.size() ? provider.qr_methods[static_cast<size_t>(method_idx)].id : std::string_view{};
        auto code = co_await (method.empty() ? provider.qr_start() : provider.qr_start(method));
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
