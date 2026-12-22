#include <doctest/doctest.h>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <format>
#include <future>
#include <memory>
#include <ranges>
#include <string_view>
#include <thread>

#include "async.hpp"
#include "audio/spool.hpp"
#include "core/task.hpp"
#include "net/fetch.hpp"
#include "http_server.hpp"

using namespace lyren;
using test::ok;
using test::Server;

namespace {

    net::Response request_with_retry(net::Request req, net::Retry retry) {
        Loop loop;
        net::Http http;
        return test::run(loop, net::fetch_retry(loop, http, std::move(req), retry));
    }

} // namespace

TEST_CASE("network reads retry a dropped response with the original request body") {
    std::atomic<size_t> requests{0};
    const std::string body = R"({"query":"周杰伦"})";
    Server server([&](std::string_view request) {
        if (++requests == 1) {
            return std::string{};
        }
        return ok(request.substr(request.find("\r\n\r\n") + 4));
    });
    const auto response = request_with_retry({.url = server.url(), .body = body}, net::Retry::network);
    CHECK(requests == 2);
    CHECK(response.status == 200);
    CHECK(response.body == body);
    CHECK(response.error.empty());
}

TEST_CASE("a burst of canceled transfers leaves the delayed stream and its deadline intact") {
    std::atomic<int> unwanted = 0;
    Server server([&](std::string_view request) {
        if (request.contains("/cancel")) {
            ++unwanted;
        }
        return ok("payload");
    });
    std::promise<long> completed;
    auto result = completed.get_future();
    net::Http http;
    // Queue the batch from one network callback so cancellation precedes dispatch, independent of thread timing.
    http.request({.url = server.url()}, [&](net::Response) {
        auto stream = [&](bool keep) {
            auto done = [&, keep](long status, std::string) {
                if (keep) {
                    completed.set_value(status);
                } else {
                    ++unwanted;
                }
            };
            return http.stream({.url = server.url() + (keep ? "/keep" : "/cancel"), .delay = 10ms},
                               {.head = [](uint64_t, uint64_t) {}, .data = [](uint64_t, std::span<const std::byte>) {}, .done = done});
        };
        std::array<net::Http::Id, 24> canceled;
        for (auto [i, id] : std::views::enumerate(canceled)) {
            id = stream(false);
            if (i == 8) {
                stream(true);
            }
        }
        for (auto id : canceled | std::views::reverse) {
            http.cancel(id);
        }
    });
    REQUIRE(result.wait_for(3s) == std::future_status::ready);
    CHECK(result.get() == 200);
    CHECK(unwanted == 0);
}

TEST_CASE("fetch resumes on the loop thread and preserves cookies across redirects") {
    const std::string body = "歌词已就绪";
    Server server([&](std::string_view request) {
        if (request.starts_with("GET /redirect ")) {
            return std::string("HTTP/1.1 302 Found\r\nLocation: /final\r\nSet-Cookie: first=one; Path=/\r\n"
                               "Content-Length: 0\r\nConnection: close\r\n\r\n");
        }
        return std::format("HTTP/1.1 200 OK\r\nSet-Cookie: second=two; Path=/\r\nContent-Length: {}\r\n"
                           "Connection: close\r\n\r\n{}",
                           body.size(), body);
    });
    Loop loop;
    std::optional<net::Response> result;
    std::thread::id resumed_on;
    net::Http http;
    loop.after(2s, [&] {
        loop.quit();
    });
    spawn([](Loop *loop, net::Http *http, std::string url, std::optional<net::Response> *result, std::thread::id *resumed_on) -> Task<void> {
        *result = co_await net::fetch{*loop, *http, {.url = std::move(url)}};
        *resumed_on = std::this_thread::get_id();
        loop->quit();
    }(&loop, &http, server.url() + "/redirect", &result, &resumed_on));
    loop.run();
    REQUIRE(result.has_value());
    CHECK(result->status == 200);
    CHECK(result->body == body);
    CHECK(result->error.empty());
    CHECK(result->cookies == std::vector<std::string>{"first=one; Path=/", "second=two; Path=/"});
    CHECK(result->location.empty());
    CHECK(resumed_on == std::this_thread::get_id());
}

