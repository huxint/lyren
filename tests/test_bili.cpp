#include <doctest/doctest.h>

#include "bili/bili.hpp"
#include "bili/wbi.hpp"
#include "core/crypto.hpp"
#include "core/json.hpp"
#include "async.hpp"
#include "http_server.hpp"

using namespace lyren;

namespace {
    json::Value read_json(std::string_view text) {
        json::Value value;
        REQUIRE(json::read_lax(value, text));
        return value;
    }
} // namespace

TEST_CASE("Bilibili WBI signs the filtered query") {
    const auto mixin = bili::mixin_key("https://i0.hdslb.com/bfs/wbi/7cd084941338484aae1ad9425b84077c.png",
                                       "https://i0.hdslb.com/bfs/wbi/4932caff0ff746eab6f01bf08b70ac45.png");
    CHECK(mixin.size() == 32);
    const auto query = bili::sign_query({{"keyword", "歌!手'(*)"}, {"page", "1"}}, mixin, 1700000000);
    CHECK(query.find("keyword=%E6%AD%8C%E6%89%8B") != std::string::npos);
    CHECK(query.find('!') == std::string::npos);
    const auto rid = query.substr(query.rfind("w_rid=") + 6);
    const auto signed_part = query.substr(0, query.rfind("&w_rid="));
    CHECK(rid == crypto::md5_hex(signed_part + mixin));
}

TEST_CASE("Bilibili track ids and share links keep the page") {
    const auto resolved = bili::split_id("BV1xx411c7mD:128");
    REQUIRE(resolved);
    CHECK(resolved->bvid == "BV1xx411c7mD");
    CHECK(resolved->cid == "128");
    const auto page = bili::split_id("BV1xx411c7mD:p:3");
    REQUIRE(page);
    CHECK(page->page == 3);
    CHECK(page->cid.empty());
    REQUIRE(bili::split_id("av:170001"));
    CHECK(bili::split_id("av:170001")->aid == "170001");
    const auto av_page = bili::split_id("av:170001:p:3");
    REQUIRE(av_page);
    CHECK(av_page->aid == "170001");
    CHECK(av_page->page == 3);
    CHECK_FALSE(bili::split_id("not-a-video"));

    const Track track{.id = "BV1xx411c7mD:128", .type = 3, .source = Source::bilibili};
    const auto url = share_url(track);
    CHECK(url == "https://www.bilibili.com/video/BV1xx411c7mD?p=3");
    const auto parsed = parse_share_url(url);
    REQUIRE(parsed);
    CHECK(parsed->source == Source::bilibili);
    CHECK(parsed->kind == ShareLink::Kind::song);
    CHECK(parsed->id == "BV1xx411c7mD:p:3");
    CHECK(parse_share_url("https://www.bilibili.com/video/av170001")->id == "av:170001");
    CHECK(parse_share_url("https://www.bilibili.com/video/av170001?p=3")->id == "av:170001:p:3");
    CHECK_FALSE(parse_share_url("https://www.bilibili.com/video/not-a-video"));
    CHECK_FALSE(parse_share_url("https://www.bilibili.com/video/BV1xx411c7mD?p=0"));
    CHECK(parse_share_url("https://space.bilibili.com/8047632")->id == "8047632");
    CHECK(parse_share_url("https://space.bilibili.com/8047632/lists/55?type=season")->id == "season:8047632:55");
    CHECK_FALSE(parse_share_url("https://b23.tv/abc").has_value());
}

TEST_CASE("Bilibili search strips markup and audio selection follows the requested tier") {
    auto search = bili::parse_video_search(read_json(R"({"numPages":2,"numResults":40,"result":[{"bvid":"BV1xx411c7mD","title":"<em class=\"keyword\">晴天</em>","author":"周杰伦","mid":336,"pic":"//i0.hdslb.com/a.jpg","duration":"4:05"}]})"),
                                           0, 30);
    REQUIRE(search);
    REQUIRE(search->tracks.size() == 1);
    CHECK(search->tracks.front().title == "晴天");
    CHECK(search->tracks.front().artist_id == "336");
    CHECK(search->tracks.front().cover == "https://i0.hdslb.com/a.jpg");
    CHECK(search->tracks.front().duration == 245);
    CHECK(search->next_offset == 30);

    const auto data = read_json(R"({"dash":{"audio":[
        {"baseUrl":"https://xy.example/low.m4s","backupUrl":["https://upos-sz.bilivideo.com/low.m4s"],"bandwidth":64000,"codecs":"mp4a.40.2","mimeType":"audio/mp4"},
        {"baseUrl":"https://upos-sz.bilivideo.com/mid.m4s","bandwidth":132000,"codecs":"mp4a.40.2","mimeType":"audio/mp4"},
        {"baseUrl":"https://upos-sz.bilivideo.com/high.m4s","bandwidth":192000,"codecs":"mp4a.40.2","mimeType":"audio/mp4"}
      ],"dolby":{"audio":{"baseUrl":"https://upos-sz.bilivideo.com/dolby.m4s","bandwidth":320000,"codecs":"ec-3","mimeType":"audio/mp4"}},
      "flac":{"audio":{"baseUrl":"https://upos-sz.bilivideo.com/hi.m4s","bandwidth":800000,"codecs":"flac","mimeType":"audio/flac"}}}})");
    auto low = bili::select_audio(data, Quality::standard);
    REQUIRE(low);
    CHECK(low->url == "https://upos-sz.bilivideo.com/low.m4s");
    CHECK(low->level == "standard");
    CHECK(low->headers.front() == "Referer: https://www.bilibili.com/");
    CHECK(bili::select_audio(data, Quality::higher)->url.ends_with("/mid.m4s"));
    CHECK(bili::select_audio(data, Quality::exhigh)->url.ends_with("/high.m4s"));
    auto hires = bili::select_audio(data, Quality::hires);
    REQUIRE(hires);
    CHECK(hires->url.ends_with("/hi.m4s"));
    CHECK(hires->format == "flac");
    CHECK(hires->level == "hires");
    CHECK(bili::select_audio(data, Quality::master)->level == "master");

    const auto lossless_only = read_json(R"({"dash":{"flac":{"audio":{"baseUrl":"https://upos-sz.bilivideo.com/only-flac.m4s","bandwidth":800000,"codecs":"flac","mimeType":"audio/flac"}}}})");
    CHECK(bili::select_audio(lossless_only, Quality::standard)->url.ends_with("/only-flac.m4s"));
}

