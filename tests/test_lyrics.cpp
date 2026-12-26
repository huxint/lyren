#include <doctest/doctest.h>

#include "core/encoding.hpp"
#include "media/lyrics.hpp"

using namespace lyren;

TEST_CASE("lrc with credits, repeats and a translation") {
    std::string lrc = "{\"t\":0,\"c\":[{\"tx\":\"作词: \"},{\"tx\":\"周杰伦\"}]}\n"
                      "[ti:晴天]\n"
                      "[00:30.54]故事的小黄花\r\n"
                      "[00:34.165][01:40.5]从出生那年就飘着\n"
                      "[00:37:77]\n"
                      "[00:41]童年的荡秋千\n";
    std::string trans = "[00:30.540]The little yellow flower\n[00:34.165]Has been floating since birth\n";
    auto lines = parse_lyrics(lrc, trans);
    REQUIRE(lines.size() == 5);
    CHECK(lines[0].time == 0);
    CHECK(lines[0].text == "作词: 周杰伦");
    CHECK(lines[1].time == doctest::Approx(30.54));
    CHECK(lines[1].translation == "The little yellow flower");
    CHECK(lines[2].time == doctest::Approx(34.165));
    CHECK(lines[2].translation == "Has been floating since birth");
    CHECK(lines[3].text == "童年的荡秋千");
    CHECK(lines[3].time == doctest::Approx(41));
    CHECK(lines[4].time == doctest::Approx(100.5));
    CHECK(lines[4].translation.empty());

    CHECK(lyric_at(lines, -1) == -1);
    CHECK(lyric_at(lines, 0) == 0);
    CHECK(lyric_at(lines, 34.2) == 2);
    CHECK(lyric_at(lines, 500) == 4);
}

TEST_CASE("yrc word timing with a translation") {
    std::string yrc = "{\"t\":0,\"c\":[{\"tx\":\"作词: \"},{\"tx\":\"Taylor Swift\"}]}\n"
                      "[16240,3600](16240,270,0)We (16510,210,0)were (16720,570,0)young\n"
                      "[11430,2610](11430,450,0)Bad(11880,0,0), (11880,360,0)(oh) \n";
    auto lines = parse_lyrics("[00:16.24]ignored\n", "[00:16.240]我们都还年轻\n", yrc);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].text == "作词: Taylor Swift");
    CHECK(lines[0].words.empty());

    const auto &bad = lines[1];
    CHECK(bad.time == doctest::Approx(11.43));
    CHECK(bad.text == "Bad, (oh)");
    REQUIRE(bad.words.size() == 3);
    CHECK(bad.words[1].duration() == 0);
    CHECK(bad.text.substr(bad.words[1].from, bad.words[1].to - bad.words[1].from) == ", ");
    CHECK(bad.words[2].to == bad.text.size());

    const auto &young = lines[2];
    CHECK(young.text == "We were young");
    CHECK(young.translation == "我们都还年轻");
    REQUIRE(young.words.size() == 3);
    CHECK(young.words[1].time() == doctest::Approx(16.51));
    CHECK(young.words[1].duration() == doctest::Approx(0.21));
    CHECK(young.text.substr(young.words[1].from, young.words[1].to - young.words[1].from) == "were ");
    CHECK(word_at(young, 16.0) == -1);
    CHECK(word_at(young, 16.6) == 1);
    CHECK(word_at(young, 99) == 2);
}

TEST_CASE("QRC offsets keep lines words and translated LRC on the same timeline") {
    const auto lines = parse_qrc(R"qrc(<Lyric_1 LyricContent="[offset:+500]
[10000,2000]First (10000,750)line(10750,1250)
[14000,1000]Next(14000,1000)
"/>)qrc",
                                 "[offset:500]\n[00:10.00]Translated line\n");
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].time == doctest::Approx(9.5));
    CHECK(lines[0].translation == "Translated line");
    REQUIRE(lines[0].words.size() == 2);
    CHECK(lines[0].words[0].time() == doctest::Approx(9.5));
    CHECK(lines[0].words[1].time() == doctest::Approx(10.25));
    CHECK(lines[0].words[1].duration() == doctest::Approx(1.25));
    CHECK(lyric_at(lines, 9.49) == -1);
    CHECK(lyric_at(lines, 9.5) == 0);
    CHECK(word_at(lines[0], 10.24) == 0);
    CHECK(word_at(lines[0], 10.25) == 1);
    {
        const auto lines = parse_qrc("[1000,1000]One(1000,1000)\n[offset:-250]\n");
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].time == doctest::Approx(1.25));
        REQUIRE(lines[0].words.size() == 1);
        CHECK(lines[0].words[0].time() == doctest::Approx(1.25));
        CHECK(lines[0].words[0].duration() == doctest::Approx(1));
    }
    {
        const auto lines = parse_qrc("[offset:750]\n[0,2000]One(0,500) two(500,1500)\n");
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].time == 0);
        REQUIRE(lines[0].words.size() == 2);
        CHECK(lines[0].words[0].time() == 0);
        CHECK(lines[0].words[0].duration() == 0);
        CHECK(lines[0].words[1].time() == 0);
        CHECK(lines[0].words[1].duration() == doctest::Approx(1.25));
    }
}

