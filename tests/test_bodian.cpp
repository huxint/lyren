#include <doctest/doctest.h>

#include <atomic>
#include <optional>
#include <string>
#include <vector>

#include "bodian/bodian.hpp"
#include "core/encoding.hpp"
#include "async.hpp"
#include "http_server.hpp"

using namespace lyren;

namespace {
    using test::run;

    std::string_view body(std::string_view request) {
        return request.substr(request.find("\r\n\r\n") + 4);
    }

    bodian::Reply reply(std::string data) {
        return {.code = 200, .body = "{\"code\":200,\"data\":" + data + '}'};
    }
} // namespace

TEST_CASE("Bodian signs form-encoded query and the exact GET body") {
    Loop loop;
    net::Http http;
    bodian::Client client(loop, http);
    client.session = {{"uid", "42"}, {"token", "session"}, {"devid", "device"}};
    const std::string payload = R"({"devId":"device","musicId":9007199254740993,"br":"2000kflac","freeSign":"a ~&+*"})";
    auto request = client.request({.path = "play/music/v2/audioUrl",
                                   .query = {{"devId", "device"}, {"musicId", "9007199254740993"}, {"br", "2000kflac"}, {"freeSign", "a ~&+*"}},
                                   .body = payload,
                                   .method = "GET",
                                   .sign = true},
                                  1700000000123);
    CHECK(request.method == "GET");
    CHECK(request.body == payload);
    CHECK(request.url ==
          "https://bd-api.kuwo.cn/api/play/music/v2/"
          "audioUrl?devId=device&musicId=9007199254740993&br=2000kflac&freeSign=a+%7E%26%2B*&uid=42&token=session&timestamp=1700000000123&sign=860e6ad34785dcd4ab90b9c740499c67");
    CHECK(encoding::url_encode("晴天 ~&+*", encoding::UrlStyle::form) == "%E6%99%B4%E5%A4%A9+%7E%26%2B*");
}

TEST_CASE("Bodian keeps large resource IDs and server page boundaries") {
    auto search = bodian::parse_search(reply(R"({"total":45,"resultList":[{"id":9007199254740993,"name":"晴天","duration":269,"artists":[{"id":336,"name":"周杰伦"}]}]})"),
                                       SearchKind::tracks, 0, 30);
    REQUIRE(search);
    REQUIRE(search->tracks.size() == 1);
    CHECK(search->tracks.front().id == "9007199254740993");
    CHECK(search->tracks.front().source == Source::bodian);
    CHECK(search->tracks.front().artist_id == "336");
    CHECK(search->next_offset == 30);
    auto playlists =
        bodian::parse_search(reply(R"({"total":2,"resultList":[{"id":99,"name":"歌单","musicnum":8,"source":13},{"name":"外部入口"}]})"), SearchKind::playlists, 0, 40);
    REQUIRE(playlists);
    REQUIRE(playlists->cards.size() == 1);
    CHECK(playlists->cards.front().id == "13:99");
    CHECK(playlists->cards.front().count == 8);
    CHECK(playlists->next_offset == -1);

    std::vector<std::string> requests;
    Result<std::vector<Track>> tracks;
    {
        test::Server server([&](std::string_view request) {
            requests.emplace_back(request);
            if (request.contains("pn=1&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":3,"list":[{"id":1,"name":"一"},{"id":2,"name":"二"}]}})");
            }
            if (request.contains("pn=2&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":3,"list":[{"id":3,"name":"三"}]}})");
            }
            return test::ok(R"({"code":200,"data":{"total":3,"list":[]}})");
        });
        Loop loop;
        net::Http http;
        bodian::Bodian provider(loop, http, server.url() + '/');
        tracks = run(loop, provider.tracks({.source = Source::bodian, .id = "13:99"}));
    }
    REQUIRE(tracks);
    CHECK(tracks->size() == 3);
    REQUIRE(requests.size() == 2);
    CHECK(requests[0].starts_with("GET /service/playlist/99/musicList?source=13&pn=1&rn=100&"));
    CHECK(requests[1].starts_with("GET /service/playlist/99/musicList?source=13&pn=2&rn=100&"));
}

