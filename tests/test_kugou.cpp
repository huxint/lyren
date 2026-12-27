#include <doctest/doctest.h>
#include "async.hpp"
#include "http_server.hpp"
#include <openssl/evp.h>

#include <algorithm>
#include <memory>

#include "core/encoding.hpp"
#include "kugou/kugou.hpp"
#include "kugou/json.hpp"

using namespace lyren;

TEST_CASE("KuGou signatures cover raw parameter values and the exact JSON bytes") {
    kugou::Params query{{"dfid", "-"},          {"mid", "00000000000000000000000000000001"},
                        {"uuid", "-"},          {"appid", "1005"},
                        {"clientver", "20489"}, {"clienttime", "1700000000"},
                        {"type", "1"},          {"plat", "4"},
                        {"srcappid", "2919"},   {"qrcode_txt", "https://h5.kugou.com/apps/loginQRCode/html/index.html?appid=1005&"}};
    CHECK(kugou::sign(query, {}, kugou::login_salt) == "2d59cbf72eb87de841f349e5c327d337");
    auto request = kugou::request("https://login-user.kugou.com/v2/qrcode", query, {}, kugou::login_salt);
    CHECK(request.url.contains("qrcode_txt=https%3A%2F%2Fh5.kugou.com%2Fapps%2FloginQRCode%2Fhtml%2Findex.html%3Fappid%3D1005%26"));
    CHECK(request.url.contains("signature=2d59cbf72eb87de841f349e5c327d337"));
    CHECK_FALSE(request.body);

    query.erase("type");
    query.erase("srcappid");
    query.erase("qrcode_txt");
    query["plat"] = "1";
    query["userid"] = "42";
    query["token"] = "synthetic-token";
    std::string body = R"({"userid":"42","token":"synthetic-token","total_ver":979,"type":2,"page":1,"pagesize":100})";
    CHECK(kugou::sign(query, body, kugou::android_salt) == "c1dffdcfa3b2b244f5016b344337d1fd");
    request = kugou::request("https://gateway.kugou.com/v7/get_all_list", query, body, kugou::android_salt);
    CHECK(request.body == body);
    CHECK(kugou::sign(query, body + '\n', kugou::android_salt) != "c1dffdcfa3b2b244f5016b344337d1fd");

    kugou::Params cdn{{"appid", "1058"},   {"clientver", "20000"}, {"module", "playlist"}, {"page", "2"},
                      {"pagesize", "100"}, {"specialid", "42"},    {"srcappid", "2919"},   {"type", "0"}};
    CHECK(kugou::sign(cdn, {}, kugou::login_salt) == "625e27b2f8e2170abd8acefdad6d8d76");
}

TEST_CASE("KuGou device registration encrypts a persistent Linux identity") {
    Loop loop;
    net::Http http;
    kugou::Client client(loop, http);
    client.session = {{"mid", "00000000000000000000000000000001"}, {"userid", "42"}, {"token", "synthetic-token"}};
    auto request = client.device_request("abc123");
    REQUIRE(request);
    CHECK(request->url.starts_with("https://userservice.kugou.com/risk/v3/r_register_dev?"));
    CHECK(request->url.contains("mid=00000000000000000000000000000001"));
    CHECK(request->url.contains("userid=42"));
    CHECK(request->url.contains("part=1&platid=1"));
    CHECK(std::ranges::contains(request->headers, std::string("Content-Type: application/x-www-form-urlencoded")));
    REQUIRE(request->body);

    // Independently derived with openssl: the ASCII halves of MD5("abc123") are the AES key and IV.
    constexpr unsigned char key[] = "e99a18c428cb38d5", iv[] = "f260853678922e03";
    const auto encrypted = encoding::unbase64(*request->body);
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> aes(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    EVP_DecryptInit_ex(aes.get(), EVP_aes_128_cbc(), nullptr, key, iv);
    std::string plain(encrypted.size() + 16, '\0');
    int first = 0, last = 0;
    auto *out = reinterpret_cast<unsigned char *>(plain.data());
    REQUIRE(EVP_DecryptUpdate(aes.get(), out, &first, reinterpret_cast<const unsigned char *>(encrypted.data()), static_cast<int>(encrypted.size())) == 1);
    REQUIRE(EVP_DecryptFinal_ex(aes.get(), out + first, &last) == 1);
    plain.resize(static_cast<size_t>(first + last));
    auto device = kugou::parse_json(plain);
    REQUIRE(device);
    CHECK(json::text(*device, "uuid") == client.get("mid"));
    CHECK(json::text(*device, "brand") == "Linux");
    CHECK(json::text(*device, "device") == "lyren");

    client.session["dfid"] = "registered-device";
    const auto query = client.common();
    CHECK(query.at("dfid") == "registered-device");
    CHECK(query.at("mid") == "00000000000000000000000000000001");
    CHECK(std::ranges::contains(client.headers(query), std::string("dfid: registered-device")));
}

TEST_CASE("KuGou registration decrypts server replies and preserves verification failures") {
    // Independent openssl AES-CBC fixtures; the second ciphertext happens to start with '{'.
    const std::pair<std::string_view, std::string_view> fixtures[] = {
        {"abc123", "Pd6Zkmhm5I0bk9TeAFcvYd9i0cW63lnDl0TxWbTMlAp734Mzbyh9JLs5dHBNSB7zBfCNxXd4UY6mYQnHOMc51Q=="},
        {"000048", "ezgMYNA2Gs5tNLJDySBWDagf1DJflEFrqWX2wOWWW/k2YngHKC5i2OPeXF6K3VA2PAJ/BDw6ovaSqCsDyxrlmA=="},
    };
    for (const auto &[secret, encoded] : fixtures) {
        const auto body = encoding::unbase64(encoded);
        auto dfid = kugou::parse_device_response(body, secret);
        REQUIRE(dfid);
        CHECK(*dfid == "registered-device");
        CHECK_FALSE(kugou::parse_device_response(body.substr(0, body.size() - 1), secret));
    }
    CHECK_FALSE(kugou::parse_device_response(R"({"status":1,"error_code":0,"data":{"dfid":"-"}})", "abc123"));
    auto refused = kugou::parse_device_response(R"({"status":0,"error_code":20028,"error_msg":"请先完成手机验证"})", "abc123");
    REQUIRE_FALSE(refused);
    CHECK(refused.error() == "请先完成手机验证");
}

TEST_CASE("KuGou search preserves large IDs and advances a short service page") {
    auto page = kugou::parse_search(R"({"error_code":0,"data":{"total":70,"lists":[{
        "FileHash":"abcdefabcdefabcdefabcdefabcdefab","Audioid":9007199254740993,"MixSongID":"9007199254740995",
        "SongName":"测试曲","Singers":[{"id":3520,"name":"甲"},{"id":2,"name":"乙"}],
        "AlbumID":"42","AlbumName":"专辑","Duration":269,"PayType":3,
        "Image":"http://imge.kugou.com/stdmusic/{size}/cover.jpg"
    }]}})",
                                    SearchKind::tracks, 0, 30);
    REQUIRE(page);
    REQUIRE(page->tracks.size() == 1);
    CHECK(page->next_offset == 30);
    CHECK(page->tracks[0].source == Source::kugou);
    CHECK(page->tracks[0].id == "ABCDEFABCDEFABCDEFABCDEFABCDEFAB");
    CHECK(page->tracks[0].mid == "9007199254740993");
    CHECK(page->tracks[0].media == "9007199254740995");
    CHECK(page->tracks[0].artist == "甲 / 乙");
    CHECK(page->tracks[0].artist_id == "3520");
    CHECK(page->tracks[0].duration == 269);
    CHECK(page->tracks[0].entitlement == Entitlement::vip);
    auto ugc = kugou::parse_search(R"({"error_code":0,"data":{"total":2,"lists":[
        {"FileHash":"abcdefabcdefabcdefabcdefabcdefab","SongName":"翻唱","Singers":[{"id":0,"name":"路人"}],"Duration":180},
        {"FileHash":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","SongName":"无歌手数组","SingerName":"独立音乐人","Singers":[],"Duration":200}
    ]}})",
                                   SearchKind::tracks, 0, 30);
    REQUIRE(ugc);
    REQUIRE(ugc->tracks.size() == 2);
    CHECK(ugc->tracks[0].artist == "路人");
    CHECK(ugc->tracks[0].artist_id.empty());
    CHECK(ugc->tracks[1].artist == "独立音乐人");
    CHECK(ugc->tracks[1].artist_id.empty());
    CHECK_FALSE(kugou::parse_search(R"({"error_code":20028,"data":{"total":0,"lists":[]}})", SearchKind::tracks, 0, 30));
    CHECK_FALSE(kugou::parse_search(R"({"error_code":0,"data":{"total":70,"lists":[]}})", SearchKind::tracks, 30, 30));
}

