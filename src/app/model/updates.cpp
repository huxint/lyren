#include "app/model/updates.hpp"

#include <glaze/glaze.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <utility>

#include "core/i18n.hpp"
#include "core/log.hpp"
#include "core/string_map.hpp"

namespace lyren {

    namespace {
        constexpr std::string_view release_tag_base = "https://github.com/huxint/lyren/releases/tag/";

        bool parse_nonneg_int(std::string_view sv, int &out) {
            if (sv.empty() || sv.front() < '0' || sv.front() > '9') {
                return false;
            }
            int v = 0;
            const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
            if (ec != std::errc{} || ptr != sv.data() + sv.size() || v < 0) {
                return false;
            }
            out = v;
            return true;
        }

        std::strong_ordering compare_prerelease(std::string_view a, std::string_view b) {
            while (!a.empty() || !b.empty()) {
                if (a.empty()) {
                    return std::strong_ordering::less;
                }
                if (b.empty()) {
                    return std::strong_ordering::greater;
                }
                const size_t da = a.find('.'), db = b.find('.');
                const std::string_view pa = a.substr(0, da), pb = b.substr(0, db);
                int na = 0, nb = 0;
                const bool ia = parse_nonneg_int(pa, na), ib = parse_nonneg_int(pb, nb);
                if (ia && ib) {
                    if (auto cmp = na <=> nb; cmp != 0) {
                        return cmp;
                    }
                } else if (ia != ib) {
                    return ia ? std::strong_ordering::less : std::strong_ordering::greater;
                } else if (auto cmp = pa <=> pb; cmp != 0) {
                    return cmp;
                }
                a = da == std::string_view::npos ? std::string_view{} : a.substr(da + 1);
                b = db == std::string_view::npos ? std::string_view{} : b.substr(db + 1);
            }
            return std::strong_ordering::equal;
        }

        struct ReleasePayload {
            std::string tag_name;
        };

        std::optional<std::string> parse_tag_from_response(const net::Response &res) {
            if (res.status >= 300 && res.status < 400 && !res.location.empty()) {
                if (auto tag = extract_release_tag(res.location)) {
                    return tag;
                }
            }
            if (res.status == 200) {
                if (!res.body.empty()) {
                    ReleasePayload payload;
                    if (!glz::read<glz::opts{.error_on_unknown_keys = false}>(payload, res.body) && !payload.tag_name.empty()) {
                        return std::move(payload.tag_name);
                    }
                }
                if (!res.url.empty()) {
                    return extract_release_tag(res.url);
                }
            }
            return std::nullopt;
        }
    } // namespace

    std::string_view app_version() {
        return LYREN_VERSION;
    }

    std::strong_ordering Version::operator<=>(const Version &other) const {
        if (auto c = major <=> other.major; c != 0) {
            return c;
        }
        if (auto c = minor <=> other.minor; c != 0) {
            return c;
        }
        if (auto c = patch <=> other.patch; c != 0) {
            return c;
        }
        if (prerelease.empty() != other.prerelease.empty()) {
            return prerelease.empty() ? std::strong_ordering::greater : std::strong_ordering::less;
        }
        return compare_prerelease(prerelease, other.prerelease);
    }

    std::optional<Version> parse_version(std::string_view text) {
        text = trim(text);
        if (text.starts_with('v') || text.starts_with('V')) {
            text.remove_prefix(1);
        }
        if (const size_t plus = text.find('+'); plus != std::string_view::npos) {
            text = text.substr(0, plus);
        }
        std::string_view pre;
        if (const size_t dash = text.find('-'); dash != std::string_view::npos) {
            pre = text.substr(dash + 1);
            if (pre.empty()) {
                return std::nullopt;
            }
            text = text.substr(0, dash);
        }
        const size_t d1 = text.find('.');
        if (d1 == std::string_view::npos) {
            return std::nullopt;
        }
        const size_t d2 = text.find('.', d1 + 1);
        if (d2 == std::string_view::npos || text.find('.', d2 + 1) != std::string_view::npos) {
            return std::nullopt;
        }
        Version v;
        if (!parse_nonneg_int(text.substr(0, d1), v.major) || !parse_nonneg_int(text.substr(d1 + 1, d2 - d1 - 1), v.minor) || !parse_nonneg_int(text.substr(d2 + 1), v.patch)) {
            return std::nullopt;
        }
        v.prerelease.assign(pre);
        return v;
    }