TEST_CASE("cookie sessions preserve domain and path scopes across separate requests") {
    Server server([](std::string_view request) {
        auto response = ok(request);
        std::string cookies;
        if (request.starts_with("GET /qr ")) {
            cookies = "Set-Cookie: qrsig=QR; Domain=login.example.test; Path=/; HttpOnly\r\n"
                      "Set-Cookie: common=shared; Domain=example.test; Path=/\r\n"
                      "Set-Cookie: p_skey=old; Domain=example.test; Path=/\r\n";
        } else if (request.starts_with("GET /confirm ")) {
            // Clearing the parent domain's cookie must not erase the new auth-domain cookie.
            cookies = "Set-Cookie: p_skey=new; Domain=auth.example.test; Path=/\r\n"
                      "Set-Cookie: p_skey=; Domain=example.test; Path=/; Max-Age=0\r\n"
                      "Set-Cookie: path_only=private; Domain=auth.example.test; Path=/private\r\n"
                      "Set-Cookie: foreign=blocked; Domain=unrelated.test; Path=/\r\n";
        }
        response.insert(response.find("\r\n") + 2, cookies);
        return response;
    });
    net::Http http;
    auto fetch = [&](std::string path, std::string host, net::CookieJar cookies) {
        auto result = std::make_shared<std::promise<net::Response>>();
        auto ready = result->get_future();
        // Host selects the cookie origin; the connection always stays on 127.0.0.1.
        http.request({.url = server.url() + path, .headers = {"Host: " + host}, .cookie_jar = std::move(cookies)}, [result](net::Response r) {
            result->set_value(std::move(r));
        });
        REQUIRE(ready.wait_for(2s) == std::future_status::ready);
        auto response = ready.get();
        REQUIRE(response.error.empty());
        REQUIRE(response.status == 200);
        return response;
    };
    auto qr = fetch("/qr", "login.example.test", {});
    CHECK(qr.cookie_jar.get("qrsig", "login.example.test") == "QR");
    auto confirmed = fetch("/confirm", "auth.example.test", qr.cookie_jar);
    CHECK(confirmed.body.contains("common=shared"));
    CHECK_FALSE(confirmed.body.contains("qrsig=QR"));
    CHECK(confirmed.cookie_jar.get("p_skey", "auth.example.test") == "new");
    CHECK(confirmed.cookie_jar.get("p_skey", "login.example.test").empty());
    CHECK(confirmed.cookie_jar.get("path_only", "auth.example.test", "/private/item") == "private");
    CHECK(confirmed.cookie_jar.get("path_only", "auth.example.test", "/privately").empty());
    auto authorized = fetch("/oauth", "auth.example.test", confirmed.cookie_jar);
    CHECK(authorized.body.contains("p_skey=new"));
    CHECK_FALSE(authorized.body.contains("p_skey=old"));
    CHECK_FALSE(authorized.body.contains("qrsig=QR"));
    CHECK_FALSE(authorized.body.contains("path_only="));
    CHECK_FALSE(authorized.body.contains("foreign="));
    auto login = fetch("/done", "login.example.test", authorized.cookie_jar);
    CHECK(login.body.contains("qrsig=QR"));
    CHECK_FALSE(login.body.contains("p_skey="));
}

TEST_CASE("imported Cookie jars retain scope, expiry and signing header order") {
    auto jar = net::CookieJar::from_netscape("# Netscape HTTP Cookie File\n"
                                             ".example.test\tTRUE\t/\tFALSE\t0\tcommon\tshared\n"
                                             "#HttpOnly_api.example.test\tFALSE\t/luna\tTRUE\t0\tsessionid\tprivate\n"
                                             "api.example.test\tFALSE\t/\tFALSE\t1\texpired\told\n"
                                             "unrelated.test\tFALSE\t/\tFALSE\t0\tforeign\tsecret\n"
                                             "invalid cookie line\n");
    CHECK(jar.header("api.example.test", "/luna/pc/me") == "sessionid=private; common=shared");
    CHECK(jar.header("api.example.test", "/luna/pc/me", false) == "common=shared");
    CHECK(jar.header("api.example.test", "/lunatic") == "common=shared");
    CHECK(jar.header("other.example.test", "/luna") == "common=shared");
    CHECK(jar.header("notexample.test", "/").empty());
    CHECK(jar.header("another.test", "/").empty());
    CHECK(jar.header("sub.api.example.test", "/luna") == "common=shared");
    const auto restored = net::CookieJar::from_netscape(jar.netscape());
    CHECK(restored.header("api.example.test", "/luna/pc/me") == jar.header("api.example.test", "/luna/pc/me"));
}