TEST_CASE("KuGou track and artist search sign gateway complexsearch requests") {
    constexpr std::string_view hash_a = "CBFA7DDE592B23322E21E4BDAA9BE9F9";
    auto verify_signed_query = [](std::string_view line) {
        const auto q = line.find('?');
        const auto sp = line.find(' ', q);
        REQUIRE(q != std::string_view::npos);
        REQUIRE(sp != std::string_view::npos);
        kugou::Params params;
        std::string signature;
        std::string_view qs = line.substr(q + 1, sp - q - 1);
        while (!qs.empty()) {
            const auto amp = qs.find('&');
            const auto pair = qs.substr(0, amp);
            const auto eq = pair.find('=');
            REQUIRE(eq != std::string_view::npos);
            auto key = encoding::url_decode(pair.substr(0, eq));
            auto val = encoding::url_decode(pair.substr(eq + 1));
            if (key == "signature") {
                signature = std::move(val);
            } else {
                params.emplace(std::move(key), std::move(val));
            }
            if (amp == std::string_view::npos) {
                break;
            }
            qs.remove_prefix(amp + 1);
        }
        CHECK_FALSE(signature.empty());
        CHECK(signature == kugou::sign(params, {}, kugou::android_salt));
        return params;
    };

    bool saw_song = false, saw_author = false;
    test::Server server([&](std::string_view req) {
        const auto line = req.substr(0, req.find("\r\n"));
        if (req.starts_with("GET /v2/search/song?")) {
            saw_song = true;
            CHECK(req.contains("x-router: complexsearch.kugou.com"));
            auto params = verify_signed_query(line);
            CHECK(params["keyword"] == "陈奕迅");
            CHECK(params["platform"] == "AndroidFilter");
            CHECK(params["appid"] == "1005");
            CHECK(params["dfid"] == "-");
            CHECK(params["mid"] == "00000000000000000000000000000001");
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"total":1,"lists":[{{"FileHash":"{}","Audioid":301369737,"MixSongID":"32078343",
                "SongName":"最佳损友","Singers":[{{"id":420,"name":"陈奕迅"}}],"AlbumID":"964332","AlbumName":"Life Continues","Duration":233}}]}}}})",
                                        hash_a));
        }
        if (req.starts_with("GET /v1/search/author?")) {
            saw_author = true;
            CHECK(req.contains("x-router: complexsearch.kugou.com"));
            auto params = verify_signed_query(line);
            CHECK(params["keyword"] == "周杰伦");
            CHECK(params["appid"] == "1005");
            return test::ok(R"({"status":1,"error_code":0,"data":{"total":1,"lists":[{"AuthorId":3520,"AuthorName":"周杰伦","Avatar":"http://img/jay.jpg","AudioCount":1904}]}})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"mid", "00000000000000000000000000000001"}};

    auto tracks = test::run(loop, provider.search("陈奕迅", SearchKind::tracks, 0, 10));
    REQUIRE(tracks);
    CHECK(saw_song);
    REQUIRE(tracks->tracks.size() == 1);
    CHECK(tracks->tracks[0].id == hash_a);
    CHECK(tracks->tracks[0].artist_id == "420");

    auto artists = test::run(loop, provider.search("周杰伦", SearchKind::artists, 0, 20));
    REQUIRE(artists);
    CHECK(saw_author);
    REQUIRE(artists->cards.size() == 1);
    CHECK(artists->cards[0].id == "3520");
}

TEST_CASE("KuGou verification challenges are distinguished from request failures") {
    const Language before = language();
    for (auto selected : {Language::en, Language::zh}) {
        const auto expected = selected == Language::en ? "KuGou Music requires security verification (20028)" : "酷狗音乐要求安全验证 (20028)";
        for (auto body : {R"({"status":0,"error_code":20028})", R"({"status":0,"errcode":"20028"})"}) {
            set_language(selected);
            auto account = kugou::parse_response(body, true);
            auto stream = kugou::parse_stream(body, false, "128");
            set_language(before);
            REQUIRE_FALSE(account);
            CHECK(account.error() == expected);
            REQUIRE_FALSE(stream);
            CHECK(stream.error() == expected);
        }
    }
    auto explained = kugou::parse_response(R"({"status":0,"error_code":20028,"error_msg":"请先完成手机验证"})");
    REQUIRE_FALSE(explained);
    CHECK(explained.error() == "请先完成手机验证");
}

TEST_CASE("KuGou metadata preserves order and resolves retired hashes only in a unique single lookup") {
    const std::string body = R"({"error_code":0,"data":[[
        {"songname":"Second","author_name":"Artist","album_info":{"album_id":9007199254740993},
         "audio_info":{"hash":"BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB","audio_id":"11","timelength":"205500"}}
    ],[
        {"songname":"First","audio_info":{"hash":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","hash_320":"CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC","audio_id":9007199254740995,"timelength":180000}}
    ]]})";
    std::vector<std::string> hashes{"CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC", "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"};
    auto songs = kugou::parse_metadata(body, hashes);
    REQUIRE(songs);
    REQUIRE(songs->size() == 3);
    CHECK((*songs)[0].title == "First");
    CHECK((*songs)[0].mid == "9007199254740995");
    CHECK((*songs)[1].album_id == "9007199254740993");
    CHECK((*songs)[1].duration == 205);
    CHECK((*songs)[2].title == "First");
    hashes.push_back("DDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDD");
    CHECK_FALSE(kugou::parse_metadata(body, hashes));
    std::vector<std::string> retired{"DDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDD"};
    CHECK_FALSE(kugou::parse_metadata(body, retired));
    const auto resolved = kugou::parse_metadata(R"({"error_code":0,"data":[[
        {"songname":"New file","audio_info":{"hash":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","audio_id":"11"}}
    ]]})",
                                                retired);
    REQUIRE(resolved);
    CHECK(resolved->front().id == "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    CHECK(resolved->front().mid == "11");
    CHECK_FALSE(kugou::parse_metadata(R"({"error_code":0,"data":[[
        {"songname":"Unidentified file","audio_info":{"hash":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"}}
    ]]})",
                                      retired));
}

