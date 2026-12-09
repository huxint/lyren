#include <doctest/doctest.h>

#include "media/timeline.hpp"

using namespace lyren;

TEST_CASE("opening previews keep their zero origin and clamp seeks to the playable end") {
    const Timeline timeline{300, 60};
    CHECK(timeline.to_file(30) == 30);
    CHECK(timeline.to_song(30) == 30);
    CHECK(timeline.to_file(180) == 60);
    CHECK(timeline.progress(30) == doctest::Approx(0.1));
    const auto [from, to] = timeline.playable_span();
    CHECK(from == 0);
    CHECK(to == doctest::Approx(0.2));
}