TEST_CASE("YRC offsets also shift word cues and preserve the match to translated LRC") {
    const auto lines = parse_lyrics("", "[offset:-250]\n[00:01.00]Translated", "[1000,500](1100,400,0)Word\n[offset:-250]");
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].time == doctest::Approx(1.25));
    CHECK(lines[0].translation == "Translated");
    REQUIRE(lines[0].words.size() == 1);
    CHECK(lines[0].words[0].start_ms == 1350);
    CHECK(lines[0].words[0].duration_ms == 400);
}

TEST_CASE("KRC applies the offset after resolving relative word times") {
    const auto lines = parse_krc("[offset:+1200]\n[1000,1000]<100,200,0>One<300,700,0> two");
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].time == 0);
    REQUIRE(lines[0].words.size() == 2);
    CHECK(lines[0].words[0].start_ms == 0);
    CHECK(lines[0].words[0].duration_ms == 100);
    CHECK(lines[0].words[1].start_ms == 100);
    CHECK(lines[0].words[1].duration_ms == 700);
}

TEST_CASE("adjacent lyric lines reserve a translation for its exact timestamp") {
    const auto lines = lyren::parse_lyrics("[00:01.000]first\n[00:01.030]second", "[00:01.030]translation");
    REQUIRE(lines.size() == 2);
    CHECK(lines.front().translation.empty());
    CHECK(lines.back().translation == "translation");
}

TEST_CASE("word-timing upgrades align sparse auxiliary fields without consuming the source or replacing existing translations") {
    auto target = parse_lyrics("[00:01]One\n[00:01.030]Two\n[00:02]Three", "[00:01]Existing");
    const std::vector<LyricLine> source{{.time = 1, .translation = "Different"}, {.time = 1.03, .romanization = "Second"}, {.time = 2, .romanization = "//"}};
    merge_lyric_aux(target, source);
    REQUIRE(target.size() == 3);
    CHECK(target[0].translation == "Existing");
    CHECK(target[0].romanization.empty());
    CHECK(target[1].romanization == "Second");
    CHECK(target[2].romanization.empty());
    CHECK(source[1].romanization == "Second");
}

TEST_CASE("format_lyrics_text and format_lrc preserve text, translations, romanization, and rounded timestamps") {
    const std::vector<LyricLine> lines{
        {.time = 0.0, .text = "Intro"},
        {.time = 59.996, .text = "Bridge line", .translation = "副歌之前", .romanization = "bu ri jji"},
        {.time = 125.4, .text = "Chorus", .translation = "副歌", .romanization = "ko ra su"},
    };
    CHECK(format_lyrics_text(lines, LyricAux::none) == "Intro\nBridge line\nChorus");
    CHECK(format_lyrics_text(lines, LyricAux::translation) == "Intro\nBridge line\n副歌之前\nChorus\n副歌");
    CHECK(format_lyrics_text(lines, LyricAux::romanization) == "Intro\nBridge line\nbu ri jji\nChorus\nko ra su");
    CHECK(format_lyrics_text(lines, LyricAux::both) == "Intro\nBridge line\nbu ri jji\n副歌之前\nChorus\nko ra su\n副歌");

    const std::string lrc = format_lrc(lines, LyricAux::none);
    CHECK(lrc == "[00:00.00]Intro\n[01:00.00]Bridge line\n[02:05.40]Chorus");
    const auto roundtrip = parse_lyrics(lrc);
    REQUIRE(roundtrip.size() == 3);
    CHECK(roundtrip[1].time == doctest::Approx(60.0));
    CHECK(roundtrip[2].text == "Chorus");

    const std::string lrc_trans = format_lrc(lines, LyricAux::translation);
    CHECK(lrc_trans == "[00:00.00]Intro\n[01:00.00]Bridge line\n[01:00.00]副歌之前\n[02:05.40]Chorus\n[02:05.40]副歌");

    const std::string lrc_both = format_lrc(lines, LyricAux::both);
    CHECK(lrc_both == "[00:00.00]Intro\n[01:00.00]Bridge line\n[01:00.00]bu ri jji\n[01:00.00]副歌之前\n[02:05.40]Chorus\n[02:05.40]ko ra su\n[02:05.40]副歌");
}