TEST_CASE("KuGou stream responses preserve preview offsets and reject unavailable audio") {
    const auto body = R"({"status":1,"url":["https://audio.example/preview.mp3"],"extName":"mp3","timeLength":269,
        "volume_gain":-2.5,"volume_peak":0.8,"hash_offset":{"start_ms":69600,"end_ms":129600}})";
    auto preview = kugou::parse_stream(body, true, "128");
    REQUIRE(preview);
    CHECK(preview->trial);
    CHECK(preview->trial_start == doctest::Approx(69.6));
    CHECK(preview->gain == doctest::Approx(-2.5));
    CHECK(preview->peak == doctest::Approx(0.8));
    auto full = kugou::parse_stream(body, false, "320");
    REQUIRE(full);
    CHECK_FALSE(full->trial);
    CHECK(full->trial_start == 0);
    CHECK(full->level == "exhigh");
    CHECK_FALSE(kugou::parse_stream(R"({"status":2,"priv_status":0})", false, "128"));
    CHECK_FALSE(kugou::parse_stream(R"({"status":1,"url":["https://audio.example/encrypted.kgg"],"extName":"kgg"})", false, "128"));
}

TEST_CASE("KuGou KRC decodes relative word timing and keeps translations with sorted lines") {
    // Independent zlib + XOR fixture: two out-of-order Chinese lines and a language payload.
    auto bytes = encoding::unbase64("a3JjMTjb6rkX/j9oHHp+mIR/mqMKdVNC1jhDcqH6G2XMIGM7Y9sTS+3AXzvNi7t+7W5kS027q+WssAbVozQC0L2Y/FUzFavlLRnGeiI6u+7lb1LKgmzr5HSPJmVzOmL/"
                                    "zL8DCvnl7HtSPgBL0HKdoE9cZ/ktJ5YTmQZvV5o6/VbwZ+lCWuMhsEqQvE/zXt4v1cKlcYw82wNxJXQ1zQFY");
    auto lyrics = kugou::parse_krc(bytes);
    REQUIRE(lyrics);
    REQUIRE(lyrics->size() == 2);
    CHECK((*lyrics)[0].time == 1.0);
    CHECK((*lyrics)[0].text == "你好");
    CHECK((*lyrics)[0].translation == "Hello");
    REQUIRE((*lyrics)[0].words.size() == 2);
    CHECK((*lyrics)[0].words[1].start_ms == 1200);
    CHECK((*lyrics)[0].words[1].from == 3);
    CHECK((*lyrics)[0].words[1].to == 6);
    CHECK((*lyrics)[1].translation == "World");
    CHECK((*lyrics)[1].words[1].start_ms == 2400);
    CHECK_FALSE(kugou::parse_krc("krc1invalid"));
    auto lrc = kugou::parse_lyric_download(R"({"fmt":"lrc","content":"WzAwOjAwLjAwXea1i+ivleatjOivjQo="})");
    REQUIRE(lrc);
    REQUIRE(lrc->size() == 1);
    CHECK(lrc->front().text == "测试歌词");
}

TEST_CASE("KuGou downloads lyrics for the matching singer and recording length") {
    test::Server server([](std::string_view req) {
        if (req.starts_with("GET /search?")) {
            return test::ok(R"({"candidates":[
                {"id":"cover","accesskey":"a","song":"Song","singer":"Other","duration":225000},
                {"id":"long","accesskey":"b","song":"Song","singer":"Singer","duration":270000},
                {"id":"match","accesskey":"c","song":"Song","singer":"Singer","duration":225442}]})");
        }
        CHECK(req.starts_with("GET /download?"));
        CHECK(req.contains("id=match&"));
        return test::ok(R"({"fmt":"lrc","content":"WzAwOjAwLjAwXea1i+ivleatjOivjQo="})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    auto lyrics = test::run(loop, provider.lyrics({.id = "hash", .title = "Song", .artist = "Singer", .duration = 225}));
    REQUIRE(lyrics);
    CHECK(lyrics->size() == 1);
}

TEST_CASE("KuGou resolves liked list by is_def=2, maps quality hashes for removal, and refuses generic id as fileid") {
    constexpr std::string_view hash_a = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    constexpr std::string_view hash_c = "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC";
    constexpr std::string_view hash_bad = "DDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDD";
    std::string added_body, deleted_body;
    bool has_liked = true;
    test::Server server([&](std::string_view req) {
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("POST /v7/get_all_list?")) {
            if (!has_liked) {
                return test::ok(R"({"status":1,"data":{"total":1,"total_ver":1,"info":[
                    {"listid":2,"name":"普通歌单","is_def":0,"count":1,"list_create_userid":"42"}
                ]}})");
            }
            return test::ok(R"({"status":1,"data":{"total":3,"total_ver":12,"info":[
                {"listid":2,"name":"非红心歌单","is_def":0,"count":1,"list_create_userid":"42"},
                {"listid":4,"name":"我喜欢","is_def":2,"count":2,"list_create_userid":"42"},
                {"listid":9,"name":"自建歌单","is_def":0,"count":1,"list_create_userid":"42"}
            ]}})");
        }
        if (req.starts_with("POST /v4/get_list_all_file_v3?")) {
            auto parsed = kugou::parse_json(body);
            if (parsed && json::text(*parsed, "listid") == "9") {
                return test::ok(std::format(R"({{"status":1,"data":{{"count":1,"info":[{{"hash":"{}","id":17}}]}}}})", hash_bad));
            }
            return test::ok(std::format(R"({{"status":1,"data":{{"count":1,"info":[{{"hash":"{}","fileid":1002}}]}}}})", hash_c));
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            return test::ok(std::format(R"({{"error_code":0,"data":[[{{"songname":"Canonical","author_name":"Singer",
                "audio_info":{{"hash":"{}","hash_320":"{}","audio_id":"11","timelength":210000}}}}]]}})",
                                        hash_a, hash_c));
        }
        if (req.starts_with("POST /cloudlist.service/v6/add_song?")) {
            added_body = std::string(body);
            return test::ok(R"({"status":1,"error_code":0,"data":{}})");
        }
        if (req.starts_with("POST /v4/delete_songs?")) {
            deleted_body = std::string(body);
            return test::ok(R"({"status":1,"error_code":0,"data":{}})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"userid", "42"}, {"token", "unit-token"}, {"mid", "device"}, {"dfid", "registered"}};

    auto lists = test::run(loop, provider.user_playlists("42"));
    REQUIRE(lists);
    CHECK(lists->first.id == "account:4");
    CHECK(lists->first.owned);
    REQUIRE(lists->second.size() == 2);
    CHECK(lists->second[0].id == "account:2");
    CHECK(lists->second[1].id == "account:9");

    // Quality hash C stored in playlist resolves to canonical Track::id A for both liked_ids and removal.
    auto liked = test::run(loop, provider.liked_ids("42"));
    REQUIRE(liked);
    CHECK(*liked == std::vector<std::string>{std::string(hash_a)});

    Track song{.id = std::string(hash_a), .media = "7788", .title = "Song A", .artist = "Singer", .album_id = "99", .duration = 210, .source = Source::kugou};
    REQUIRE(test::run(loop, provider.like(song, true)));
    auto added = kugou::parse_json(added_body);
    REQUIRE(added);
    CHECK(json::text(*added, "listid") == "4");
    const auto &added_rows = json::array(json::field(*added, "data"));
    REQUIRE(added_rows.size() == 1);
    CHECK(json::text(added_rows[0], "hash") == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    CHECK(json::count(json::field(added_rows[0], "album_id")) == 99);
    CHECK(json::count(json::field(added_rows[0], "mixsongid")) == 7788);

    REQUIRE(test::run(loop, provider.like(song, false)));
    auto deleted = kugou::parse_json(deleted_body);
    REQUIRE(deleted);
    CHECK(json::text(*deleted, "listid") == "4");
    const auto &deleted_rows = json::array(json::field(*deleted, "data"));
    REQUIRE(deleted_rows.size() == 1);
    CHECK(json::count(json::field(deleted_rows[0], "fileid")) == 1002);

    // A playlist row lacking fileid (having only generic "id") fails before calling delete_songs.
    deleted_body.clear();
    auto missing_fileid = test::run(loop, provider.edit_playlist("account:9", Track{.id = std::string(hash_bad), .source = Source::kugou}, false));
    CHECK_FALSE(missing_fileid);
    CHECK(deleted_body.empty());

    // An account with no is_def == 2 playlist refuses to mutate listid 2.
    has_liked = false;
    ++provider.client.session_gen;
    added_body.clear();
    CHECK_FALSE(test::run(loop, provider.like(song, true)));
    CHECK(added_body.empty());
}

TEST_CASE("KuGou creates, renames, and deletes playlists with encrypted cloudlist protocol and safe fields") {
    std::string create_body, modify_url, delete_url;
    std::atomic<int> repeated_pages = 0;
    test::Server server([&](std::string_view req) {
        const auto line_end = req.find("\r\n");
        const auto line = req.substr(0, line_end);
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("POST /cloudlist.service/v5/add_list?")) {
            create_body = std::string(body);
            return test::ok(R"({"status":1,"error_code":0,"data":{"info":{"listid":321}}})");
        }
        if (req.starts_with("POST /v7/get_all_list?")) {
            if (repeated_pages > 0) {
                ++repeated_pages;
                return test::ok(R"({"status":1,"data":{"total":3,"info":[{"listid":321}]}})");
            }
            return test::ok(R"({"status":1,"data":{"total":1,"total_ver":88,"info":[
                {"listid":321,"name":"Old","type":0,"sort":3,"pic":"http://imge.kugou.com/{size}/a.jpg","list_create_userid":"42"}
            ]}})");
        }
        if (req.starts_with("POST /v1/modify_list?")) {
            modify_url = std::string(line);
            CHECK(req.contains("x-router: cloudlist.service.kugou.com"));
            CHECK_FALSE(body.empty());
            return test::ok(R"({"status":1,"error_code":0})");
        }
        if (req.starts_with("POST /v2/delete_list?")) {
            delete_url = std::string(line);
            CHECK(req.contains("x-router: cloudlist.service.kugou.com"));
            CHECK(req.contains("Content-Type: application/x-www-form-urlencoded"));
            CHECK_FALSE(encoding::unbase64(body).empty());
            return test::ok(R"({"status":1,"error_code":0})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"userid", "42"}, {"token", "unit-token"}, {"mid", "device"}, {"dfid", "registered"}};

    auto created = test::run(loop, provider.create_playlist("Night", true));
    REQUIRE(created);
    CHECK(created->id == "account:321");
    CHECK(created->owned);
    auto create_json = kugou::parse_json(create_body);
    REQUIRE(create_json);
    CHECK(json::text(*create_json, "name") == "Night");
    CHECK(json::count(json::field(*create_json, "is_pri")) == 1);

    // Base64-wrapped AES-CBC with secret "000437" (where raw decrypt yields valid PKCS#7 garbage) still decodes to valid JSON.
    auto b64_req = provider.client.cloud_request("https://gateway.kugou.com/v2/delete_list", R"({"status":1,"error_code":0,"data":{}})", "000437", true);
    REQUIRE(b64_req);
    CHECK(std::ranges::contains(b64_req->headers, std::string("Content-Type: application/x-www-form-urlencoded")));
    CHECK(b64_req->url.contains("signature="));
    auto b64_dec = kugou::decrypt_cloud_response(*b64_req->body, "000437");
    REQUIRE(b64_dec);
    CHECK(*b64_dec == R"({"status":1,"error_code":0,"data":{}})");

    REQUIRE(test::run(loop, provider.update_playlist("account:321", {.name = "New", .about = "Updated intro"})));
    CHECK(modify_url.contains("p="));
    CHECK(modify_url.contains("key="));
    CHECK_FALSE(test::run(loop, provider.update_playlist("account:999", {.name = "Missing"})));

    repeated_pages = 1;
    modify_url.clear();
    CHECK_FALSE(test::run(loop, provider.update_playlist("account:999", {.name = "Missing"})));
    CHECK(repeated_pages == 3);
    CHECK(modify_url.empty());

    REQUIRE(test::run(loop, provider.delete_playlist("account:321")));
    CHECK(delete_url.contains("signature="));
    CHECK(delete_url.contains("p="));
    CHECK_FALSE(test::run(loop, provider.delete_playlist("not-an-account-id")));
}

TEST_CASE("KuGou share links preserve album_id and resolve mixsong and album/info pages") {
    constexpr std::string_view hash_a = "FB6C0A7EC637ECFA8438A4B4475F0170";
    std::string audio_req_body;
    std::string album_song_req;
    test::Server server([&](std::string_view req) {
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("GET /mixsong/gdpjybae.html")) {
            return test::ok(std::format(R"(<html><script>var dataFromSmarty = [{{"hash":"{}","album_id":216090078}}];</script></html>)", hash_a));
        }
        if (req.starts_with("GET /album/info/247h95/")) {
            return test::ok(R"(<html><script>var label = "list_id"; var unrelated = "123"; var list_id = "98765";</script></html>)");
        }
        if (req.starts_with("GET /api/v3/album/song?")) {
            album_song_req = std::string(req.substr(0, req.find("\r\n")));
            return test::ok(std::format(R"json({{"errcode":0,"data":{{"total":1,"info":[{{"hash":"{}","album_audio_id":"55"}}]}}}})json", hash_a));
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            audio_req_body = std::string(body);
            return test::ok(std::format(R"({{"error_code":0,"data":[[{{"songname":"Track","author_name":"Artist",
                "album_info":{{"album_id":"216090078","album_name":"Edition"}},
                "audio_info":{{"hash":"{}","audio_id":"11","timelength":180000}}}}]]}})",
                                        hash_a));
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());

    auto direct = test::run(loop, provider.track_detail(std::string(hash_a) + ":216090078"));
    REQUIRE(direct);
    CHECK(direct->id == hash_a);
    CHECK(direct->album_id == "216090078");
    CHECK(audio_req_body.contains(R"("album_id":216090078)"));

    audio_req_body.clear();
    auto via_mixsong = test::run(loop, provider.track_detail("mixsong:gdpjybae"));
    REQUIRE(via_mixsong);
    CHECK(via_mixsong->id == hash_a);
    CHECK(audio_req_body.contains(R"("album_id":216090078)"));

    auto alb = test::run(loop, provider.album("info:247h95"));
    REQUIRE(alb);
    CHECK(album_song_req.contains("albumid=98765"));
    REQUIRE(alb->tracks.size() == 1);
    CHECK(alb->tracks.front().album_id == "98765");
}

TEST_CASE("KuGou initializes cleanly when risk registration returns empty data, and loads playlist/album metadata and new releases") {
    constexpr std::string_view hash_a = "FB6C0A7EC637ECFA8438A4B4475F0170";
    std::atomic<int> reg_calls = 0;
    test::Server server([&](std::string_view req) {
        if (req.starts_with("POST /risk/v3/r_register_dev?")) {
            ++reg_calls;
            return test::ok(R"({"status":1,"error_code":0,"data":[]})");
        }
        if (req.starts_with("GET /v2/get_other_list_file?")) {
            return test::ok(std::format(R"({{"status":1,"errcode":0,"data":{{"count":1,"info":[{{"hash":"{}","mixsongid":32086078,
                "singerinfo":[{{"id":26964,"name":"Josh Turner"}},{{"id":114157,"name":"Ricky Skaggs"}}]}}]}}}})",
                                        hash_a));
        }
        if (req.starts_with("GET /api/v3/special/info?")) {
            return test::ok(R"({"status":1,"errcode":0,"data":{"specialname":"乡村之旅","imgurl":"http://c1.kgimg.com/{size}/a.jpg",
                "nickname":"蔓若","suid":1049,"intro":"  自然  ","tags":[{"tagname":"乡村"},{"tagname":"治愈"}],
                "playcount":17234,"collectcount":216,"songcount":1}})");
        }
        if (req.starts_with("GET /api/v3/album/info?")) {
            return test::ok(R"({"status":1,"errcode":0,"data":{"singername":"陈奕迅","singerid":420,"publishtime":"2006-02-18 00:00:00","intro":"  经典  "}})");
        }
        if (req.starts_with("GET /api/v3/album/song?")) {
            return test::ok(std::format(R"json({{"errcode":0,"data":{{"total":1,"info":[{{"hash":"{}","album_audio_id":"55"}}]}}}})json", hash_a));
        }
        if (req.starts_with("GET /api/v3/album/list?")) {
            CHECK(req.contains("type=2"));
            return test::ok(R"({"errcode":0,"data":{"total":25,"info":[{"albumid":99,"albumname":"New LP","singername":"Singer","imgurl":"http://img/{size}/a.jpg"}]}})");
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            return test::ok(std::format(R"({{"error_code":0,"data":[[{{"songname":"Track","author_name":"陈奕迅",
                "album_info":{{"album_id":"964332","album_name":"LP"}},
                "audio_info":{{"hash":"{}","audio_id":"11","timelength":180000}}}}]]}})",
                                        hash_a));
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());

    // Risk-cluster empty data retries once, and anonymous initialize still succeeds with mid set.
    REQUIRE(test::run(loop, provider.initialize()));
    CHECK(reg_calls == 2);
    CHECK_FALSE(provider.client.get("mid").empty());

    auto pl = test::run(loop, provider.playlist({.source = Source::kugou, .id = "3339907"}));
    REQUIRE(pl);
    CHECK(pl->title == "乡村之旅");
    CHECK(pl->creator == "蔓若");
    CHECK(pl->creator_id == "1049");
    CHECK(pl->about == "自然");
    CHECK(pl->tags == std::vector<std::string>{"乡村", "治愈"});
    CHECK(pl->play_count == 17234);
    CHECK(pl->subscribed_count == 216);
    REQUIRE(pl->tracks.size() == 1);
    CHECK(pl->tracks[0].media == "32086078");
    CHECK(pl->tracks[0].artist == "Josh Turner / Ricky Skaggs");
    CHECK(pl->tracks[0].artist_id == "26964");
    REQUIRE(pl->tracks[0].artists.size() == 2);
    CHECK(pl->tracks[0].artists[0].id == "26964");
    CHECK(pl->tracks[0].artists[1].id == "114157");
    CHECK(pl->tracks[0].artists[1].name == "Ricky Skaggs");

    auto alb = test::run(loop, provider.album("964332"));
    REQUIRE(alb);
    CHECK(alb->artist == "陈奕迅");
    CHECK(alb->artist_id == "420");
    CHECK(alb->date == "2006-02-18");
    CHECK(alb->about == "经典");

    auto releases = test::run(loop, provider.new_albums("2", 0));
    REQUIRE(releases);
    CHECK(releases->total == 25);
    CHECK(releases->next_offset == 20);
    REQUIRE(releases->cards.size() == 1);
    CHECK(releases->cards[0].id == "99");
}