    std::optional<std::string> extract_release_tag(std::string_view url) {
        constexpr std::string_view marker = "/releases/tag/";
        const size_t pos = url.find(marker);
        if (pos == std::string_view::npos) {
            return std::nullopt;
        }
        std::string_view tail = url.substr(pos + marker.size());
        const size_t end = tail.find_first_of("/?#");
        if (end != std::string_view::npos) {
            tail = tail.substr(0, end);
        }
        tail = trim(tail);
        if (tail.empty()) {
            return std::nullopt;
        }
        return std::string(tail);
    }

    Updates::Updates(Env &env, std::string_view current, std::string notified_version, std::string endpoint)
    : env_(env),
      current_(current),
      notified_version_(std::move(notified_version)),
      endpoint_(std::move(endpoint)) {}

    Updates::~Updates() {
        life_.reset();
        if (req_) {
            env_.http.cancel(std::exchange(req_, 0));
        }
    }

    void Updates::check(bool automatic) {
        if (status_ == Status::checking) {
            return;
        }
        if (req_) {
            env_.http.cancel(std::exchange(req_, 0));
        }
        const uint64_t gen = ++gen_;
        status_ = Status::checking;
        env_.redraw();

        net::Request req{
            .url = endpoint_,
            .headers = {"Accept: application/json"},
            .follow_redirects = false,
            .max_bytes = 64u << 10,
        };
        Loop *loop = &env_.loop;
        std::weak_ptr<int> alive = life_;
        req_ = env_.http.request(std::move(req), [this, loop, alive = std::move(alive), gen, automatic](net::Response res) mutable {
            if (alive.expired()) {
                return;
            }
            loop->post([this, alive = std::move(alive), gen, automatic, res = std::move(res)]() mutable {
                if (alive.expired() || gen != gen_) {
                    return;
                }
                req_ = 0;
                finish(gen, automatic, std::move(res));
            });
        });
    }

    void Updates::finish(uint64_t gen, bool automatic, net::Response res) {
        if (gen != gen_) {
            return;
        }
        auto fail = [&](std::string_view reason) {
            log::debug("update check failed: {}", reason);
            status_ = automatic ? Status::idle : Status::failed;
            env_.redraw();
        };
        if (!res.error.empty()) {
            return fail(res.error);
        }
        const auto tag = parse_tag_from_response(res);
        if (!tag) {
            return fail(std::format("HTTP {} without release tag", res.status));
        }
        const auto latest = parse_version(*tag);
        const auto cur = parse_version(current_);
        if (!latest || !cur) {
            return fail(std::format("unrecognized version tag '{}'", *tag));
        }
        if (latest->prerelease.empty() && *latest > *cur) {
            latest_ = std::format("{}.{}.{}", latest->major, latest->minor, latest->patch);
            const std::string_view prefix = (tag->starts_with('v') || tag->starts_with('V')) ? std::string_view(*tag).substr(0, 1) : std::string_view{};
            release_url_ = std::format("{}{}{}", release_tag_base, prefix, latest_);
            status_ = Status::available;
            log::info("update available: v{} (current v{})", latest_, current_);
            if (automatic && latest_ != notified_version_) {
                notified_version_ = latest_;
                if (on_change) {
                    on_change();
                }
                env_.notify(lyren::trf("Lyren v{} is available", latest_), "download", false, std::string(lyren::tr("View release")), [this] {
                    open_release();
                });
            }
        } else {
            latest_.clear();
            release_url_.clear();
            status_ = Status::up_to_date;
        }
        env_.redraw();
    }

    void Updates::open_release() {
        if (on_open) {
            on_open(release_url_.empty() ? std::string_view("https://github.com/huxint/lyren/releases") : std::string_view(release_url_));
        }
    }

} // namespace lyren