TEST_CASE("Bodian playback checks rights before requesting a supported audio format") {
    int status = 4;
    SUBCASE("full playback") {}
    SUBCASE("preview") {
        status = 3;
    }
    SUBCASE("unrecognized rights cannot grant playback") {
        status = 99;
    }
    std::vector<std::string> requests;
    Result<Stream> stream;
    {
        test::Server server([&](std::string_view request) {
            requests.emplace_back(request);
            if (request.starts_with("GET /service/music/info?")) {
                return test::ok(
                    R"({"code":200,"data":{"id":9007199254740993,"name":"歌曲","audios":[{"level":"zp","format":"mflac","bitrate":"20900"},{"level":"ff","format":"flac","bitrate":"2000"},{"level":"p","format":"mp3","bitrate":"320"}],"payInfo":{"freeSign":"from-server","refrain_start":"1000","refrain_end":4000},"mediaBasicInfo":{"gain":-6.5,"peak":0.9}}})");
            }
            if (request.starts_with("GET /play/music/v2/checkRight?")) {
                return test::ok("{\"code\":200,\"data\":{\"status\":" + std::to_string(status) +
                                R"(,"audition":{"https":"","url":"https://audio.example/preview.mp3","start":30,"end":60,"format":"mp3","br":128}}})");
            }
            return test::ok(R"({"code":200,"data":{"audioHttpsUrl":"","audioUrl":"https://audio.example/song.mp3?grant=one","format":"mp3","bitrate":320}})");
        });
        Loop loop;
        net::Http http;
        bodian::Bodian provider(loop, http, server.url() + '/');
        provider.session()["devid"] = "device";
        stream = run(loop, provider.stream({.id = "9007199254740993", .source = Source::bodian}, Quality::lossless));
    }
    REQUIRE(requests.size() >= 2);
    CHECK(body(requests[1]) == R"({"musicId":9007199254740993,"freeSign":"from-server"})");
    CHECK(requests[1].contains("musicId=9007199254740993&freeSign=from-server&"));
    if (status == 99) {
        CHECK_FALSE(stream);
        CHECK(requests.size() == 2);
    } else {
        REQUIRE(stream);
        CHECK(stream->highlight_from == 1);
        CHECK(stream->highlight_to == 4);
        CHECK(stream->gain == doctest::Approx(-6.5));
        if (status == 3) {
            CHECK(stream->trial);
            CHECK(stream->trial_start == 30);
            CHECK(stream->url == "https://audio.example/preview.mp3");
            CHECK(requests.size() == 2);
        } else {
            REQUIRE(requests.size() == 3);
            CHECK(requests[2].starts_with("GET /play/music/v2/audioUrl?"));
            CHECK(body(requests[2]) == R"({"devId":"device","musicId":9007199254740993,"br":"2000kflac","freeSign":"from-server"})");
            CHECK(stream->level == "exhigh");
            CHECK(stream->url == "https://audio.example/song.mp3?grant=one");
            CHECK_FALSE(stream->trial);
        }
    }
}

TEST_CASE("Bodian word lyrics decode octal coefficients and pair the following translation") {
    const std::string text = "[kuwo:127]\n[00:10.000]<1120,-1120>晴<2400,160>天\n[00:12.000]<0,0>译文\n[00:12.000]<1120,-1120>你好\n";
    auto lines = bodian::parse_lyric(reply("{\"content\":\"" + encoding::base64(text) + "\"}"));
    REQUIRE(lines);
    REQUIRE(lines->size() == 2);
    CHECK(lines->front().text == "晴天");
    CHECK(lines->front().translation == "译文");
    REQUIRE(lines->front().words.size() == 2);
    CHECK(lines->front().words[0].start_ms == 10000);
    CHECK(lines->front().words[0].duration_ms == 160);
    CHECK(lines->front().words[1].start_ms == 10160);
    CHECK(lines->front().words[1].from == 3);
    CHECK(lines->front().words[1].to == 6);
    auto reordered = lyren::parse_kuwo("[kuwo:127]\n[00:10.000]<2400,160>晴<1120,-1120>天");
    REQUIRE(reordered.size() == 1);
    REQUIRE(reordered.front().words.size() == 2);
    const auto &first = reordered.front().words.front();
    CHECK(first.start_ms == 10000);
    CHECK(reordered.front().text.substr(first.from, first.to - first.from) == "天");
    auto invalid = bodian::parse_lyric(reply(R"({"content":"not-base64"})"));
    CHECK_FALSE(invalid);
    auto empty = bodian::parse_lyric(reply(R"({"content":""})"));
    REQUIRE(empty);
    CHECK(empty->empty());
}

TEST_CASE("Bodian QR exchange persists only a complete current login") {
    bool cancel_exchange = false;
    SUBCASE("confirmed session") {}
    SUBCASE("cancelled exchange cannot log back in") {
        cancel_exchange = true;
    }
    Loop loop;
    net::Http http;
    bodian::Bodian *active = nullptr;
    std::atomic<int> exchanges = 0;
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /ucenter/login/qrCode?")) {
            return test::ok(R"({"code":200,"data":{"qrCode":"challenge"}})");
        }
        if (request.starts_with("GET /ucenter/login/qrCodeStatus?")) {
            return test::ok(R"({"code":200,"data":{"status":3}})");
        }
        if (++exchanges == 1) {
            return test::ok(R"({"code":11027,"msg":"pending"})");
        }
        if (cancel_exchange) {
            loop.post([&] {
                active->cancel_login();
            });
        }
        return test::ok(R"({"code":200,"data":{"id":"42","bid":42,"token":"new-session","userInfo":{"id":42,"nickname":"听众","headImg":"https://example/avatar"}}})");
    });
    bodian::Bodian provider(loop, http, server.url() + '/');
    active = &provider;
    auto qr = run(loop, provider.qr_start());
    REQUIRE(qr);
    CHECK(qr->text == "https://bodian-oia.kuwo.cn/bodian/download.html?pageName=login_pc&pt=3&id=challenge");
    auto pending = run(loop, provider.qr_poll());
    REQUIRE(pending);
    CHECK(pending->state == QrState::scanned);
    CHECK_FALSE(provider.logged_in());
    auto confirmed = run(loop, provider.qr_poll());
    REQUIRE(confirmed);
    if (cancel_exchange) {
        CHECK(confirmed->state == QrState::expired);
        CHECK_FALSE(provider.logged_in());
    } else {
        CHECK(confirmed->state == QrState::confirmed);
        CHECK(provider.logged_in());
        CHECK(provider.session().at("uid") == "42");
        CHECK(provider.session().at("nickname") == "听众");
    }
}