TEST_CASE("concurrent cookie responses merge deltas without clobbering sibling updates") {
    const auto baseline = net::CookieJar::from_netscape(".example.test\tTRUE\t/\tFALSE\t0\tcommon\tshared\n"
                                                        "api.example.test\tFALSE\t/\tFALSE\t0\tstale\told\n");
    const auto after_a = net::CookieJar::from_netscape(".example.test\tTRUE\t/\tFALSE\t0\tcommon\tshared\n"
                                                       "api.example.test\tFALSE\t/\tFALSE\t0\ttoken_a\tone\n");
    const auto after_b = net::CookieJar::from_netscape(".example.test\tTRUE\t/\tFALSE\t0\tcommon\tshared\n"
                                                       "api.example.test\tFALSE\t/\tFALSE\t0\tstale\told\n"
                                                       "#HttpOnly_api.example.test\tFALSE\t/\tTRUE\t0\ttoken_b\ttwo\n");
    for (bool a_first : {true, false}) {
        CAPTURE(a_first);
        net::CookieJar merged = baseline;
        if (a_first) {
            merged.merge(baseline, after_a);
            merged.merge(baseline, after_b);
        } else {
            merged.merge(baseline, after_b);
            merged.merge(baseline, after_a);
        }
        CHECK(merged.get("common", "api.example.test") == "shared");
        CHECK(merged.get("token_a", "api.example.test") == "one");
        CHECK(merged.get("token_b", "api.example.test") == "two");
        CHECK(merged.get("stale", "api.example.test").empty());
    }
}

TEST_CASE("chunked audio downloads expose the exact bytes and final size") {
    std::string body(4097, '\0');
    for (size_t i = 0; i < body.size(); ++i) {
        body[i] = static_cast<char>(i % 251);
    }
    Server server([&](std::string_view) {
        return std::string("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n") +
               std::format("{:x}\r\n{}\r\n{:x}\r\n{}\r\n0\r\n\r\n", 17, body.substr(0, 17), body.size() - 17, body.substr(17));
    });
    net::Http http;
    auto spool = audio::Spool::url(http, server.url());
    auto read = std::async(std::launch::async, [&] {
        std::string bytes(body.size(), '\0');
        bool complete = spool->read_exact(0, bytes.data(), bytes.size());
        return std::pair{complete, std::move(bytes)};
    });
    auto status = read.wait_for(2s);
    if (status != std::future_status::ready) {
        spool->close();
    }
    REQUIRE(status == std::future_status::ready);
    auto [complete, bytes] = read.get();
    CHECK(complete);
    CHECK(bytes == body);
    CHECK(spool->size() == 4097);
    CHECK(spool->progress() == std::pair<uint64_t, uint64_t>{4097, 4097});
    CHECK(spool->error().empty());
}

TEST_CASE("HTTP rejects a 206 with an incomplete range field before publishing its bytes") {
    Server server([](std::string_view) {
        return std::string("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 4x-5/6\r\nContent-Length: 2\r\nConnection: close\r\n\r\nxy");
    });
    std::promise<std::string> done;
    auto future = done.get_future();
    net::Http http;
    http.stream({.url = server.url(), .from = 4}, {.head =
                                                       [](uint64_t, uint64_t) {
                                                           FAIL_CHECK("Malformed range was published");
                                                       },
                                                   .data =
                                                       [](uint64_t, std::span<const std::byte>) {
                                                           FAIL_CHECK("Malformed range data was published");
                                                       },
                                                   .done =
                                                       [&](long status, std::string error) {
                                                           CHECK(status == 206);
                                                           done.set_value(std::move(error));
                                                       }});
    REQUIRE(future.wait_for(2s) == std::future_status::ready);
    CHECK_FALSE(future.get().empty());
}

