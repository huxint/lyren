#include <malloc.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "app/app.hpp"
#include "app/model/updates.hpp"
#include "app/state.hpp"
#include "core/log.hpp"
#include "gfx/context.hpp"
#include "media/types.hpp"
#include "sys/gnome_extension.hpp"
#include "sys/mpris.hpp"
#include "sys/paths.hpp"

namespace {
    std::optional<std::string> normalize_target(std::string_view arg) {
        if (arg.starts_with("http://") || arg.starts_with("https://") || lyren::parse_share_url(arg).has_value()) {
            return std::string(arg);
        }
        std::error_code ec;
        const std::filesystem::path p = lyren::paths::expand_user_path(arg);
        if (std::filesystem::exists(p, ec)) {
            const auto canon = std::filesystem::weakly_canonical(p, ec);
            return lyren::paths::file_uri(ec ? p.lexically_normal() : canon);
        }
        return std::nullopt;
    }
} // namespace

// --debug     debug logging
// --script F  replay synthetic input from F, one command per line (window geometry coordinates):
//             wait MS | move X Y | click X Y [right|double|back|ctrl|shift] | press X Y | release X Y | scroll DY [wheel]
//             key [ctrl+][shift+][alt+]KEYSYM | commit TEXT | preedit TEXT (input method) | shot FILE.png (next frame)
//             exec SHELL-COMMAND | resize W H | quit; "lyrics move|click|press|release|shot …" targets the desktop lyrics
int main(int argc, char **argv) {
    std::vector<std::string> script;
    std::vector<std::string> initial_uris;
    std::optional<lyren::RemoteCommand> remote_cmd;
    bool scripted = false;
    bool purge_cli = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--help" || a == "-h") {
            std::println("Usage: lyren [--version] [--toggle | --next | --prev | --lyrics | --open URL|PATH | --purge] [--debug] [--script FILE] [URL|PATH...]");
            return 0;
        }
        if (a == "--version" || a == "-v") {
            std::println("lyren {}", lyren::app_version());
            return 0;
        }
        if (a == "--purge") {
            purge_cli = true;
        } else if (a == "--debug") {
            lyren::log::min_level = lyren::log::Level::debug;
        } else if (a == "--toggle") {
            remote_cmd = lyren::RemoteCommand::toggle;
        } else if (a == "--next") {
            remote_cmd = lyren::RemoteCommand::next;
        } else if (a == "--prev" || a == "--previous") {
            remote_cmd = lyren::RemoteCommand::previous;
        } else if (a == "--lyrics") {
            remote_cmd = lyren::RemoteCommand::lyrics;
        } else if (a == "--open") {
            if (i + 1 >= argc) {
                std::println(stderr, "lyren: --open requires a URL or file path");
                return 2;
            }
            std::string_view val = argv[++i];
            if (auto target = normalize_target(val)) {
                initial_uris.push_back(std::move(*target));
            } else {
                std::println(stderr, "lyren: not a recognized URL or existing path: {}", val);
                return 2;
            }
        } else if (a == "--script") {
            if (i + 1 >= argc) {
                std::println(stderr, "lyren: --script requires a file path");
                return 1;
            }
            scripted = true;
            const char *path = argv[++i];
            std::ifstream in(path);
            if (!in) {
                std::println(stderr, "lyren: cannot open script: {}", path);
                return 1;
            }
            for (std::string line; std::getline(in, line);) {
                script.push_back(std::move(line));
            }
        } else if (!a.starts_with('-')) {
            if (auto target = normalize_target(a)) {
                initial_uris.push_back(std::move(*target));
            } else {
                std::println(stderr, "lyren: not a recognized URL or existing path: {}", a);
                return 2;
            }
        } else {
            std::println(stderr, "lyren: unknown option: {}", a);
            return 2;
        }
    }
    if (scripted && script.empty()) {
        return 0;
    }
    mallopt(M_ARENA_MAX, 2);

    // Signals arrive through the loop; threads created later inherit the blocked mask.
    signal(SIGPIPE, SIG_IGN);
    struct sigaction chld{};
    chld.sa_handler = SIG_DFL;
    chld.sa_flags = SA_NOCLDWAIT;
    sigaction(SIGCHLD, &chld, nullptr);
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);

    lyren::Loop loop;
    lyren::Bus bus(loop);
    if (purge_cli) {
        if (lyren::instance_running(bus)) {
            std::println(stderr, "lyren: another instance is running; quit it first or use Settings -> General -> User data");
            return 1;
        }
        lyren::GnomeExtension::uninstall_sync(bus);
        const bool ok = lyren::paths::remove_user_data_dirs(lyren::paths::user_data_dirs());
        if (!ok) {
            std::println(stderr, "lyren: some user data directories could not be removed");
            return 1;
        }
        std::println("lyren: all user data and configuration removed");
        return 0;
    }
    if (remote_cmd) {
        if (!bus.get() || !lyren::send_remote_command(bus, *remote_cmd)) {
            std::println(stderr, "lyren: no running instance responded");
            return 1;
        }
        return 0;
    }
    // One Lyren per session: a second launch brings the running one forward and leaves. Scripted runs never do.
    if (!scripted && bus.get() && lyren::hand_over_to_running(bus, initial_uris)) {
        lyren::log::info("Lyren is already running; brought it forward");
        return 0;
    }

    lyren::ConfigFile config = lyren::load_config();
    lyren::gfx::select_driver(config.config.gpu.device);
    loop.watch(sfd, EPOLLIN, [&](uint32_t) {
        signalfd_siginfo info;
        read(sfd, &info, sizeof info);
        loop.quit();
    });
    bool purge = false;
    {
        lyren::App app(loop, bus, std::move(config), std::move(script), std::move(initial_uris));
        loop.run();
        purge = app.purge_requested();
    }
    if (purge) {
        // App and all background workers/SQLite handles are now destroyed; remove owned directories cleanly.
        lyren::cancel_state_writes();
        lyren::GnomeExtension::uninstall_sync(bus);
        lyren::paths::remove_user_data_dirs(lyren::paths::user_data_dirs());
    }
    return 0;
}
