#pragma once
#include <array>
#include <optional>
#include <string>
#include <vector>

#include "app/env.hpp"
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
            double since = -10;           // when the step on show changed
            // The code to scan: modules row by row, or the service's own encoded image bytes (decoded by the view).
            std::vector<uint8_t> modules;
            int size = 0;
            int qr_method = 0; // selected index in Provider::qr_methods
            std::string image_bytes;
            uint64_t image_gen = 0;
            std::optional<QrStatus> status;
            std::string error;
            std::string settings; // pasted or composed connection settings
            std::string signer_url;
            std::string signer_token;
            std::string cookie;
            std::string device_id;
            std::string iid;
            std::string fp;
            bool show_advanced = false;
            bool show_guide = false;
            bool importing = false;
            bool checking = false;
            std::optional<SessionCheck> check;

            bool has_code() const {
                return !image_bytes.empty() || (size > 0 && !modules.empty());
            }
        };

        Accounts(Env &env, Library &library, Browser &browser, std::move_only_function<void()> on_ready = {});
        ~Accounts();
        Accounts(const Accounts &) = delete;
        Accounts &operator=(const Accounts &) = delete;

        SignIn &sign_in() {
            return sign_in_;
        }
        bool signer_connected(Source source) const;
        bool unpack_json_settings(std::string_view json_text);
        std::string compose_settings() const;
        // Shows the platform's sign-in; one that takes a QR code starts fetching it.
        void begin(Source source);
        // Back to the list of accounts. A late answer cannot sign anyone in.
        void cancel();
        void set_qr_method(int index);
        void refresh_code();
        void import_settings();
        void test_settings();
        void sign_out(Source source);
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
        Task<void> load_sessions(std::optional<Source> connected = {});
        void restore_sessions(creds::Credentials saved, std::optional<Source> connected);
        void notify_ready();
        void start_initialize(Source source);
        Task<void> initialize(Source source);
        Task<void> scan();
        Task<void> import(Source source);
        Task<void> check(Source source);
        // The session is in: the account's data replaces whatever was there.
        Task<void> arrived(Source source, uint64_t gen);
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
        std::array<Task<void>, source_kinds.size()> init_tasks_;
        std::move_only_function<void()> on_ready_;
    };

} // namespace lyren