TEST_CASE("HTTP distinguishes transport truncation from clean-EOF incomplete 206 ranges") {
    SUBCASE("Content-Length mismatch reports transport error instead of malformed range") {
        Server server([](std::string_view) {
            // Declares 100 bytes in both Content-Range and Content-Length, then closes after 10 bytes.
            return std::string("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-99/200\r\nContent-Length: 100\r\nConnection: close\r\n\r\n0123456789");
        });
        std::promise<std::pair<long, std::string>> done;
        auto future = done.get_future();
        size_t received = 0;
        net::Http http;
        http.stream({.url = server.url(), .from = 0}, {.head = [](uint64_t, uint64_t) {},
                                                       .data =
                                                           [&](uint64_t, std::span<const std::byte> data) {
                                                               received += data.size();
                                                           },
                                                       .done =
                                                           [&](long status, std::string error) {
                                                               done.set_value({status, std::move(error)});
                                                           }});
        REQUIRE(future.wait_for(2s) == std::future_status::ready);
        auto [status, error] = future.get();
        CHECK(status == 206);
        CHECK(received == 10);
        CHECK_FALSE(error.empty());
        CHECK(error != "Invalid HTTP byte range");
    }

    SUBCASE("clean EOF before Content-Range end without Content-Length reports incomplete range") {
        Server server([](std::string_view) {
            return std::string("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-99/200\r\nConnection: close\r\n\r\n0123456789");
        });
        std::promise<std::pair<long, std::string>> done;
        auto future = done.get_future();
        size_t received = 0;
        net::Http http;
        http.stream({.url = server.url(), .from = 0}, {.head = [](uint64_t, uint64_t) {},
                                                       .data =
                                                           [&](uint64_t, std::span<const std::byte> data) {
                                                               received += data.size();
                                                           },
                                                       .done =
                                                           [&](long status, std::string error) {
                                                               done.set_value({status, std::move(error)});
                                                           }});
        REQUIRE(future.wait_for(2s) == std::future_status::ready);
        auto [status, error] = future.get();
        CHECK(status == 206);
        CHECK(received == 10);
        CHECK(error == "Incomplete HTTP byte range");
    }
}

TEST_CASE("HTTP byte ranges retain the response offset and resource size") {
    const std::string body = "range data";
    Server server([&](std::string_view) {
        return std::format("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 73-82/4097\r\n"
                           "Content-Length: {}\r\nConnection: close\r\n\r\n{}",
                           body.size(), body);
    });
    uint64_t first = 0, total = 0;
    std::vector<uint64_t> offsets;
    std::string bytes;
    std::promise<std::pair<long, std::string>> response;
    auto ready = response.get_future();
    net::Http http;
    http.stream({.url = server.url(), .from = 73, .end = 83}, {.head =
                                                                   [&](uint64_t off, uint64_t size) {
                                                                       first = off, total = size;
                                                                   },
                                                               .data =
                                                                   [&](uint64_t off, std::span<const std::byte> data) {
                                                                       offsets.push_back(off);
                                                                       bytes.append(reinterpret_cast<const char *>(data.data()), data.size());
                                                                   },
                                                               .done =
                                                                   [&](long status, std::string error) {
                                                                       response.set_value({status, std::move(error)});
                                                                   }});
    REQUIRE(ready.wait_for(2s) == std::future_status::ready);
    auto [status, error] = ready.get();
    CHECK(status == 206);
    CHECK(error.empty());
    CHECK(first == 73);
    CHECK(total == 4097);
    REQUIRE_FALSE(offsets.empty());
    CHECK(offsets.front() == 73);
    CHECK(bytes == body);
}

