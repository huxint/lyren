#include "wl/clipboard.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/epoll.h>
#include <unistd.h>

#include <cerrno>
#include <array>
#include <memory>
#include <string_view>

#include "core/encoding.hpp"
#include "core/loop.hpp"
#include "core/string_map.hpp"
#include "wl/display.hpp"

namespace lyren::wl {

    namespace {
        std::vector<std::string> parse_uri_list(std::string_view text) {
            std::vector<std::string> out;
            while (!text.empty()) {
                const size_t nl = text.find('\n');
                std::string_view line = trim(nl == text.npos ? text : text.substr(0, nl));
                text = nl == text.npos ? std::string_view{} : text.substr(nl + 1);
                if (line.empty() || line.starts_with('#')) {
                    continue;
                }
                if (line.starts_with("file://")) {
                    std::string_view rest = line.substr(7);
                    // Strip optional localhost authority ("file://localhost/path" -> "/path").
                    if (rest.starts_with("localhost/")) {
                        rest.remove_prefix(9);
                    }
                    std::string decoded = encoding::url_decode(rest);
                    if (!decoded.empty()) {
                        out.push_back("file://" + decoded);
                    }
                } else {
                    out.emplace_back(line);
                }
            }
            return out;
        }
    } // namespace

    static Clipboard *self(void *data) {
        return static_cast<Clipboard *>(data);
    }
    static constexpr std::array text_types = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};

    static const wl_data_offer_listener offer_listener{
        .offer =
            [](void *d, wl_data_offer *o, const char *mime) {
                self(d)->offer_mime(o, mime);
            },
        .source_actions = [](void *, wl_data_offer *, uint32_t) {},
        .action = [](void *, wl_data_offer *, uint32_t) {},
    };

    static const wl_data_device_listener device_listener{
        .data_offer =
            [](void *d, wl_data_device *, wl_data_offer *o) {
                wl_data_offer_add_listener(o, &offer_listener, d);
            },
        .enter =
            [](void *d, wl_data_device *, uint32_t serial, wl_surface *, wl_fixed_t, wl_fixed_t, wl_data_offer *o) {
                self(d)->drag_enter(o, serial);
            },
        .leave =
            [](void *d, wl_data_device *) {
                self(d)->drag_leave();
            },
        .motion =
            [](void *d, wl_data_device *, uint32_t, wl_fixed_t, wl_fixed_t) {
                self(d)->drag_motion();
            },
        .drop =
            [](void *d, wl_data_device *) {
                self(d)->drag_drop();
            },
        .selection =
            [](void *d, wl_data_device *, wl_data_offer *o) {
                self(d)->new_selection(o);
            },
    };

    static const wl_data_source_listener source_listener{
        .target = [](void *, wl_data_source *, const char *) {},
        .send =
            [](void *d, wl_data_source *, const char *, int32_t fd) {
                self(d)->send(fd);
            },
        .cancelled =
            [](void *d, wl_data_source *) {
                self(d)->cancelled();
            },
        .dnd_drop_performed = [](void *, wl_data_source *) {},
        .dnd_finished = [](void *, wl_data_source *) {},
        .action = [](void *, wl_data_source *, uint32_t) {},
    };

    Clipboard::Clipboard(Display &display)
    : display_(display) {
        signal(SIGPIPE, SIG_IGN);
        if (!display_.data_device_manager) {
            return;
        }
        device_ = wl_data_device_manager_get_data_device(display_.data_device_manager, display_.seat);
        wl_data_device_add_listener(device_, &device_listener, this);
    }

    Clipboard::~Clipboard() {
        for (auto &[fd, _] : sending_) {
            display_.loop.unwatch(fd);
            close(fd);
        }
        sending_.clear();
        for (auto &[fd, in] : reading_) {
            display_.loop.unwatch(fd);
            close(fd);
            if (in.dnd_offer) {
                wl_data_offer_destroy(in.dnd_offer);
            }
        }
        reading_.clear();
        if (source_) {
            wl_data_source_destroy(source_);
        }
        for (auto &[offer, mime] : mimes_) {
            wl_data_offer_destroy(offer);
        }
        mimes_.clear();
        uri_offers_.clear();
        if (device_) {
            wl_data_device_release(device_);
        }
    }

    void Clipboard::offer_mime(wl_data_offer *offer, const char *mime) {
        if (!mime) {
            return;
        }
        auto &best = mimes_[offer];
        if (std::string_view(mime) == "text/uri-list") {
            uri_offers_.insert(offer);
            return;
        }
        for (const char *t : text_types) {
            if (best == t) {
                return;
            }
            if (std::string_view(mime) == t) {
                best = t;
                return;
            }
        }
    }

    void Clipboard::new_selection(wl_data_offer *offer) {
        if (selection_ && selection_ != offer) {
            mimes_.erase(selection_);
            uri_offers_.erase(selection_);
            wl_data_offer_destroy(selection_);
        }
        selection_ = offer;
    }

    void Clipboard::drag_enter(wl_data_offer *offer, uint32_t serial) {
        drag_leave();
        drag_ = offer;
        drag_serial_ = serial;
        drag_motion();
    }

    void Clipboard::drag_motion() {
        if (!drag_) {
            return;
        }
        const bool accepts = on_drop && uri_offers_.contains(drag_);
        wl_data_offer_accept(drag_, drag_serial_, accepts ? "text/uri-list" : nullptr);
        if (accepts && wl_proxy_get_version(reinterpret_cast<wl_proxy *>(drag_)) >= 3) {
            wl_data_offer_set_actions(drag_, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        }
    }

    void Clipboard::drag_drop() {
        wl_data_offer *offer = std::exchange(drag_, nullptr);
        if (!offer) {
            return;
        }
        const bool accepts = on_drop && uri_offers_.contains(offer);
        mimes_.erase(offer);
        uri_offers_.erase(offer);
        if (!accepts) {
            wl_data_offer_destroy(offer);
            return;
        }
        read_offer(
            offer, "text/uri-list",
            [this](std::string payload) {
                if (on_drop) {
                    auto uris = parse_uri_list(payload);
                    if (!uris.empty()) {
                        on_drop(std::move(uris));
                    }
                }
            },
            offer);
    }

    void Clipboard::drag_leave() {
        if (!drag_) {
            return;
        }
        mimes_.erase(drag_);
        uri_offers_.erase(drag_);
        wl_data_offer_destroy(drag_);
        drag_ = nullptr;
    }

    void Clipboard::set_text(std::string text, uint32_t serial) {
        if (!device_) {
            return;
        }
        if (source_) {
            wl_data_source_destroy(source_);
        }
        text_ = std::move(text);
        source_ = wl_data_device_manager_create_data_source(display_.data_device_manager);
        wl_data_source_add_listener(source_, &source_listener, this);
        for (const char *t : text_types) {
            wl_data_source_offer(source_, t);
        }
        wl_data_device_set_selection(device_, source_, serial);
    }

    void Clipboard::set_data(std::string data, std::string mime, uint32_t serial) {
        if (!device_ || mime.empty()) {
            return;
        }
        if (source_) {
            wl_data_source_destroy(source_);
        }
        text_ = std::move(data);
        source_ = wl_data_device_manager_create_data_source(display_.data_device_manager);
        wl_data_source_add_listener(source_, &source_listener, this);
        wl_data_source_offer(source_, mime.c_str());
        wl_data_device_set_selection(device_, source_, serial);
    }

    void Clipboard::send(int fd) {
        const int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
            fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
        size_t off = 0;
        while (off < text_.size()) {
            const ssize_t n = write(fd, text_.data() + off, text_.size() - off);
            if (n > 0) {
                off += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                sending_[fd] = {std::make_shared<const std::string>(text_), off};
                display_.loop.watch(fd, EPOLLOUT, [this, fd](uint32_t events) {
                    auto it = sending_.find(fd);
                    if (it == sending_.end()) {
                        return;
                    }
                    auto &out = it->second;
                    bool keep_waiting = false;
                    if (!(events & (EPOLLERR | EPOLLHUP))) {
                        while (out.offset < out.bytes->size()) {
                            const ssize_t k = write(fd, out.bytes->data() + out.offset, out.bytes->size() - out.offset);
                            if (k > 0) {
                                out.offset += static_cast<size_t>(k);
                                continue;
                            }
                            if (k < 0 && errno == EINTR) {
                                continue;
                            }
                            keep_waiting = k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
                            break;
                        }
                    }
                    if (keep_waiting && out.offset < out.bytes->size()) {
                        return;
                    }
                    sending_.erase(it);
                    display_.loop.unwatch(fd);
                    close(fd);
                });
                return;
            }
            break;
        }
        close(fd);
    }

    void Clipboard::cancelled() {
        wl_data_source_destroy(source_);
        source_ = nullptr;
    }

    void Clipboard::get_text(std::move_only_function<void(std::string)> fn) {
        auto mime = selection_ ? mimes_.find(selection_) : mimes_.end();
        if (mime == mimes_.end() || mime->second.empty()) {
            fn({});
            return;
        }
        read_offer(selection_, mime->second.c_str(), std::move(fn));
    }

    bool Clipboard::read_offer(wl_data_offer *offer, const char *mime, std::move_only_function<void(std::string)> fn, wl_data_offer *owned_dnd_offer) {
        std::array<int, 2> fds;
        if (pipe2(fds.data(), O_CLOEXEC | O_NONBLOCK) < 0) {
            if (owned_dnd_offer) {
                wl_data_offer_destroy(owned_dnd_offer);
                wl_display_flush(display_.display);
            }
            if (fn) {
                fn({});
            }
            return false;
        }
        wl_data_offer_receive(offer, mime, fds[1]);
        close(fds[1]);
        wl_display_flush(display_.display);
        // The owner may be this very process, so read from the loop instead of blocking.
        int rfd = fds[0];
        reading_[rfd] = {{}, std::move(fn), owned_dnd_offer};
        display_.loop.watch(rfd, EPOLLIN, [this, rfd](uint32_t) {
            static constexpr size_t max_paste_bytes = 4u << 20;
            auto it = reading_.find(rfd);
            if (it == reading_.end()) {
                return;
            }
            std::array<char, 4096> chunk;
            ssize_t n = 0;
            bool overflow = false;
            for (;;) {
                n = read(rfd, chunk.data(), chunk.size());
                if (n > 0) {
                    const size_t room = max_paste_bytes - std::min(it->second.text.size(), max_paste_bytes);
                    it->second.text.append(chunk.data(), std::min(static_cast<size_t>(n), room));
                    if (static_cast<size_t>(n) > room) {
                        overflow = true;
                        break;
                    }
                    continue;
                }
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            if (!overflow && n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return;
            }
            auto incoming = std::move(it->second);
            reading_.erase(it);
            display_.loop.unwatch(rfd);
            close(rfd);
            if (incoming.dnd_offer) {
                if (wl_proxy_get_version(reinterpret_cast<wl_proxy *>(incoming.dnd_offer)) >= 3) {
                    wl_data_offer_finish(incoming.dnd_offer);
                }
                wl_data_offer_destroy(incoming.dnd_offer);
                wl_display_flush(display_.display);
            }
            if (incoming.done) {
                incoming.done(std::move(incoming.text));
            }
        });
        return true;
    }

} // namespace lyren::wl