TEST_CASE("KuGou artist search, chart playlist metadata, and artist profile/alias") {
    constexpr std::string_view hash_a = "FB6C0A7EC637ECFA8438A4B4475F0170";
    auto artists =
        kugou::parse_search(R"({"status":1,"error_code":0,"data":{"total":36,"lists":[{"AuthorId":3520,"AuthorName":"周杰伦","Avatar":"http://img/jay.jpg","AudioCount":1904}]}})",
                            SearchKind::artists, 0, 20);
    REQUIRE(artists);
    CHECK(artists->total == 36);
    CHECK(artists->next_offset == 20);
    REQUIRE(artists->cards.size() == 1);
    CHECK(artists->cards[0].kind == CardKind::artist);
    CHECK(artists->cards[0].id == "3520");
    CHECK(artists->cards[0].title == "周杰伦");
    CHECK(artists->cards[0].count == 1904);

    test::Server server([&](std::string_view req) {
        if (req.starts_with("GET /api/v3/rank/song?")) {
            return test::ok(std::format(R"json({{"errcode":0,"data":{{"total":1,"info":[{{"hash":"{}"}}]}}}})json", hash_a));
        }
        if (req.starts_with("GET /api/v3/rank/info?")) {
            return test::ok(R"({"status":1,"errcode":0,"data":{"rankname":"飙升榜","imgurl":"http://img/{size}/top.png","intro":"第一行\r\n第二行\r\n"}})");
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            return test::ok(std::format(
                R"({{"error_code":0,"data":[[{{"songname":"Track","author_name":"周杰伦","audio_info":{{"hash":"{}","audio_id":"1","timelength":200000}}}}]]}})", hash_a));
        }
        if (req.starts_with("GET /api/v5/singer/info?")) {
            return test::ok(
                R"({"status":1,"errcode":0,"data":{"singername":"周杰伦","alias":" Jay Chou ","imgurl":"http://img/a.jpg","songcount":1904,"albumcount":49,"profile":"  完整简介  ","intro":"旧简介"}})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());

    auto chart = test::run(loop, provider.playlist({.source = Source::kugou, .id = "top:6666"}));
    REQUIRE(chart);
    CHECK(chart->title == "飙升榜");
    CHECK(chart->cover == "http://img/{size}/top.png");
    CHECK(chart->about == "第一行\n第二行");
    REQUIRE(chart->tracks.size() == 1);

    auto info = test::run(loop, provider.artist("3520"));
    REQUIRE(info);
    CHECK(info->alias == "Jay Chou");
    auto intro = test::run(loop, provider.artist_intro("3520"));
    REQUIRE(intro);
    REQUIRE(intro->size() == 1);
    CHECK((*intro)[0].second == "完整简介");
}

TEST_CASE("KuGou handles stream chorus, FM/similar/author bio, comments write, playlist collect/order, and exclusions") {
    constexpr std::string_view hash_a = "FB6C0A7EC637ECFA8438A4B4475F0170";
    constexpr std::string_view hash_b = "8909E1809908CD8E3BF6CF85D98B93F0";
    CHECK(kugou::params_key({{"appid", "1005"}, {"clientver", "20489"}}, "123456").size() == 32);
    auto raw_rsa = kugou::rsa_encrypt(R"({"clienttime":1700000000,"token":"t"})", false, true);
    REQUIRE(raw_rsa);
    CHECK(raw_rsa->size() == 256);
    CHECK_FALSE(kugou::rsa_encrypt(std::string(200, 'x'), false, true));

    std::string fm_action, rec_body, collect_body, comment_add_req, comment_reply_req, comment_del_req, sort_body, edit_excl_body;
    std::string cmt_req_url;
    test::Server server([&](std::string_view req) {
        const auto line = req.substr(0, req.find("\r\n"));
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("POST /v2/get_res_privilege/lite?")) {
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":[{{"album_id":"964332","album_audio_id":"32042828",
                "relate_goods":[{{"quality":"128","hash":"{}"}}]}}]}})",
                                        hash_a));
        }
        if (req.starts_with("GET /v1/audio_climax/audio?")) {
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":[{{"hash":"{}","start_time":"53440","end_time":"77640"}}]}})", hash_a));
        }
        if (req.starts_with("GET /v5/url?") || req.starts_with("GET /tracker/v5/url?")) {
            return test::ok(R"({"status":1,"url":["http://audio.example/track.mp3"],"bitRate":128,"extName":"mp3","timeLength":200})");
        }
        if (req.starts_with("GET /v1/user_verify?")) {
            return test::ok(R"({"status":1,"error_code":0,"data":{"auth":"u:auth"}})");
        }
        if (req.starts_with("GET /v1/authorization?")) {
            return test::ok(R"({"status":1,"error_code":0,"data":{"auth":"t:auth","open_time":"1700000000"}})");
        }
        if (req.starts_with("POST /v2/personal_recommend?")) {
            if (auto j = kugou::parse_json(body)) {
                fm_action = json::text(*j, "action");
            }
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"song_list":[{{"hash":"{}"}}]}}}})", hash_b));
        }
        if (req.starts_with("POST /recommend?")) {
            rec_body = std::string(body);
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"song_list":[{{"hash":"{}"}}]}}}})", hash_a));
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            return test::ok(std::format(
                R"({{"error_code":0,"data":[[{{"songname":"A","author_name":"Jay","audio_info":{{"hash":"{}","audio_id":"11","timelength":180000}},
                "base":{{"album_audio_id":32042828}}}}],[{{"songname":"B","author_name":"Lin","audio_info":{{"hash":"{}","audio_id":"22","timelength":210000}}}}]]}})",
                hash_a, hash_b));
        }
        if (req.starts_with("POST /kmr/v3/author?")) {
            return test::ok(
                R"({"status":1,"error_code":0,"data":{"long_intro":[{"title":"荣誉与主要成就介绍标题","content":"  第一段长期稳定的艺人简介内容，用于验证堆字符串裁剪生命周期  "},{"title":"空白","content":"  "}]}})");
        }
        if (req.starts_with("GET /api/v3/special/info?")) {
            return test::ok(R"({"status":1,"errcode":0,"data":{"specialname":"精选","suid":671372005,"slid":130,"songcount":1}})");
        }
        if (req.starts_with("GET /r/v1/rank/topliked?")) {
            cmt_req_url = std::string(line);
            if (cmt_req_url.contains("childrenid=970096")) {
                return test::ok(R"({"status":1,"err_code":0,"count":0})");
            }
            return test::ok(R"({"status":1,"err_code":0,"count":2,"list":[{"id":88,"user_id":42,"user_name":"Me","content":"Good","like":{"likenum":5},"reply_num":1}]})");
        }
        if (req.contains("commentsv2%2FgetReplyWithLike") || req.contains("commentsv2/getReplyWithLike")) {
            return test::ok(R"({"status":1,"err_code":0,"list":[{"id":99,"tid":88,"user_id":42,"user_name":"Me","content":"Reply","like":{"likenum":1}}]})");
        }
        if (req.contains("r=commentsv3") || req.contains("r=commentsv3%2Fadd")) {
            comment_add_req = std::string(line) + "|" + std::string(body);
            return test::ok(R"({"status":1,"error_code":0,"data":{"id":777}})");
        }
        if (req.contains("r=commentsv2%2Freply") || req.contains("r=commentsv2/reply")) {
            comment_reply_req = std::string(line);
            return test::ok(R"({"status":1,"error_code":0,"id":778})");
        }
        if (req.contains("r=commentsv2%2Fdelcomment") || req.contains("r=commentsv2/delcomment")) {
            comment_del_req = std::string(line);
            return test::ok(R"({"status":1,"error_code":0})");
        }
        if (req.starts_with("POST /cloudlist.service/v5/add_list?")) {
            collect_body = std::string(body);
            return test::ok(R"({"status":1,"error_code":0,"data":{}})");
        }
        if (req.starts_with("POST /v7/get_all_list?")) {
            return test::ok(
                R"({"status":1,"data":{"total":1,"total_ver":1,"info":[{"listid":555,"name":"精选","is_collect":1,"list_ver":9,"list_create_userid":"671372005","list_create_listid":"130"}]}})");
        }
        if (req.starts_with("POST /v2/delete_list?")) {
            return test::ok(R"({"status":1,"error_code":0})");
        }
        if (req.starts_with("POST /v4/get_list_all_file_v3?")) {
            return test::ok(std::format(R"({{"status":1,"data":{{"count":2,"list_ver":15,"info":[{{"hash":"{}","fileid":101}},{{"hash":"{}","fileid":102}}]}}}})", hash_a, hash_b));
        }
        if (req.starts_with("POST /v1/modify_song_sort?")) {
            sort_body = "seen";
            return test::ok(R"({"status":1,"error_code":0})");
        }
        if (req.starts_with("POST /v2/get_list_items?")) {
            return test::ok(
                std::format(R"json({{"status":1,"error_code":0,"data":{{"total":1,"items":[{{"song_k":"{}","song_v":"{{\"n\":\"Lin - B\",\"m\":\"\"}}"}}]}}}})json", hash_b));
        }
        if (req.starts_with("POST /v1/edit_list_items?")) {
            edit_excl_body = std::string(body);
            return test::ok(R"({"status":1,"error_code":0})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });

    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"userid", "42"}, {"token", "unit-token"}, {"mid", "device"}, {"dfid", "registered"}};

    auto s = test::run(loop, provider.stream({.id = std::string(hash_a), .source = Source::kugou}, Quality::standard));
    REQUIRE_MESSAGE(s.has_value(), (s ? std::string{} : s.error()));
    CHECK(s->highlight_from == doctest::Approx(53.44));
    CHECK(s->highlight_to == doctest::Approx(77.64));

    auto fm_tracks = test::run(loop, provider.fm());
    REQUIRE(fm_tracks);
    CHECK(fm_action == "play");
    REQUIRE(fm_tracks->size() == 1);
    CHECK(fm_tracks->front().id == hash_b);

    REQUIRE(test::run(loop, provider.fm_trash({.id = std::string(hash_b), .mid = "22", .source = Source::kugou})));
    CHECK(fm_action == "garbage");

    auto sim = test::run(loop, provider.similar(std::string(hash_a)));
    REQUIRE(sim);
    CHECK(rec_body.contains(R"("ID":32042828)"));
    REQUIRE(sim->size() == 1);

    auto bio = test::run(loop, provider.artist_intro("3520"));
    REQUIRE(bio);
    REQUIRE(bio->size() == 1);
    CHECK((*bio)[0] == std::pair<std::string, std::string>{"荣誉与主要成就介绍标题", "第一段长期稳定的艺人简介内容，用于验证堆字符串裁剪生命周期"});

    auto pcmts = test::run(loop, provider.comments(Subject::playlist, "6025092", true, 1, ""));
    REQUIRE(pcmts);
    CHECK(cmt_req_url.contains("childrenid=collection_3_671372005_130_0"));
    REQUIRE(pcmts->comments.size() == 1);
    CHECK(pcmts->comments.front().owned);

    auto scmts = test::run(loop, provider.comments(Subject::song, std::string(hash_a), true, 1, ""));
    REQUIRE(scmts);
    CHECK_FALSE(cmt_req_url.contains("childrenid="));
    CHECK(cmt_req_url.contains(std::format("schash={}", hash_a)));

    auto empty_album_cmts = test::run(loop, provider.comments(Subject::album, "970096", true, 1, ""));
    REQUIRE(empty_album_cmts);
    CHECK(empty_album_cmts->comments.empty());

    auto preplies = test::run(loop, provider.comment_replies(Subject::playlist, "6025092", "88", 1, ""));
    REQUIRE(preplies);
    REQUIRE(preplies->comments.size() == 1);
    CHECK(preplies->comments.front().id == "88:99");
    CHECK(preplies->comments.front().owned);

    REQUIRE(test::run(loop, provider.post_comment(Subject::album, "964332", "Hello")));
    CHECK(comment_add_req.contains("childrenid=964332"));
    CHECK(comment_add_req.contains(R"("content":"Hello")"));

    REQUIRE(test::run(loop, provider.post_comment(Subject::album, "964332", "Hi", "88:99", "88")));
    CHECK(comment_reply_req.contains("tid=88"));
    CHECK(comment_reply_req.contains("pid=99"));
    CHECK(comment_reply_req.contains("is_t=0"));

    REQUIRE(test::run(loop, provider.delete_comment(Subject::album, "964332", "88:99")));
    CHECK(comment_del_req.contains("cid=99"));
    CHECK(comment_del_req.contains("tid=88"));

    REQUIRE(test::run(loop, provider.collect_playlist("6025092", true)));
    CHECK(collect_body.contains(R"("list_create_gid":"collection_3_671372005_130_0")"));
    CHECK(collect_body.contains(R"("type":1)"));
    REQUIRE(test::run(loop, provider.collect_playlist("6025092", false)));

    REQUIRE(test::run(loop, provider.reorder_playlist("account:555", {{.id = std::string(hash_b)}, {.id = std::string(hash_a)}})));
    CHECK(sort_body == "seen");

    REQUIRE(provider.features.exclusions.list);
    auto blocked = test::run(loop, provider.features.exclusions.list(DislikeKind::song));
    REQUIRE(blocked);
    REQUIRE(blocked->size() == 1);
    CHECK(blocked->front().id == hash_b);
    CHECK(blocked->front().name == "Lin - B");

    auto style_empty = test::run(loop, provider.features.exclusions.list(DislikeKind::style));
    REQUIRE(style_empty);
    CHECK(style_empty->empty());

    REQUIRE(test::run(loop, provider.features.exclusions.set({.id = std::string(hash_b), .name = "Lin - B", .source = Source::kugou, .kind = DislikeKind::song}, false)));
    CHECK(edit_excl_body.contains(R"("action":"delete")"));
}