TEST_CASE("Bodian expires only the rejected account session") {
    bool replace_session = false;
    SUBCASE("expired token clears account but retains the device") {}
    SUBCASE("an older response cannot clear a newer login") {
        replace_session = true;
    }
    Loop loop;
    net::Http http;
    bodian::Bodian *active = nullptr;
    test::Server server([&](std::string_view) {
        if (replace_session) {
            loop.post([&] {
                active->session()["token"] = "new-session";
            });
        }
        return test::ok(R"({"code":11012,"msg":"expired"})");
    });
    bodian::Bodian provider(loop, http, server.url() + '/');
    active = &provider;
    provider.session() = {{"uid", "42"}, {"token", "old-session"}, {"nickname", "听众"}, {"devid", "device"}};
    int changes = 0;
    provider.on_session_changed([&] {
        ++changes;
    });
    auto account = run(loop, provider.account());
    REQUIRE_FALSE(account);
    CHECK(provider.session().at("devid") == "device");
    CHECK(provider.logged_in() == replace_session);
    CHECK(changes == (replace_session ? 0 : 1));
    if (replace_session) {
        CHECK(account.error() == "Bodian Music session changed; retry the action");
        CHECK(provider.session().at("token") == "new-session");
    } else {
        CHECK(account.error().contains("11012"));
        CHECK_FALSE(provider.session().contains("nickname"));
    }
}

TEST_CASE("Bodian mixed collections keep resource kinds and playlist sources") {
    std::vector<std::string> requests;
    Result<std::pair<Card, std::vector<Card>>> library;
    Result<std::vector<Card>> albums;
    {
        test::Server server([&](std::string_view request) {
            requests.emplace_back(request);
            if (request.starts_with("GET /service/playlist/fond?")) {
                return test::ok(R"({"code":200,"data":{"id":8,"name":"喜欢"}})");
            }
            if (request.starts_with("GET /service/playlist/userCreate?")) {
                return test::ok(R"({"code":200,"data":{"playLists":[{"id":8,"name":"喜欢"},{"id":9,"name":"自建","isPrivate":1}]}})");
            }
            return test::ok(
                R"({"code":200,"data":{"total":3,"playLists":[{"id":10,"sourceType":13,"name":"推荐歌单"},{"id":11,"sourceType":6,"name":"专辑","artist":"歌手"},{"id":12,"albumId":13,"name":"另一张专辑"}]}})");
        });
        Loop loop;
        net::Http http;
        bodian::Bodian provider(loop, http, server.url() + '/');
        provider.session() = {{"uid", "42"}, {"token", "session"}, {"devid", "device"}};
        library = run(loop, provider.user_playlists("42"));
        albums = run(loop, provider.collected_albums());
    }
    REQUIRE(library);
    CHECK(library->first.id == "5:8");
    REQUIRE(library->second.size() == 2);
    CHECK(library->second[0].id == "5:9");
    CHECK(library->second[0].owned);
    CHECK_FALSE(library->second[0].collectable);
    CHECK(library->second[1].id == "13:10");
    REQUIRE(albums);
    REQUIRE(albums->size() == 2);
    CHECK(albums->front().kind == CardKind::album);
    CHECK(albums->front().id == "11");
    CHECK(albums->back().id == "13");
    REQUIRE(requests.size() == 4);
    CHECK(requests[1].starts_with("GET /service/playlist/userCreate?userId=42&"));
    CHECK_FALSE(requests[1].contains("pn="));
    CHECK(requests[3].starts_with("GET /service/collect/4/list?userId=42&fromUid=42&pn=1&rn=100&"));
}