TEST_CASE("partial audio responses fill subsequent gaps even when the first segment omits the total") {
    std::string body(6145, '\0');
    for (size_t i = 0; i < body.size(); ++i) {
        body[i] = static_cast<char>(i % 251);
    }
    Server server([&](std::string_view request) {
        auto start = request.find("Range: bytes=") + 13;
        uint64_t from = 0;
        std::from_chars(request.data() + start, request.data() + request.find('-', start), from);
        size_t end = std::min<size_t>(from + 2048, body.size());
        const auto total = from == 0 ? "*" : std::to_string(body.size());
        return std::format("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {}-{}/{}\r\n"
                           "Content-Length: {}\r\nConnection: close\r\n\r\n{}",
                           from, end - 1, total, end - from, body.substr(from, end - from));
    });
    net::Http http;
    auto spool = audio::Spool::url(http, server.url());
    auto read = std::async(std::launch::async, [&] {
        std::string bytes(body.size(), '\0');
        bool complete = spool->read_exact(0, bytes.data(), bytes.size());
        return std::pair{complete, std::move(bytes)};
    });
    auto status = read.wait_for(2s);
    if (status != std::future_status::ready) {
        spool->close();
    }
    REQUIRE(status == std::future_status::ready);
    auto [complete, bytes] = read.get();
    CHECK(complete);
    CHECK(bytes == body);
    CHECK(spool->progress() == std::pair<uint64_t, uint64_t>{6145, 6145});
}

TEST_CASE("the buffer snapshot includes disjoint ranges after repeated seeks") {
    constexpr uint64_t stride = 1u << 20, size = 20 * stride;
    Server server([&](std::string_view request) {
        const auto at = request.find("Range: bytes=") + 13;
        uint64_t from = 0;
        std::from_chars(request.data() + at, request.data() + request.find('-', at), from);
        return std::format("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {}-{}/{}\r\nContent-Length: 1\r\nConnection: close\r\n\r\nx", from, from, size);
    });
    net::Http http;
    auto spool = audio::Spool::url(http, server.url());
    for (uint64_t i = 0; i < 18; ++i) {
        char byte{};
        REQUIRE(spool->read(i * stride, &byte, 1) == 1);
    }
    std::vector<audio::Ranges::Span> ranges;
    CHECK(spool->progress(&ranges).second == size);
    spool->close();
    CHECK(ranges.size() >= 18);
    for (uint64_t i = 0; i < 18; ++i) {
        CHECK(std::ranges::any_of(ranges, [&](const auto &r) {
            return r.first <= i * stride && i * stride < r.second;
        }));
    }
}

TEST_CASE("HTTP requests enforce max_bytes body limits and CookieJar merges large jars accurately") {
    SUBCASE("oversized response body aborts before unbounded allocation") {
        const std::string huge(65536, 'x');
        Server server([&](std::string_view) {
            return ok(huge);
        });
        const auto response = request_with_retry({.url = server.url(), .max_bytes = 4096}, net::Retry::never);
        CHECK_FALSE(response.error.empty());
        CHECK(response.body.size() <= 4096);
    }

    SUBCASE("CookieJar::merge handles hundreds of cookies with O(N) index") {
        std::string base_lines, after_lines;
        for (int i = 0; i < 400; ++i) {
            base_lines += std::format(".example.test\tTRUE\t/\tFALSE\t0\tc{}\tv{}\n", i, i);
            if (i >= 50) {
                after_lines += std::format(".example.test\tTRUE\t/\tFALSE\t0\tc{}\t{}\n", i, i < 150 ? std::format("updated_{}", i) : std::format("v{}", i));
            }
        }
        for (int i = 400; i < 450; ++i) {
            after_lines += std::format(".example.test\tTRUE\t/\tFALSE\t0\tc{}\tnew_{}\n", i, i);
        }
        const auto before = net::CookieJar::from_netscape(base_lines);
        const auto after = net::CookieJar::from_netscape(after_lines);
        net::CookieJar jar = net::CookieJar::from_netscape(base_lines + "other.test\tFALSE\t/\tFALSE\t0\tsibling\tkept\n");
        jar.merge(before, after);
        CHECK(jar.get("c0", "api.example.test").empty());
        CHECK(jar.get("c49", "api.example.test").empty());
        CHECK(jar.get("c50", "api.example.test") == "updated_50");
        CHECK(jar.get("c200", "api.example.test") == "v200");
        CHECK(jar.get("c425", "api.example.test") == "new_425");
        CHECK(jar.get("sibling", "other.test") == "kept");
    }
}