TEST_CASE("kugou follows artists, reads profile, ranking, recent plays, cloud drive, and radar") {
    constexpr std::string_view hash_a = "0123456789ABCDEF0123456789ABCDEF";
    constexpr std::string_view hash_b = "FEDCBA9876543210FEDCBA9876543210";
    std::string follow_req, upload_req, cloud_url_req;
    test::Server server([&](std::string_view req) -> std::string {
        if (req.starts_with("POST /followservice/v3/follow_singer") || req.starts_with("POST /followservice/v3/unfollow_singer")) {
            follow_req = std::string(req);
            return test::ok(R"({"status":1,"errcode":0,"data":{}})");
        }
        if (req.starts_with("POST /v4/follow_list")) {
            return test::ok(R"({"status":1,"errcode":0,"data":{"lists":[
                {"singerid":3060,"nickname":"Joker Xue","pic":"https://img.example/s1.jpg"},
                {"singerid":0,"nickname":"Regular User","pic":"https://img.example/u1.jpg"}
            ]}})");
        }
        if (req.starts_with("POST /v3/get_my_info")) {
            return test::ok(
                R"({"status":1,"errcode":0,"data":{"nickname":"Listener","pic":"https://img.example/me.jpg","bg_pic":"https://img.example/bg.jpg","descri":"Bio text","follows":11,"fans":3,"vip_type":6,"reg_time":"1700000000"}})");
        }
        if (req.starts_with("POST /v2/get_list")) {
            return test::ok(std::format(R"({{"status":1,"errcode":0,"data":{{"lists":[
                {{"hash":"{}","pc":40}},
                {{"hash":"{}","pc":10}}
            ]}}}})",
                                        hash_a, hash_b));
        }
        if (req.starts_with("POST /playhistory/v1/get_songs")) {
            return test::ok(std::format(R"({{"status":1,"errcode":0,"data":{{"songs":[{{"info":{{"hash":"{}"}}}}]}}}})", hash_a));
        }
        if (req.starts_with("POST /playhistory/v1/upload_songs")) {
            upload_req = std::string(req);
            return test::ok(R"({"status":1,"errcode":0,"data":{}})");
        }
        if (req.starts_with("POST /v1/get_list")) {
            return test::ok(std::format(
                R"({{"status":1,"errcode":0,"data":{{"list_count":1,"list":[{{"hash":"{}","audio_id":11,"album_audio_id":22,"name":"Artist - Cloud Song","timelen":215000}}]}}}})",
                hash_b));
        }
        if (req.starts_with("GET /bsstrackercdngz/v2/query_musicclound_url")) {
            cloud_url_req = std::string(req);
            return test::ok(R"({"status":1,"errcode":0,"data":{"url":"https://cdn.example/cloud.flac"}})");
        }
        if (req.starts_with("POST /everydayrec.service/everyday_style_recommend")) {
            return test::ok(std::format(R"({{"status":1,"errcode":0,"data":{{"song_list":[{{"hash":"{}"}}]}}}})", hash_b));
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            return test::ok(std::format(
                R"({{"status":1,"errcode":0,"data":[
                    {{"songname":"Song A","author_name":"Alpha","album_info":{{"album_name":"Album A","album_id":101}},"base":{{"album_audio_id":5001}},"audio_info":{{"hash":"{}","audio_id":1001,"timelength":210000}}}},
                    {{"songname":"Song B","author_name":"Beta","album_info":{{"album_name":"Album B","album_id":102}},"base":{{"album_audio_id":5002}},"audio_info":{{"hash":"{}","audio_id":1002,"timelength":180000}}}}
                ]}})",
                hash_a, hash_b));
        }
        return test::ok(R"({"status":0,"errcode":404})");
    });

    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.client.session = {{"userid", "42"}, {"token", "tok"}, {"mid", "mid123"}, {"dfid", "df123"}};

    REQUIRE(test::run(loop, provider.follow("3060", true)));
    CHECK(follow_req.starts_with("POST /followservice/v3/follow_singer"));
    CHECK(follow_req.contains(R"("singerid":3060)"));
    CHECK(follow_req.contains(R"("params":")"));
    REQUIRE(test::run(loop, provider.follow("3060", false)));
    CHECK(follow_req.starts_with("POST /followservice/v3/unfollow_singer"));

    auto artists = test::run(loop, provider.followed_artists());
    REQUIRE(artists);
    REQUIRE(artists->size() == 1);
    CHECK(artists->front().id == "3060");
    CHECK(artists->front().title == "Joker Xue");

    auto prof = test::run(loop, provider.profile("42"));
    REQUIRE(prof);
    CHECK(prof->name == "Listener");
    CHECK(prof->follows == 11);
    CHECK(prof->fans == 3);
    CHECK(prof->vip);
    CHECK(prof->days > 0);
    CHECK_FALSE(test::run(loop, provider.profile("999")).has_value());

    auto rank = test::run(loop, provider.ranking("42", true));
    REQUIRE(rank);
    REQUIRE(rank->tracks.size() == 2);
    CHECK(rank->tracks[0].title == "Song A");
    CHECK(rank->plays == std::vector<int>{40, 10});
    CHECK(rank->scores == std::vector<int>{100, 25});

    auto recent = test::run(loop, provider.recent_plays());
    REQUIRE(recent);
    REQUIRE(recent->size() == 1);
    CHECK(recent->front().id == hash_a);

    test::run(loop, [&]() -> Task<int> {
        co_await provider.report_play(std::string(hash_a), "", 60);
        co_return 0;
    }());
    CHECK(upload_req.contains(R"("mxid":5001)"));

    auto cloud = test::run(loop, provider.cloud());
    REQUIRE(cloud);
    REQUIRE(cloud->tracks.size() == 1);
    CHECK(cloud->tracks.front().cloud);
    CHECK(cloud->tracks.front().artist == "Artist");
    CHECK(cloud->tracks.front().title == "Cloud Song");

    auto cloud_stream = test::run(loop, provider.stream(cloud->tracks.front(), Quality::lossless));
    REQUIRE(cloud_stream);
    CHECK(cloud_stream->url == "https://cdn.example/cloud.flac");
    CHECK(cloud_url_req.contains("bucket=musicclound"));

    auto radar = test::run(loop, provider.radar());
    REQUIRE(radar);
    REQUIRE(radar->size() == 1);
    CHECK(radar->front().id == hash_b);
}