TEST_CASE("Bodian empty collections preserve liked and created playlists") {
    test::Server server([](std::string_view request) {
        if (request.starts_with("GET /service/playlist/fond?")) {
            return test::ok(R"({"code":200,"data":{"id":8,"name":"喜欢"}})");
        }
        if (request.starts_with("GET /service/playlist/userCreate?")) {
            return test::ok(R"({"code":200,"data":{"playLists":[{"id":9,"name":"自建"}]}})");
        }
        return test::ok(R"({"code":200,"data":{}})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.session() = {{"uid", "42"}, {"token", "session"}, {"devid", "device"}};
    auto library = run(loop, provider.user_playlists("42"));
    REQUIRE(library);
    CHECK(library->first.id == "5:8");
    REQUIRE(library->second.size() == 1);
    CHECK(library->second.front().id == "5:9");
    CHECK(library->second.front().owned);
    auto albums = run(loop, provider.collected_albums());
    REQUIRE(albums);
    CHECK(albums->empty());
    auto artists = run(loop, provider.followed_artists());
    REQUIRE(artists);
    CHECK(artists->empty());
}

TEST_CASE("Bodian collections still reject incomplete nonempty pages") {
    std::string data;
    SUBCASE("items without a total") {
        data = R"({"playLists":[{"id":10,"name":"收藏"}]})";
    }
    SUBCASE("a nonzero total without items") {
        data = R"({"total":1})";
    }
    test::Server server([&](std::string_view) {
        return test::ok("{\"code\":200,\"data\":" + data + '}');
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.session() = {{"uid", "42"}, {"token", "session"}, {"devid", "device"}};
    CHECK_FALSE(run(loop, provider.collected_playlists()));
}

TEST_CASE("Bodian playlist edits preserve metadata and never replay an uncertain write") {
    std::vector<std::string> requests;
    Result<void> result;
    {
        test::Server server([&](std::string_view request) {
            requests.emplace_back(request);
            if (request.starts_with("GET /service/playlist/info/9?")) {
                return test::ok(R"({"code":200,"data":{"id":9,"name":"原名","description":"原简介","pic":"https://example/original?size=900","categories":[{"id":4}]}})");
            }
            return std::string{};
        });
        Loop loop;
        net::Http http;
        bodian::Bodian provider(loop, http, server.url() + '/');
        provider.session() = {{"uid", "42"}, {"token", "session"}, {"devid", "device"}};
        result = run(loop, provider.update_playlist("5:9", {.name = "新名字"}));
    }
    CHECK_FALSE(result);
    REQUIRE(requests.size() == 2);
    CHECK(requests.back().starts_with("PUT /service/playlist?"));
    CHECK(body(requests.back()) == R"({"id":9,"name":"新名字","description":"原简介","pic":"https://example/original?size=900","categoryList":[4]})");
}

TEST_CASE("Bodian comment replies keep root IDs for publishing and liking") {
    auto page = bodian::parse_comments(
        reply(R"({"comment_total":1,"more":false,"comment_list":[{"id":20,"parentId":10,"uid":42,"userInfo":{"nickname":"听众"},"content":"回复","likeCount":3,"like":1}]})"),
        "42");
    REQUIRE(page);
    REQUIRE(page->comments.size() == 1);
    CHECK(page->comments.front().id == "10:20");
    CHECK(page->comments.front().owned);
    CHECK(page->comments.front().liked);
    std::vector<std::string> requests;
    {
        test::Server server([&](std::string_view request) {
            requests.emplace_back(request);
            return test::ok(R"({"code":200,"data":{}})");
        });
        Loop loop;
        net::Http http;
        bodian::Bodian provider(loop, http, server.url() + '/');
        provider.session() = {{"uid", "42"}, {"token", "session"}, {"devid", "device"}};
        CHECK(run(loop, provider.like_comment(Subject::song, "99", "10:20", true)));
        auto posted = run(loop, provider.post_comment(Subject::song, "99", "新的回复", "10:20", "10"));
        REQUIRE(posted);
        CHECK(posted->empty());
    }
    REQUIRE(requests.size() == 2);
    CHECK(body(requests[0]) == R"({"moduleId":99,"moduleType":2,"uid":42,"commentId":20,"op":1,"parentId":10})");
    CHECK(body(requests[1]) == R"({"moduleId":99,"moduleType":2,"uid":42,"content":"新的回复","parentId":10,"replyId":20,"anonymous":0})");
}

TEST_CASE("Bodian search continues when total only counts the current page") {
    const auto full = reply(R"({"total":1,"rn":1,"resultList":[{"id":42,"name":"一首歌"}]})");
    const auto first = bodian::parse_search(full, SearchKind::tracks, 0, 30);
    REQUIRE(first);
    CHECK(first->next_offset == 30);
    const auto second = bodian::parse_search(full, SearchKind::tracks, first->next_offset, 30);
    REQUIRE(second);
    CHECK(second->next_offset == 60);
    CHECK(second->total >= 3);
    const auto end = bodian::parse_search(reply(R"({"total":0,"rn":1,"resultList":[]})"), SearchKind::tracks, second->next_offset, 30);
    REQUIRE(end);
    CHECK(end->next_offset == -1);
}

TEST_CASE("Bodian public profiles, other user playlists, and comment user IDs") {
    auto comments = bodian::parse_comments(
        reply(R"({"comment_total":1,"more":false,"comment_list":[{"id":20,"uid":88,"userInfo":{"nickname":"路人"},"content":"好听","likeCount":1,"like":0}]})"), "42");
    REQUIRE(comments);
    REQUIRE(comments->comments.size() == 1);
    CHECK(comments->comments.front().user_id == "88");
    CHECK_FALSE(comments->comments.front().owned);

    std::atomic<bool> fetched_collected = false;
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /ucenter/users/pub/88?")) {
            return test::ok(R"({"code":200,"data":{"id":88,"nickname":"路人","headImg":"https://example/avatar.jpg","signature":"听歌","followCount":12,"fansCount":34,"vip":1}})");
        }
        if (request.starts_with("GET /service/playlist/fond?")) {
            CHECK(request.contains("userId=88"));
            return test::ok(R"({"code":200,"data":{"id":500,"name":"路人喜欢的音乐","musicCount":9}})");
        }
        if (request.starts_with("GET /service/playlist/userCreate?")) {
            CHECK(request.contains("userId=88"));
            return test::ok(R"({"code":200,"data":{"playLists":[{"id":501,"name":"公开歌单","musicCount":3}]}})");
        }
        if (request.starts_with("GET /service/collect/4/list?")) {
            fetched_collected = true;
        }
        return test::ok(R"({"code":200,"data":{}})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.session() = {{"uid", "42"}, {"token", "session"}, {"devid", "device"}};

    const auto prof = run(loop, provider.profile("88"));
    REQUIRE(prof);
    CHECK(prof->id == "88");
    CHECK(prof->name == "路人");
    CHECK(prof->signature == "听歌");
    CHECK(prof->follows == 12);
    CHECK(prof->fans == 34);
    CHECK(prof->vip);

    const auto lists = run(loop, provider.user_playlists("88"));
    REQUIRE(lists);
    CHECK(lists->first.id == "5:500");
    REQUIRE(lists->second.size() == 1);
    CHECK(lists->second[0].id == "5:501");
    CHECK_FALSE(fetched_collected);
}

TEST_CASE("Bodian refuses missing and malformed profile data for the signed-in account") {
    std::atomic<bool> malformed = false;
    test::Server server([&](std::string_view) {
        return test::ok(malformed ? R"({"code":200,"data":{"nickname":[]}})" : R"({"code":200,"data":null})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.session() = {{"uid", "42"}, {"token", "unit-token"}, {"nickname", "Old name"}};
    CHECK_FALSE(run(loop, provider.account()));
    malformed = true;
    CHECK_FALSE(run(loop, provider.profile("42")));
}

TEST_CASE("Bodian playlist detail populates cover, plays, saves, tags, and search_suggest parses tips") {
    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /service/playlist/500/musicList?")) {
            return test::ok(R"({"code":200,"data":{"total":1,"list":[{"id":101,"name":"晴天","artist":"周杰伦","duration":269}]}})");
        }
        if (req.starts_with("GET /service/playlist/info/500?")) {
            CHECK(req.contains("source=5"));
            return test::ok(R"({"code":200,"data":{"id":500,"name":"我喜欢","pic":"https://img/liked.jpg","creatorId":42,"creatorName":"听友",
                "description":"  收藏  ","playNum":9001,"collectedCnt":321,"musicCount":1,"isPrivate":0,"categories":[{"id":1,"name":"流行"}]}})");
        }
        if (req.starts_with("GET /search/tip/list?")) {
            return test::ok(R"({"code":200,"data":{"resultList":["陈奕迅","陈奕迅 孤勇者",""]}})");
        }
        return test::ok(R"({"code":500,"msg":"unexpected"})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');

    auto info = run(loop, provider.playlist({.source = Source::bodian, .id = "5:500", .owned = true}));
    REQUIRE(info);
    CHECK(info->title == "我喜欢");
    CHECK(info->cover == "https://img/liked.jpg");
    CHECK(info->creator == "听友");
    CHECK(info->creator_id == "42");
    CHECK(info->about == "收藏");
    CHECK(info->play_count == 9001);
    CHECK(info->subscribed_count == 321);
    CHECK(info->tags == std::vector<std::string>{"流行"});
    CHECK(info->collectable == false);
    REQUIRE(info->tracks.size() == 1);

    auto tips = run(loop, provider.search_suggest("陈奕迅"));
    REQUIRE(tips);
    CHECK(*tips == std::vector<std::string>{"陈奕迅", "陈奕迅 孤勇者"});
}

TEST_CASE("Bodian user search, discover FM, new songs, and chart playlist metadata") {
    auto users = bodian::parse_search(reply(R"({"total":2,"rn":2,"resultList":[
            {"id":32402911,"ipCity":"山东","userInfo":{"nickname":"听友A","headImg":"https://img/a.jpg","description":"音乐爱好者"}},
            {"bid":7096749,"ipCity":"北京","userInfo":{"nickname":"听友B","headImg":"https://img/b.jpg","description":""}}
        ]})"),
                                      SearchKind::users, 0, 20);
    REQUIRE(users);
    REQUIRE(users->cards.size() == 2);
    CHECK(users->cards[0].kind == CardKind::user);
    CHECK(users->cards[0].id == "32402911");
    CHECK(users->cards[0].subtitle == "音乐爱好者");
    CHECK(users->cards[1].id == "7096749");
    CHECK(users->cards[1].subtitle == "北京");

    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /ucenter/users/pub/7096749?")) {
            return test::ok(
                R"({"code":200,"data":{"id":7096749,"userInfo":{"nickname":"周董迷","headImg":"https://img/u.jpg","bgImg":"https://img/bg.jpg","description":"音乐人","ipCity":"IP：大连","isVip":2}}})");
        }
        if (req.starts_with("GET /service/home/module?")) {
            CHECK(req.contains("moduleId=3"));
            return test::ok(R"({"code":200,"data":{"musicList":[{"id":101,"name":"电台歌","artist":"歌手","duration":200}]}})");
        }
        if (req.starts_with("GET /service/bang/17/musics?")) {
            return test::ok(
                R"({"code":200,"data":{"id":17,"name":"新歌榜","pic":"https://img/new.jpg","pub":"2026-12-06","total":1,"musics":[{"id":202,"name":"新歌","artist":"歌手","duration":180}]}})");
        }
        return test::ok(R"({"code":500,"msg":"unexpected"})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');

    auto prof = run(loop, provider.profile("7096749"));
    REQUIRE(prof);
    CHECK(prof->name == "周董迷");
    CHECK(prof->avatar == "https://img/u.jpg");
    CHECK(prof->background == "https://img/bg.jpg");
    CHECK(prof->signature == "音乐人");
    CHECK(prof->location == "大连");
    CHECK(prof->vip);

    auto fm_tracks = run(loop, provider.fm());
    REQUIRE(fm_tracks);
    REQUIRE(fm_tracks->size() == 1);
    CHECK(fm_tracks->front().id == "101");

    auto fresh = run(loop, provider.new_songs(""));
    REQUIRE(fresh);
    REQUIRE(fresh->size() == 1);
    CHECK(fresh->front().id == "202");

    auto chart = run(loop, provider.playlist({.source = Source::bodian, .id = "top:17"}));
    REQUIRE(chart);
    CHECK(chart->title == "新歌榜");
    CHECK(chart->cover == "https://img/new.jpg");
    CHECK(chart->count == 1);
    REQUIRE(chart->tracks.size() == 1);
}

TEST_CASE("bodian daily recommendations, radar, artist follow state, and profile age") {
    test::Server server([](std::string_view req) -> std::string {
        if (req.starts_with("GET /service/home/module?moduleId=1&")) {
            return test::ok(R"({"code":200,"data":{"songList":[
                {"id":0,"title":"潮趣日推","passRecName":"","songs":[{"id":1,"name":"Fallback","artist":"A","albumPic":"https://img/0.jpg","duration":180}]},
                {"id":1,"title":"新歌大赏","passRecName":"new","songs":[{"id":2,"name":"B","artist":"B","albumPic":"https://img/1.jpg","duration":200}]}
            ]}})");
        }
        if (req.starts_with("GET /service/home/module?moduleId=12&")) {
            return test::ok(
                R"({"code":200,"data":{"songList":[{"id":0,"title":"华文流行","passRecName":"0_15","songs":[{"id":3,"name":"C","artist":"C","albumPic":"https://img/2.jpg","duration":190}]}]}})");
        }
        if (req.starts_with("GET /service/home/aiPlaylistDetail?")) {
            return test::ok(R"({"code":200,"data":{"musicList":[{"id":10,"name":"Daily Track","artist":"Singer","duration":210}]}})");
        }
        if (req.starts_with("GET /service/home/module?moduleId=10&")) {
            return test::ok(R"({"code":200,"data":{"musicList":[{"id":20,"name":"Radar Track","artist":"Singer","duration":220}]}})");
        }
        if (req.starts_with("GET /service/artist/336?")) {
            return test::ok(R"({"code":200,"data":{"artistInfo":{"id":336,"name":"Jay","musicCnt":200,"albumCnt":15}}})");
        }
        if (req.starts_with("GET /service/collect/multipleState?") && req.contains("source=7")) {
            return test::ok(R"({"code":200,"data":{"result":[{"id":336,"collect":true}]}})");
        }
        if (req.starts_with("GET /ucenter/users/pub/42?")) {
            return test::ok(R"({"code":200,"data":{"userInfo":{"nickname":"User","headImg":"https://img/u.jpg","createTime":"2020-01-01 00:00:00"}}})");
        }
        return test::ok(R"({"code":500,"msg":"unexpected"})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.client.session = {{"uid", "42"}, {"token", "tok"}, {"devid", "dev"}};

    REQUIRE(provider.features.daily.songs);
    auto daily = run(loop, provider.features.daily.songs());
    REQUIRE(daily);
    REQUIRE(daily->size() == 1);
    CHECK(daily->front().id == "10");

    REQUIRE(provider.features.daily.playlists);
    auto playlists = run(loop, provider.features.daily.playlists());
    REQUIRE(playlists);
    REQUIRE(playlists->size() == 2);
    CHECK((*playlists)[0].title == "新歌大赏");
    CHECK((*playlists)[1].id == "ai:0:0_15");

    REQUIRE(provider.features.radar);
    auto radar = run(loop, provider.features.radar());
    REQUIRE(radar);
    REQUIRE(radar->size() == 1);
    CHECK(radar->front().id == "20");

    auto art = run(loop, provider.artist("336"));
    REQUIRE(art);
    CHECK(art->followed == std::optional<bool>{true});

    auto prof = run(loop, provider.profile("42"));
    REQUIRE(prof);
    CHECK(prof->days > 1000);
}

TEST_CASE("Bodian selects clear Hi-Res FLAC streams and updates playlist privacy and description") {
    std::string put_body;
    std::string audio_req;
    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /service/playlist/info/9?")) {
            return test::ok(R"({"code":200,"data":{"id":9,"name":"原名","description":"原简介","pic":"https://img/p.jpg","categories":[]}})");
        }
        if (req.starts_with("PUT /service/playlist?")) {
            put_body = body(req);
            return test::ok(R"({"code":200,"data":{}})");
        }
        if (req.starts_with("GET /service/music/info?")) {
            if (req.contains("musicId=78")) {
                return test::ok(
                    R"({"code":200,"data":{"id":78,"name":"HiRes24","audios":[{"level":"hr","format":"flac","bitrate":"2000"},{"level":"ff","format":"flac","bitrate":"1000"}],"payInfo":{"freeSign":"ok"}}})");
            }
            return test::ok(
                R"({"code":200,"data":{"id":77,"name":"HiRes","audios":[{"level":"hr","format":"flac","bitrate":"3200"},{"level":"ff","format":"flac","bitrate":"1000"}],"payInfo":{"freeSign":"ok"}}})");
        }
        if (req.starts_with("GET /play/music/v2/checkRight?")) {
            return test::ok(R"({"code":200,"data":{"status":4}})");
        }
        if (req.starts_with("GET /play/music/v2/audioUrl?")) {
            audio_req = body(req);
            if (req.contains("musicId=78")) {
                return test::ok(R"({"code":200,"data":{"audioUrl":"https://cdn.example/hr24.flac","format":"flac","bitrate":2000}})");
            }
            return test::ok(R"({"code":200,"data":{"audioUrl":"https://cdn.example/hr.flac","format":"flac","bitrate":3200}})");
        }
        return test::ok(R"({"code":200,"data":{}})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.session() = {{"uid", "42"}, {"token", "tok"}, {"devid", "dev"}};

    REQUIRE(run(loop, provider.update_playlist("5:9", {.name = "夜间", .about = "新简介", .hidden = true})));
    CHECK(put_body.contains(R"("description":"新简介")"));
    CHECK(put_body.contains(R"("private":true)"));

    auto hr = run(loop, provider.stream({.id = "77", .source = Source::bodian}, Quality::hires));
    REQUIRE(hr);
    CHECK(audio_req.contains(R"("br":"3200kflac")"));
    CHECK(hr->level == "hires");
    CHECK(hr->format == "flac");
    CHECK(hr->bitrate == 3200);

    auto hr24 = run(loop, provider.stream({.id = "78", .source = Source::bodian}, Quality::hires));
    REQUIRE(hr24);
    CHECK(hr24->level == "hires");
    CHECK(hr24->bitrate == 2000);
}

TEST_CASE("Bodian liked playlist falls back to img field and first non-empty track cover") {
    test::Server server([](std::string_view req) {
        if (req.starts_with("GET /service/playlist/fond?")) {
            return test::ok(R"({"code":200,"data":{"id":8,"name":"喜欢","pic":"","img":"https://img/fond-fallback.jpg"}})");
        }
        if (req.starts_with("GET /service/playlist/userCreate?")) {
            return test::ok(R"({"code":200,"data":{"playLists":[]}})");
        }
        if (req.starts_with("GET /service/collect/4/list?")) {
            return test::ok(R"({"code":200,"data":{"total":0,"playLists":[]}})");
        }
        if (req.starts_with("GET /service/playlist/8/musicList?")) {
            return test::ok(R"({"code":200,"data":{"total":2,"list":[{"id":1,"name":"无封面"},{"id":2,"name":"有封面","albumPic":"https://img/track2.jpg"}]}})");
        }
        if (req.starts_with("GET /service/playlist/info/8?")) {
            return test::ok(R"({"code":200,"data":{"id":8,"name":"喜欢","pic":""}})");
        }
        return test::ok(R"({"code":500,"msg":"unexpected"})");
    });
    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.session() = {{"uid", "42"}, {"token", "tok"}, {"devid", "dev"}};

    auto library = run(loop, provider.user_playlists("42"));
    REQUIRE(library);
    CHECK(library->first.cover == "https://img/fond-fallback.jpg");

    auto detail = run(loop, provider.playlist(library->first));
    REQUIRE(detail);
    REQUIRE(detail->tracks.size() == 2);
    CHECK(detail->cover == "https://img/track2.jpg");
}

TEST_CASE("Bodian multi-page tracks, charts, and collections follow server-capped page sizes") {
    std::atomic<int> track_pages = 0, bang_pages = 0, coll_pages = 0, short_pages = 0;
    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /service/album/music/55?")) {
            ++track_pages;
            if (req.contains("pn=1&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"resultList":[{"id":1,"name":"A"},{"id":2,"name":"B"}]}})");
            }
            if (req.contains("pn=2&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"resultList":[{"id":3,"name":"C"},{"id":4,"name":"D"}]}})");
            }
            if (req.contains("pn=3&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"resultList":[{"id":5,"name":"E"}]}})");
            }
            return test::ok(R"({"code":200,"data":{"total":5,"resultList":[]}})");
        }
        if (req.starts_with("GET /service/album/music/56?")) {
            ++short_pages;
            if (req.contains("pn=1&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":10,"resultList":[{"id":1,"name":"A"},{"id":2,"name":"B"}]}})");
            }
            return test::ok(R"({"code":200,"data":{"total":10,"resultList":[]}})");
        }
        if (req.starts_with("GET /service/bang/17/musics?")) {
            ++bang_pages;
            if (req.contains("pn=1&rn=100")) {
                return test::ok(R"({"code":200,"data":{"id":17,"name":"热歌榜","total":5,"musics":[{"id":11,"name":"A"},{"id":12,"name":"B"}]}})");
            }
            if (req.contains("pn=2&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"musics":[{"id":13,"name":"C"},{"id":14,"name":"D"}]}})");
            }
            if (req.contains("pn=3&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"musics":[{"id":15,"name":"E"}]}})");
            }
            return test::ok(R"({"code":200,"data":{"total":5,"musics":[]}})");
        }
        if (req.starts_with("GET /service/collect/4/list?")) {
            ++coll_pages;
            if (req.contains("pn=1&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"playLists":[{"id":101,"name":"P1"},{"id":201,"sourceType":6,"name":"A1"}]}})");
            }
            if (req.contains("pn=2&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"playLists":[{"id":102,"name":"P2"},{"id":202,"sourceType":6,"name":"A2"}]}})");
            }
            if (req.contains("pn=3&rn=100")) {
                return test::ok(R"({"code":200,"data":{"total":5,"playLists":[{"id":103,"name":"P3"}]}})");
            }
            return test::ok(R"({"code":200,"data":{"total":5,"playLists":[]}})");
        }
        return test::ok(R"({"code":500,"msg":"unexpected"})");
    });

    Loop loop;
    net::Http http;
    bodian::Bodian provider(loop, http, server.url() + '/');
    provider.session() = {{"uid", "42"}, {"token", "tok"}, {"devid", "dev"}};

    auto album_tracks = run(loop, provider.tracks({.kind = CardKind::album, .source = Source::bodian, .id = "55"}));
    REQUIRE(album_tracks);
    CHECK(album_tracks->size() == 5);
    CHECK(track_pages == 3);

    auto short_album = run(loop, provider.tracks({.kind = CardKind::album, .source = Source::bodian, .id = "56"}));
    REQUIRE(short_album);
    CHECK(short_album->size() == 2);
    CHECK(short_pages == 2);

    auto chart = run(loop, provider.playlist({.kind = CardKind::playlist, .source = Source::bodian, .id = "top:17"}));
    REQUIRE(chart);
    CHECK(chart->tracks.size() == 5);
    CHECK(chart->count == 5);
    CHECK(bang_pages == 3);

    auto saved_pl = run(loop, provider.collected_playlists());
    REQUIRE(saved_pl);
    CHECK(saved_pl->size() == 3);
    CHECK(coll_pages == 3);

    auto saved_alb = run(loop, provider.collected_albums());
    REQUIRE(saved_alb);
    CHECK(saved_alb->size() == 2);
    CHECK(coll_pages == 6);
}