TEST_CASE("Bilibili search accepts archive links and keeps the source cover") {
    auto search = bili::parse_video_search(read_json(R"({"numPages":1,"numResults":1,"result":[
      {"arcurl":"https://www.bilibili.com/video/BV1xx411c7mD","title":"视频","author":"UP","mid":42,
       "pic":"//i0.hdslb.com/bfs/archive/cover.jpg@320w_180h_1c.webp","duration":"1:02"}
    ]})"), 0, 30);
    REQUIRE(search);
    REQUIRE(search->tracks.size() == 1);
    CHECK(search->tracks.front().id == "BV1xx411c7mD");
    CHECK(search->tracks.front().cover == "https://i0.hdslb.com/bfs/archive/cover.jpg");
}

TEST_CASE("Bilibili QR confirmation exchanges the returned URL for the session cookie") {
    std::string base;
    int exchange_requests = 0;
    test::Server server([&](std::string_view request) {
        if (request.starts_with("GET /x/passport-login/web/qrcode/generate?")) {
            return test::ok(R"({"code":0,"data":{"qrcode_key":"key","url":"https://bilibili.example/scan"}})");
        }
        if (request.starts_with("GET /x/passport-login/web/qrcode/poll?")) {
            return test::ok(std::string(R"({"code":0,"data":{"code":0,"url":")") + base + R"(/confirm"}})");
        }
        if (request.starts_with("GET /confirm")) {
            ++exchange_requests;
            return test::ok("{}");
        }
        return test::ok("{}");
    });
    base = server.url();
    Loop loop;
    net::Http http;
    bili::Bilibili provider(loop, http, base, base, base);
    auto qr = test::run(loop, provider.qr_start());
    REQUIRE(qr);
    auto status = test::run(loop, provider.qr_poll());
    CHECK_FALSE(status);
    CHECK(exchange_requests == 1);
}

TEST_CASE("Bilibili comments keep reply counts and stop at the last page") {
    auto page = bili::parse_replies(read_json(R"({"page":{"num":2,"size":20,"count":25},"replies":[{"rpid":9,"mid":3,"like":4,"rcount":1,"ctime":1700000000,"action":1,"member":{"mid":"3","uname":"甲","avatar":"https://i0.hdslb.com/a.jpg"},"content":{"message":"好听"}}]})"),
                                    "3");
    REQUIRE(page);
    REQUIRE(page->comments.size() == 1);
    CHECK(page->comments.front().id == "9");
    CHECK(page->comments.front().liked);
    CHECK(page->comments.front().owned);
    CHECK(page->comments.front().replies == 1);
    CHECK(page->total == 25);
    CHECK_FALSE(page->more);
}

TEST_CASE("Bilibili multi-page videos expose each page as a track in one album") {
    const auto data = read_json(R"({"bvid":"BV1xx411c7mD","aid":170001,"title":"<em>合集</em>","pic":"//i0.hdslb.com/video.jpg","owner":{"mid":42,"name":"UP"},"pages":[
      {"cid":1001,"page":1,"part":"第一 P","duration":120},
      {"cid":1002,"page":2,"part":"第二 P","duration":180}
    ]})");
    const auto tracks = bili::pages_from_view(data);
    REQUIRE(tracks);
    REQUIRE(tracks->size() == 2);
    CHECK(tracks->front().id == "BV1xx411c7mD:1001");
    CHECK(tracks->front().title == "第一 P");
    CHECK(tracks->front().album == "合集");
    CHECK(tracks->front().album_id == "BV1xx411c7mD");
    CHECK(tracks->back().type == 2);
    CHECK(tracks->back().duration == 180);
    CHECK(tracks->back().artist_id == "42");
}