TEST_CASE("romanization tracks parse across NetEase LRC/YRC, QQ QRC, and Kugou KRC") {
    SUBCASE("NetEase YRC with translation and romanization") {
        const auto lines = parse_lyrics("", "[00:10.00]夜晚的列车\n", "[10000,2000](10000,1000,0)夜(11000,1000,0)行\n", "[00:10.00]ya kou\n");
        REQUIRE(lines.size() == 1);
        CHECK(has_word_timing(lines));
        CHECK(has_translation(lines));
        CHECK(has_romanization(lines));
        CHECK(lines[0].text == "夜行");
        CHECK(lines[0].translation == "夜晚的列车");
        CHECK(lines[0].romanization == "ya kou");
    }

    SUBCASE("QQ QRC with translation and romanization") {
        const auto lines = parse_qrc("[10000,2000]夢(10000,1000)見(11000,1000)\n", "[00:10.00]做梦\n", "[10000,2000]yu(10000,1000) me(11000,1000)\n");
        REQUIRE(lines.size() == 1);
        CHECK(has_word_timing(lines));
        CHECK(has_translation(lines));
        CHECK(has_romanization(lines));
        CHECK(lines[0].translation == "做梦");
        CHECK(lines[0].romanization == "yu me");
    }

    SUBCASE("Kugou KRC parses type 0 romanization and type 1 translation") {
        const std::string json = R"({"content":[{"language":0,"lyricContent":[["yo","ru","ni"]],"type":0},{"language":0,"lyricContent":[["在夜里"]],"type":1}]})";
        const std::string krc = "[language:" + encoding::base64(json) + "]\n[1000,1500]<0,500,0>夜<500,500,0>に<1000,500,0>駆";
        const auto lines = parse_krc(krc);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].text == "夜に駆");
        CHECK(lines[0].translation == "在夜里");
        CHECK(lines[0].romanization == "yo ru ni");
        CHECK(has_romanization(lines));
    }

    SUBCASE("merge_lyric_aux preserves primary translation and romanization when upgrading to word-timed fallback") {
        auto primary = parse_lyrics("[00:10.00]夜行\n", "[00:10.00]夜晚的列车\n", "", "[00:10.00]ya kou\n");
        auto fallback_word = parse_lyrics("", "", "[10000,2000](10000,1000,0)夜(11000,1000,0)行\n");
        REQUIRE(has_word_timing(fallback_word));
        REQUIRE_FALSE(has_translation(fallback_word));
        REQUIRE_FALSE(has_romanization(fallback_word));
        merge_lyric_aux(fallback_word, primary);
        CHECK(has_word_timing(fallback_word));
        CHECK(fallback_word[0].translation == "夜晚的列车");
        CHECK(fallback_word[0].romanization == "ya kou");
    }
}

TEST_CASE("JSON credits and commas do not drop LRC translations, romanizations, or LRC fallback") {
    SUBCASE("LRC translation and romanization with JSON credits and commas stay attached") {
        const auto lines = parse_lyrics("[00:10.00]Hello, world\n[00:15.00]Second line\n", "{\"t\":0,\"c\":[{\"tx\":\"翻译: Alice\"}]}\n[00:10.00]你好, 世界\n[00:15.00]第二行\n",
                                        "", "{\"t\":0,\"c\":[{\"tx\":\"罗马音: Bob\"}]}\n[00:10.00]he lo, wo ru do\n[00:15.00]se kon do\n");
        REQUIRE(lines.size() == 2);
        CHECK(lines[0].translation == "你好, 世界");
        CHECK(lines[0].romanization == "he lo, wo ru do");
        CHECK(lines[1].translation == "第二行");
        CHECK(lines[1].romanization == "se kon do");
    }

    SUBCASE("credit-only YRC falls back to timed LRC") {
        const auto lines = parse_lyrics("[00:10.00]Real lyric line\n", "[00:10.00]真实歌词\n", "{\"t\":0,\"c\":[{\"tx\":\"作词: Alice\"}]}\n");
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].time == doctest::Approx(10.0));
        CHECK(lines[0].text == "Real lyric line");
        CHECK(lines[0].translation == "真实歌词");
    }

    SUBCASE("comma-timed secondary lyrics with leading JSON credits still parse as YRC") {
        const auto lines = parse_lyrics("", "{\"t\":0,\"c\":[{\"tx\":\"翻译: Alice\"}]}\n[10000,2000]你好世界\n", "[10000,2000](10000,1000,0)Hello (11000,1000,0)world\n");
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].text == "Hello world");
        CHECK(lines[0].translation == "你好世界");
    }

    SUBCASE("QRC metadata commas fall back cleanly to plain LRC") {
        const auto lines = parse_qrc("[ti:Song, Part 1]\n[00:10.00]Plain LRC, with comma\n");
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].time == doctest::Approx(10.0));
        CHECK(lines[0].text == "Plain LRC, with comma");
    }
}
