#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/env.hpp"
#include "core/string_map.hpp"
#include "sys/creds.hpp"

namespace lyren {

    class Browser;
    class Library;

    // Signing in and out of the platforms, and the credentials that keep the sessions between runs.
    class Accounts {
    public:
        // A sign-in under way: the platform's QR code, or connection settings pasted in.
        struct SignIn {
            std::optional<Source> source; // empty: none is under way
            std::string instance;         // non-empty when editing an existing multi-instance source
            bool subsonic_creating = false;
            double since = -10; // when the step on show changed
            // The code to scan: modules row by row, or the service's own encoded image bytes (decoded by the view).
            std::vector<uint8_t> modules;
            int size = 0;
            int qr_method = 0; // selected index in Provider::qr_methods
            std::string image_bytes;
            uint64_t image_gen = 0;
            std::optional<QrStatus> status;
            std::string error;
            std::string settings; // pasted or composed connection settings
            // Qishui signer/session fields:
            std::string signer_url;
            std::string signer_token;
            std::string cookie;
            std::string device_id;
            std::string iid;
            std::string fp;
            // Subsonic server fields:
            std::string subsonic_name;
            std::string subsonic_url;
            std::string subsonic_username;
            std::string subsonic_password;
            std::string subsonic_api_key;
            bool subsonic_legacy_auth = false;
            bool show_advanced = false;
            bool show_guide = false;
            bool importing = false;
            bool checking = false;
            std::optional<SessionCheck> check;

            SourceKey source_key() const {
                return {source.value_or(Source::netease), instance};
            }
            bool has_code() const {
                return !image_bytes.empty() || (size > 0 && !modules.empty());
            }
        };

        Accounts(Env &env, Library &library, Browser &browser, std::move_only_function<void()> on_ready = {});
        ~Accounts();
        Accounts(const Accounts &) = delete;
        Accounts &operator=(const Accounts &) = delete;

        // Wired by App to probe, persist, and dynamically register/unregister Subsonic servers.
        std::move_only_function<std::unique_ptr<Provider>()> on_probe_subsonic;
        std::move_only_function<Result<std::string>(Config::SubsonicServer)> on_upsert_subsonic;
        std::move_only_function<void(std::string_view id)> on_remove_subsonic;

        SignIn &sign_in() {
            return sign_in_;
        }
        bool signer_connected(Source source, std::string_view instance = {}) const;
        bool unpack_json_settings(std::string_view json_text);
        std::string compose_settings() const;
        // Shows the platform's sign-in; one that takes a QR code starts fetching it.
        void begin(SourceKey source);
        void begin_add_subsonic();
        // Back to the list of accounts. A late answer cannot sign anyone in.
        void cancel();
        void set_qr_method(int index);
        void refresh_code();
        void import_settings();
        void test_settings();
        void sign_out(SourceKey source);
        void remove_subsonic(std::string_view id);
        // Lifecycle hooks for dynamically added/updated/removed multi-instance providers.
        void on_provider_added(const SourceKey &source, bool initialize_now = true);
        void on_provider_updated(const SourceKey &source, bool initialize_now = false);
        void on_provider_removed(const SourceKey &source, bool erase_credentials = true);
        bool needs_store_recovery() const {
            return store_ == Store::unreadable;
        }
        Task<void> recover_store();
        // Synchronously writes any unsaved session changes before shutdown.
        void flush();

    private:
        enum class Store {
            loading,
            ready,
            unreadable,
            recovering
        };
        void attach_provider(const SourceKey &source, Provider &provider);
        bool sync_subsonic_config(const SourceKey &source, Provider &provider) const;
        Task<void> load_sessions(std::optional<SourceKey> connected = {});
        void restore_sessions(creds::Credentials saved, std::optional<SourceKey> connected);
        void notify_ready();
        void start_initialize(SourceKey source);
        Task<void> initialize(SourceKey source);
        Task<void> scan();
        Task<void> import(SourceKey source, bool creating_subsonic);
        Task<void> check(SourceKey source, bool creating_subsonic);
        // The session is in: the account's data replaces whatever was there.
        Task<void> arrived(SourceKey source, uint64_t gen);
        void save(bool immediate = false);
        Task<void> write();
        std::string snapshot();

        Env &env_;
        Library &library_;
        Browser &browser_;
        Store store_ = Store::loading;
        bool dirty_ = false; // session state changed since the last completed write
        creds::Credentials credentials_;
        std::string saved_json_;
        Loop::TimerId save_timer_ = 0;
        uint64_t save_gen_ = 0;
        SignIn sign_in_;
        uint64_t gen_ = 0;          // disowns the sign-in requests under way
        uint64_t qr_image_gen_ = 0; // identifies each QR image payload for the view
        Task<void> load_task_, write_task_;
        StringMap<Task<void>> init_tasks_;
        std::move_only_function<void()> on_ready_;
    };

} // namespace lyren