TEST_CASE("KuGou isolates source=2 collected albums from user playlists") {
    test::Server server([&](std::string_view req) {
        if (req.contains("/v7/get_all_list")) {
            return test::ok(R"({"status":1,"error_code":0,"data":{"info":[
                {"listid":1,"name":"我喜欢","is_def":2,"count":5},
                {"listid":2,"name":"自建歌单","list_create_userid":42,"source":1,"count":3},
                {"listid":3,"name":"收藏歌单","list_create_userid":99,"list_create_gid":"collection_3_99_1_0","source":1,"count":8},
                {"listid":4,"name":"收藏专辑","list_create_userid":0,"list_create_listid":887766,"source":2,"authors":"陈奕迅","pic":"http://imge.kugou.com/stdmusic/{size}/alb.jpg","count":10}
            ]}})");
        }
        return test::ok(R"({"status":1,"error_code":0,"data":{}})");
    });
    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.client.session = {{"userid", "42"}, {"token", "tok"}, {"mid", "mid123"}, {"dfid", "df123"}};

    auto lists = test::run(loop, provider.user_playlists("42"));
    REQUIRE(lists);
    CHECK(lists->first.id == "account:1");
    REQUIRE(lists->second.size() == 2);
    CHECK(lists->second[0].title == "自建歌单");
    CHECK(lists->second[1].title == "收藏歌单");

    auto albums = test::run(loop, provider.collected_albums());
    REQUIRE(albums);
    REQUIRE(albums->size() == 1);
    CHECK(albums->front().kind == CardKind::album);
    CHECK(albums->front().id == "887766");
    CHECK(albums->front().title == "收藏专辑");
    CHECK(albums->front().subtitle == "陈奕迅");
}

TEST_CASE("KuGou stream rejects invalid privilege qualities, steps down denied tiers, and picks anonymous playable tiers") {
    constexpr std::string_view hash_128 = "11111111111111111111111111111111";
    constexpr std::string_view hash_320 = "22222222222222222222222222222222";
    constexpr std::string_view hash_flac = "33333333333333333333333333333333";
    constexpr std::string_view hash_high = "44444444444444444444444444444444";
    constexpr std::string_view hash_viper = "55555555555555555555555555555555";
    std::vector<std::string> requested_qualities;
    int verify_calls = 0, climax_calls = 0;
    bool include_viper_clear = true;

    test::Server server([&](std::string_view req) {
        const auto line = req.substr(0, req.find("\r\n"));
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("POST /v2/get_res_privilege/lite?")) {
            if (body.contains("ogg_192") || body.contains("ogg_320")) {
                return test::ok(R"({"status":0,"error_code":20010,"message":"param error, invalid quality:ogg_192"})");
            }
            const std::string vc = include_viper_clear ? std::format(R"(,{{"quality":"viper_clear","level":0,"privilege":10,"status":0,"hash":"{}"}})", hash_viper) : "";
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":[{{"album_id":"964332","album_audio_id":"32042828",
                "trans_param":{{"hash_offset":{{"start_ms":0,"end_ms":60000}}}},
                "relate_goods":[
                    {{"quality":"128","level":2,"privilege":0,"status":1,"hash":"{}"}},
                    {{"quality":"320","level":4,"privilege":10,"status":0,"hash":"{}"}},
                    {{"quality":"flac","level":5,"privilege":10,"status":0,"hash":"{}"}},
                    {{"quality":"high","level":6,"privilege":10,"status":0,"hash":"{}"}},
                    {{"quality":"viper_tape","level":0,"privilege":10,"status":0,"hash":"{}"}}{}
                ]}}]}})",
                                        hash_128, hash_320, hash_flac, hash_high, hash_320, vc));
        }
        if (req.starts_with("GET /v1/user_verify?")) {
            ++verify_calls;
            return test::ok(R"({"status":1,"error_code":0,"data":{"auth":"u:auth"}})");
        }
        if (req.starts_with("GET /v1/authorization?")) {
            return test::ok(R"({"status":1,"error_code":0,"data":{"auth":"t:auth","open_time":"1700000000"}})");
        }
        if (req.starts_with("GET /v1/audio_climax/audio?")) {
            ++climax_calls;
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":[{{"hash":"{}","start_time":"30000","end_time":"60000"}}]}})", hash_128));
        }
        if (req.starts_with("GET /tracker/v5/url?") || req.starts_with("GET /v5/url?")) {
            const auto pos = line.find("quality=");
            REQUIRE(pos != std::string_view::npos);
            auto q = line.substr(pos + 8);
            q = q.substr(0, q.find_first_of("& "));
            requested_qualities.emplace_back(q);
            if (q == "viper_clear") {
                return test::ok(R"({"status":2,"priv_status":0})");
            }
            if (q == "high") {
                return test::ok(R"({"status":1,"url":["https://cdn.example/hires.flac"],"bitRate":1411000,"extName":"flac","timeLength":200})");
            }
            if (q == "128") {
                return test::ok(R"({"status":1,"url":["https://cdn.example/std.mp3"],"bitRate":128000,"extName":"mp3","timeLength":200})");
            }
            return test::ok(R"({"status":2,"priv_status":0})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });

    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"userid", "42"}, {"token", "tok"}, {"mid", "mid123"}, {"dfid", "df123"}};

    // Master tries viper_clear first, skips viper_tape aliasing 320, and steps down to playable high without dropping to preview.
    auto master = test::run(loop, provider.stream({.id = std::string(hash_128), .source = Source::kugou}, Quality::master));
    REQUIRE_MESSAGE(master.has_value(), (master ? std::string{} : master.error()));
    CHECK_FALSE(master->trial);
    CHECK(master->level == "hires");
    CHECK(master->url == "https://cdn.example/hires.flac");
    CHECK(master->highlight_from == doctest::Approx(30.0));
    CHECK(requested_qualities == std::vector<std::string>{"viper_clear", "high"});
    CHECK(verify_calls == 1);
    CHECK(climax_calls == 1);

    // Without viper_clear, viper_tape aliasing the 320 hash must not mark Master available.
    include_viper_clear = false;
    auto no_master = test::run(loop, provider.stream({.id = std::string(hash_128), .source = Source::kugou}, Quality::standard));
    REQUIRE_MESSAGE(no_master.has_value(), (no_master ? std::string{} : no_master.error()));
    CHECK((no_master->available_qualities & quality_bit(Quality::master)) == 0);
    CHECK((no_master->available_qualities & quality_bit(Quality::hires)) != 0);
    include_viper_clear = true;

    // Anonymous playback picks the playable free 128 tier directly instead of trying VIP flac and falling back to preview.
    requested_qualities.clear();
    test::run(loop, [&]() -> Task<int> {
        co_await provider.logout();
        co_return 0;
    }());
    provider.session() = {{"mid", "mid123"}, {"dfid", "df123"}};
    auto anon = test::run(loop, provider.stream({.id = std::string(hash_128), .source = Source::kugou}, Quality::lossless));
    REQUIRE_MESSAGE(anon.has_value(), (anon ? std::string{} : anon.error()));
    CHECK_FALSE(anon->trial);
    CHECK(anon->level == "standard");
    CHECK(anon->url == "https://cdn.example/std.mp3");
    CHECK(requested_qualities == std::vector<std::string>{"128"});
}

TEST_CASE("KuGou playlists skip shielded or missing tracks, tolerate library count drift, and load collected playlists by gid") {
    constexpr std::string_view hash_ok = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    constexpr std::string_view hash_dead = "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB";
    constexpr std::string_view hash_col = "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC";
    bool empty_library = true;
    std::string deleted_body;
    int hit_nofilt = 0, hit_all_file_v3 = 0, list_calls = 0, dead_meta_calls = 0;

    test::Server server([&](std::string_view req) {
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("POST /v7/get_all_list?")) {
            ++list_calls;
            if (empty_library) {
                return test::ok(R"({"status":1,"error_code":0,"data":{"total":0,"total_ver":1,"info":null}})");
            }
            if (body.contains(R"("page":2)")) {
                return test::ok(R"({"status":1,"error_code":0,"data":{"total":10,"total_ver":5,"info":[]}})");
            }
            // total=10 overcounts returned rows (4) while a default liked list has list_create_userid=0 and a saved album shares listid=20.
            return test::ok(R"({"status":1,"error_code":0,"data":{"total":10,"total_ver":5,"info":[
                {"listid":1,"name":"我喜欢","type":0,"source":1,"is_def":2,"list_create_userid":0,"count":1},
                {"listid":10,"name":"我的歌单","type":0,"source":1,"list_create_userid":"42","count":5},
                {"listid":20,"name":"收藏专辑","type":1,"source":2,"list_create_userid":0,"list_create_listid":888,"count":1},
                {"listid":20,"name":"别人歌单","type":1,"source":1,"is_collect":1,"list_create_userid":"99","list_create_gid":"collection_3_99_1_0","count":2}
            ]}})");
        }
        if (req.starts_with("POST /v4/get_list_all_file_v3?")) {
            ++hit_all_file_v3;
            if (body.contains(R"("listid":"1")")) {
                return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":1,"list_ver":1,"info":[{{"hash":"{}","fileid":1}}]}}}})", hash_dead));
            }
            // Includes a shielded row with no hash, a retired hash missing from metadata, and a valid track; count=5 > 3 rows.
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":5,"list_ver":3,"info":[
                {{"shield":1,"fileid":100}},
                {{"hash":"{}","fileid":101}},
                {{"hash":"{}","fileid":200}}
            ]}}}})",
                                        hash_dead, hash_ok));
        }
        if (req.starts_with("GET /pubsongs/v2/get_other_list_file_nofilt?")) {
            ++hit_nofilt;
            CHECK(req.contains("global_collection_id=collection_3_99_1_0"));
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":2,"songs":[
                {{"shield":1}},
                {{"hash":"{}","mixsongid":777,"singerinfo":[{{"id":88,"name":"Col Artist"}}]}}
            ]}}}})",
                                        hash_col));
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            if (body.contains(hash_dead) && !body.contains(hash_ok)) {
                ++dead_meta_calls;
            }
            return test::ok(std::format(R"({{"error_code":0,"data":[
                [{{"songname":"Alive","author_name":"Singer","audio_info":{{"hash":"{}","audio_id":"1","timelength":180000}}}}],
                [{{"songname":"Collected","author_name":"Fallback","audio_info":{{"hash":"{}","audio_id":"2","timelength":210000}}}}]
            ]}})",
                                        hash_ok, hash_col));
        }
        if (req.starts_with("POST /v4/delete_songs?")) {
            deleted_body = std::string(body);
            return test::ok(R"({"status":1,"error_code":0,"data":{}})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });

    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"userid", "42"}, {"token", "tok"}, {"mid", "mid123"}, {"dfid", "df123"}};

    // Empty library with info: null loads cleanly.
    auto empty = test::run(loop, provider.user_playlists("42"));
    REQUIRE(empty);
    CHECK(empty->second.empty());

    empty_library = false;
    list_calls = 0;
    auto lists = test::run(loop, provider.user_playlists("42"));
    REQUIRE(lists);
    CHECK(list_calls == 2); // Overcounted total=10 terminates cleanly on empty trailing page 2.
    CHECK(lists->first.id == "account:1");
    CHECK(lists->first.owned);
    REQUIRE(lists->second.size() == 2);
    CHECK(lists->second[0].owned);
    CHECK_FALSE(lists->second[1].owned);

    // Single-hash missing metadata does not send a duplicate lookup request.
    auto liked_tracks = test::run(loop, provider.tracks(lists->first));
    REQUIRE(liked_tracks);
    CHECK(liked_tracks->empty());
    CHECK(dead_meta_calls == 1);

    // Owned playlist skips shielded row and missing metadata hash while keeping fileid paired for deletion.
    auto owned_tracks = test::run(loop, provider.tracks(lists->second[0]));
    REQUIRE_MESSAGE(owned_tracks.has_value(), (owned_tracks ? std::string{} : owned_tracks.error()));
    REQUIRE(owned_tracks->size() == 1);
    CHECK(owned_tracks->front().id == hash_ok);

    REQUIRE(test::run(loop, provider.edit_playlist("account:10", Track{.id = std::string(hash_ok), .source = Source::kugou}, false)));
    CHECK(deleted_body.contains(R"("fileid":200)"));

    // Collected playlist loads via global_collection_id and ignores a source=2 saved album sharing listid=20.
    kugou::Kugou cold_provider(loop, http, server.url());
    cold_provider.session() = {{"userid", "42"}, {"token", "tok"}, {"mid", "mid123"}, {"dfid", "df123"}};
    list_calls = 0;
    hit_all_file_v3 = 0;
    auto col_info = test::run(loop, cold_provider.playlist({.source = Source::kugou, .id = "account:20"}));
    REQUIRE_MESSAGE(col_info.has_value(), (col_info ? std::string{} : col_info.error()));
    CHECK(list_calls == 1);
    CHECK(hit_all_file_v3 == 0);
    CHECK(hit_nofilt == 1);
    CHECK(col_info->title == "别人歌单");
    REQUIRE(col_info->tracks.size() == 1);
    CHECK(col_info->tracks.front().id == hash_col);
    CHECK(col_info->tracks.front().media == "777");
    CHECK(col_info->tracks.front().artist == "Col Artist");
}

