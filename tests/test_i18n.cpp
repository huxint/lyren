#include <doctest/doctest.h>
#include "language_guard.hpp"

#include "core/i18n.hpp"
#include "media/types.hpp"

using namespace lyren;

TEST_CASE("language changes apply immediately without changing source keys") {
    const lyren::test::LanguageGuard language_guard;
    set_language(Language::en);
    CHECK(tr("Play all") == "Play all");
    set_language(Language::zh);
    CHECK(tr("Play all") == "播放全部");
    CHECK(tr("An untranslated service message") == "An untranslated service message");
    set_language(Language::en);
    CHECK(tr("Play all") == "Play all");
}

TEST_CASE("cached card counts follow the selected language") {
    const lyren::test::LanguageGuard language_guard;
    const lyren::Card card{.subtitle = "DJ", .count = 12, .count_kind = lyren::Card::Count::songs};
    set_language(Language::en);
    CHECK(lyren::card_subtitle(card) == "12 songs · DJ");
    set_language(Language::zh);
    CHECK(lyren::card_subtitle(card) == "12 首 · DJ");
}

TEST_CASE("contextual translations disambiguate identical English keys") {
    const lyren::test::LanguageGuard language_guard;
    set_language(Language::en);
    CHECK(tr("Following") == "Following");
    CHECK(tr_ctx("nav", "Following") == "Following");
    set_language(Language::zh);
    CHECK(tr("Following") == "已关注");
    CHECK(tr_ctx("nav", "Following") == "关注");
    CHECK(tr_ctx("missing", "Play all") == "播放全部");
    CHECK(trf("Qishui signing service request failed (HTTP {})", 404) == "汽水签名服务请求失败 (HTTP 404)");
}