TEST_CASE("KuGou Concept Edition uses appid 3116, detects Concept VIP, and falls back to Ogg 128") {
    constexpr std::string_view hash_mp3 = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    constexpr std::string_view hash_ogg = "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB";
    constexpr std::string_view hash_flac = "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC";
    bool saw_qr_3116 = false, saw_dev_3116 = false, saw_union_vip = false;
    std::vector<std::string> tracker_hashes;
    // 1x1 PNG encoded in base64 for QR validation.
    constexpr std::string_view tiny_png = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==";

    test::Server server([&](std::string_view req) {
        const auto line = req.substr(0, req.find("\r\n"));
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("GET /v2/qrcode?")) {
            saw_qr_3116 = line.contains("appid=3116") && line.contains("appid%3D3116%26") && line.contains("dfid=-");
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"qrcode":"qr3116","qrcode_img":"data:image/png;base64,{}"}}}})", tiny_png));
        }
        if (req.starts_with("GET /v2/get_userinfo_qrcode?")) {
            CHECK(line.contains("appid=3116"));
            CHECK(line.contains("qrcode=qr3116"));
            return test::ok(R"({"status":1,"error_code":0,"data":{"status":4,"userid":"42","token":"lite-tok","nickname":"ConceptUser","pic":"https://img/u.jpg"}})");
        }
        if (req.starts_with("POST /risk/v3/r_register_dev?")) {
            saw_dev_3116 = line.contains("appid=3116") && line.contains("clientver=11440");
            return test::ok(R"({"status":1,"error_code":0,"data":{"dfid":"lite-dfid"}})");
        }
        if (req.starts_with("POST /v3/get_my_info?")) {
            CHECK(line.contains("appid=3116"));
            return test::ok(R"({"status":1,"error_code":0,"data":{"nickname":"ConceptUser","pic":"https://img/u.jpg","vip_type":0}})");
        }
        if (req.starts_with("GET /v1/get_union_vip?")) {
            saw_union_vip = line.contains("appid=3116") && line.contains("busi_type=concept");
            return test::ok(R"({"status":1,"error_code":0,"data":{"busi_vip":[{"is_vip":1,"product_type":"vip"}]}})");
        }
        if (req.starts_with("POST /v2/get_res_privilege/lite?")) {
            CHECK(line.contains("appid=3116"));
            CHECK(body.contains(R"("appid":3116)"));
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":[{{"album_id":"10","album_audio_id":"20",
                "trans_param":{{"ogg_128_hash":"{}"}},
                "relate_goods":[
                    {{"quality":"128","level":2,"privilege":10,"status":0,"hash":"{}"}},
                    {{"quality":"flac","level":5,"privilege":10,"status":0,"hash":"{}"}}
                ]}}]}})",
                                        hash_ogg, hash_mp3, hash_flac));
        }
        if (req.starts_with("GET /v1/user_verify?")) {
            CHECK(line.contains("appid=3116"));
            return test::ok(R"({"status":1,"error_code":0,"data":{"auth":"u:lite"}})");
        }
        if (req.starts_with("GET /v1/authorization?")) {
            CHECK(line.contains("appid=3116"));
            return test::ok(R"({"status":1,"error_code":0,"data":{"auth":"t:lite","open_time":"1700000000"}})");
        }
        if (req.starts_with("GET /tracker/v5/url?")) {
            CHECK(line.contains("appid=3116"));
            CHECK(line.contains("pid=411"));
            CHECK(line.contains("page_id=967177915"));
            const auto pos = line.find("hash=");
            REQUIRE(pos != std::string_view::npos);
            auto h = line.substr(pos + 5);
            h = h.substr(0, h.find_first_of("& "));
            tracker_hashes.emplace_back(h);
            if (h == "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb") {
                return test::ok(R"({"status":1,"url":["https://cdn.example/free.ogg"],"bitRate":128000,"extName":"ogg","timeLength":200})");
            }
            return test::ok(R"({"status":2,"priv_status":0})");
        }
        if (req.starts_with("GET /v1/audio_climax/audio?")) {
            return test::ok(R"({"status":1,"error_code":0,"data":[]})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });

    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"mid", "mid123"}, {"dfid", "stale-std-dfid"}};

    auto qr = test::run(loop, provider.qr_start("lite"));
    REQUIRE(qr);
    CHECK(saw_qr_3116);
    CHECK(provider.client.edition() == kugou::Edition::standard); // Not committed until confirmed.

    auto polled = test::run(loop, provider.qr_poll());
    REQUIRE(polled);
    CHECK(polled->state == QrState::confirmed);
    CHECK(provider.client.edition() == kugou::Edition::lite);
    CHECK(provider.client.get("dfid").empty()); // Stale standard dfid cleared on edition switch.

    auto acc = test::run(loop, provider.account());
    REQUIRE_MESSAGE(acc.has_value(), (acc ? std::string{} : acc.error()));
    CHECK(saw_dev_3116);
    CHECK(saw_union_vip);
    CHECK(provider.client.get("dfid") == "lite-dfid");
    CHECK(acc->vip);

    // Tries flac, then MP3 128, and falls back to ogg_128_hash only after MP3 128 is denied.
    auto stream = test::run(loop, provider.stream({.id = std::string(hash_mp3), .source = Source::kugou}, Quality::lossless));
    REQUIRE_MESSAGE(stream.has_value(), (stream ? std::string{} : stream.error()));
    CHECK(tracker_hashes == std::vector<std::string>{"cccccccccccccccccccccccccccccccc", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"});
    CHECK_FALSE(stream->trial);
    CHECK(stream->format == "ogg");
    CHECK(stream->url == "https://cdn.example/free.ogg");

    test::run(loop, [&]() -> Task<int> {
        co_await provider.logout();
        co_return 0;
    }());
    CHECK(provider.client.edition() == kugou::Edition::standard);
    CHECK(provider.client.get("dfid").empty());
    CHECK(provider.client.get("mid") == "mid123");
}

TEST_CASE("KuGou account playlists sort globally by server position across pages, preserve public order, and resolve quality hashes on reorder") {
    constexpr std::string_view hash_old = "11111111111111111111111111111111";
    constexpr std::string_view hash_mid = "22222222222222222222222222222222";
    constexpr std::string_view hash_new = "33333333333333333333333333333333";
    constexpr std::string_view hash_q320 = "44444444444444444444444444444444";
    constexpr std::string_view hash_tie_old = "55555555555555555555555555555555";
    constexpr std::string_view hash_tie_new = "66666666666666666666666666666666";
    constexpr std::string_view hash_missing = "77777777777777777777777777777777";

    std::string heartbeat_body;
    int sort_calls = 0, meta_q320_calls = 0;

    test::Server server([&](std::string_view req) {
        const auto body = req.substr(req.find("\r\n\r\n") + 4);
        if (req.starts_with("POST /v7/get_all_list?")) {
            return test::ok(R"({"status":1,"error_code":0,"data":{"total":2,"total_ver":5,"info":[
                {"listid":7,"name":"我喜欢","type":0,"source":1,"is_def":2,"pic":"","list_create_userid":"42","count":301},
                {"listid":99,"name":"收藏歌单","type":1,"source":1,"is_collect":1,"list_create_userid":"88","list_create_gid":"collection_3_88_1_0","count":2}
            ]}})");
        }
        if (req.starts_with("POST /v4/get_list_all_file_v3?")) {
            auto parsed = kugou::parse_json(body);
            const auto listid = parsed ? json::text(*parsed, "listid") : std::string{};
            const int page = parsed ? json::count(json::field(*parsed, "page")) : 1;
            if (listid == "7") {
                if (page == 1) {
                    std::string rows;
                    rows.reserve(16000);
                    for (int i = 0; i < 300; ++i) {
                        if (i > 0) {
                            rows += ',';
                        }
                        rows += std::format(R"({{"hash":"{}","fileid":{},"sort":{}}})", i == 0 ? hash_old : hash_mid, i + 1, 300 - i);
                    }
                    return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":301,"list_ver":42,"info":[{}]}}}})", rows));
                }
                return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":301,"list_ver":42,"info":[
                    {{"hash":"{}","fileid":301,"sort":0,"mixsongid":9001,"singerinfo":[{{"id":55,"name":"Top Singer"}}]}}
                ]}}}})",
                                            hash_new));
            }
            if (listid == "8") {
                return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":4,"list_ver":9,"info":[
                    {{"hash":"{}","fileid":10}},
                    {{"hash":"{}","fileid":11,"sort":1,"mixsongid":0}},
                    {{"hash":"{}","fileid":12,"sort":0}},
                    {{"hash":"{}","fileid":13,"sort":0}}
                ]}}}})",
                                            hash_missing, hash_mid, hash_tie_old, hash_tie_new));
            }
            if (listid == "10") {
                return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":2,"list_ver":12,"info":[
                    {{"hash":"{}","fileid":401,"sort":1}},
                    {{"hash":"{}","fileid":402,"sort":0}}
                ]}}}})",
                                            hash_q320, hash_old));
            }
            if (listid == "11") {
                return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":1,"list_ver":13,"info":[
                    {{"hash":"{}","id":99,"sort":0}}
                ]}}}})",
                                            hash_q320));
            }
        }
        if (req.starts_with("GET /v2/get_other_list_file?")) {
            return test::ok(std::format(R"({{"status":1,"errcode":0,"data":{{"count":2,"info":[
                {{"hash":"{}","fileid":31,"sort":0}},
                {{"hash":"{}","fileid":30,"sort":1}}
            ]}}}})",
                                        hash_new, hash_old));
        }
        if (req.starts_with("GET /pubsongs/v2/get_other_list_file_nofilt?")) {
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"count":2,"songs":[
                {{"hash":"{}","fileid":31,"sort":0}},
                {{"hash":"{}","fileid":30,"sort":1}}
            ]}}}})",
                                        hash_new, hash_old));
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            if (body.contains(hash_q320)) {
                ++meta_q320_calls;
            }
            return test::ok(std::format(R"({{"error_code":0,"data":[
                [{{"songname":"Old","author_name":"Old Artist","album_info":{{"sizable_cover":"http://img/old.jpg"}},"audio_info":{{"hash":"{}","audio_id":"1","timelength":180000}}}}],
                [{{"songname":"Mid","author_name":"Mid Artist","base":{{"album_audio_id":5555}},"album_info":{{"sizable_cover":"http://img/mid.jpg"}},"audio_info":{{"hash":"{}","audio_id":"2","timelength":180000}}}}],
                [{{"songname":"New","author_name":"Fallback","base":{{"album_audio_id":9001}},"album_info":{{"sizable_cover":"http://img/new.jpg"}},"audio_info":{{"hash":"{}","hash_320":"{}","audio_id":"3","timelength":180000}}}}],
                [{{"songname":"TieOld","author_name":"A","audio_info":{{"hash":"{}","audio_id":"5","timelength":180000}}}}],
                [{{"songname":"TieNew","author_name":"B","audio_info":{{"hash":"{}","audio_id":"6","timelength":180000}}}}],
                [{{"songname":"NoSort","author_name":"C","audio_info":{{"hash":"{}","audio_id":"7","timelength":180000}}}}]
            ]}})",
                                        hash_old, hash_mid, hash_new, hash_q320, hash_tie_old, hash_tie_new, hash_missing));
        }
        if (req.starts_with("POST /recommend?")) {
            heartbeat_body = std::string(body);
            return test::ok(std::format(R"({{"status":1,"error_code":0,"data":{{"song_list":[{{"hash":"{}"}}]}}}})", hash_new));
        }
        if (req.starts_with("POST /v1/modify_song_sort?")) {
            ++sort_calls;
            return test::ok(R"({"status":1,"error_code":0})");
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });

    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"userid", "42"}, {"token", "tok"}, {"mid", "mid123"}, {"dfid", "df123"}};

    // Multi-page account playlist sorts globally across pages, preserves overlays, and falls back to top track cover.
    auto liked = test::run(loop, provider.playlist({.source = Source::kugou, .id = "account:7", .owned = true}));
    REQUIRE_MESSAGE(liked.has_value(), (liked ? std::string{} : liked.error()));
    REQUIRE(liked->tracks.size() == 301);
    CHECK(liked->tracks.front().id == hash_new);
    CHECK(liked->tracks.front().media == "9001");
    CHECK(liked->tracks.front().artist == "Top Singer");
    CHECK(liked->tracks.front().artist_id == "55");
    CHECK(liked->tracks.back().id == hash_old);
    CHECK(liked->cover == "http://img/new.jpg");

    // Heartbeat samples the 30 newest/top liked songs, not the 30 oldest.
    auto hb = test::run(loop, provider.heartbeat(std::string(hash_new), "account:7"));
    REQUIRE(hb);
    auto hb_json = kugou::parse_json(heartbeat_body);
    REQUIRE(hb_json);
    const auto cp = json::array(json::field(*hb_json, "client_playlist"));
    REQUIRE(cp.size() == 30);
    CHECK(json::text(cp.front(), "hash") == "33333333333333333333333333333333");
    CHECK(std::ranges::none_of(cp, [](const json::Value &v) {
        return json::text(v, "hash") == "11111111111111111111111111111111";
    }));

    // Ties on equal `sort` break newest-first by `fileid`, rows missing `sort` sink, and mixsongid=0 preserves metadata media.
    auto tied = test::run(loop, provider.tracks({.source = Source::kugou, .id = "account:8", .owned = true}));
    REQUIRE(tied);
    REQUIRE(tied->size() == 4);
    CHECK((*tied)[0].id == hash_tie_new);
    CHECK((*tied)[1].id == hash_tie_old);
    CHECK((*tied)[2].id == hash_mid);
    CHECK((*tied)[2].media == "5555");
    CHECK((*tied)[3].id == hash_missing);

    // Public and collected playlists already arrive in display order and must not be reversed.
    auto pub = test::run(loop, provider.tracks({.source = Source::kugou, .id = "8888"}));
    REQUIRE(pub);
    REQUIRE(pub->size() == 2);
    CHECK((*pub)[0].id == hash_new);
    CHECK((*pub)[1].id == hash_old);

    auto col = test::run(loop, provider.tracks({.source = Source::kugou, .id = "account:99"}));
    REQUIRE(col);
    REQUIRE(col->size() == 2);
    CHECK((*col)[0].id == hash_new);
    CHECK((*col)[1].id == hash_old);

    // Reorder resolves quality hashes via metadata() and refuses entries lacking fileid before writing.
    REQUIRE(test::run(loop, provider.reorder_playlist("account:10", {{.id = std::string(hash_new)}, {.id = std::string(hash_old)}})));
    CHECK(meta_q320_calls == 1);
    CHECK(sort_calls == 1);

    auto bad_reorder = test::run(loop, provider.reorder_playlist("account:11", {{.id = std::string(hash_new)}}));
    CHECK_FALSE(bad_reorder);
    CHECK(sort_calls == 1);
}

TEST_CASE("KuGou recent plays filter deletion tombstones and sort newest-played first, and type=1 playlists are treated as collected") {
    constexpr std::string_view hash_old = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    constexpr std::string_view hash_new = "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB";
    constexpr std::string_view hash_del = "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC";

    test::Server server([&](std::string_view req) {
        if (req.starts_with("POST /playhistory/v1/get_songs")) {
            return test::ok(std::format(R"({{"status":1,"errcode":0,"data":{{"songs":[
                {{"op":1,"ot":1700000100,"info":{{"hash":"{}"}}}},
                {{"op":0,"ot":1700000300,"info":{{"hash":"{}"}}}},
                {{"op":1,"ot":1700000200,"info":{{"hash":"{}"}}}}
            ]}}}})",
                                        hash_old, hash_del, hash_new));
        }
        if (req.starts_with("POST /v7/get_all_list?")) {
            return test::ok(R"({"status":1,"error_code":0,"data":{"total":2,"total_ver":1,"info":[
                {"listid":1,"name":"我喜欢","type":0,"source":1,"is_def":2,"count":1},
                {"listid":2,"name":"收藏单","type":1,"source":1,"list_create_userid":0,"list_create_gid":"collection_3_99_2_0","count":2}
            ]}})");
        }
        if (req.starts_with("POST /v3/album_audio/audio")) {
            return test::ok(std::format(R"({{"error_code":0,"data":[
                [{{"songname":"Old","author_name":"A","audio_info":{{"hash":"{}","audio_id":"1","timelength":180000}}}}],
                [{{"songname":"New","author_name":"B","audio_info":{{"hash":"{}","audio_id":"2","timelength":180000}}}}],
                [{{"songname":"Deleted","author_name":"C","audio_info":{{"hash":"{}","audio_id":"3","timelength":180000}}}}]
            ]}})",
                                        hash_old, hash_new, hash_del));
        }
        return test::ok(R"({"status":0,"error_code":1})");
    });

    Loop loop;
    net::Http http;
    kugou::Kugou provider(loop, http, server.url());
    provider.session() = {{"userid", "42"}, {"token", "tok"}, {"mid", "mid123"}, {"dfid", "df123"}};

    auto recent = test::run(loop, provider.recent_plays());
    REQUIRE(recent);
    REQUIRE(recent->size() == 2);
    CHECK((*recent)[0].id == hash_new);
    CHECK((*recent)[1].id == hash_old);

    auto lists = test::run(loop, provider.user_playlists("42"));
    REQUIRE(lists);
    REQUIRE(lists->second.size() == 1);
    CHECK_FALSE(lists->second[0].owned);
    CHECK(lists->second[0].collectable);
}
