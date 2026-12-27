#pragma once
#include <glaze/glaze.hpp>

#include <initializer_list>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/i18n.hpp"
#include "core/log.hpp"
#include "qq/qq.hpp"

namespace lyren::qq::detail {

    using Str = std::optional<std::string>;
    template <class T>
    using Vec = std::optional<std::vector<T>>;

    // Each part of a request answers with its own code.
    template <class T>
    struct Part {
        int code = 0;
        std::optional<T> data;
    };
    template <class A>
    struct One {
        std::optional<Part<A>> req_0;
    };
    template <class A, class B>
    struct Two {
        std::optional<Part<A>> req_0;
        std::optional<Part<B>> req_1;
    };
    template <class A, class B, class C>
    struct Three {
        std::optional<Part<A>> req_0;
        std::optional<Part<B>> req_1;
        std::optional<Part<C>> req_2;
    };

    struct QSinger {
        Str mid, name;
    };
    struct QAlbumRef {
        Str mid, pmid, name, title;
    };
    struct QFile {
        Str media_mid;
        uint32_t try_begin = 0, try_end = 0;
        uint64_t size_128mp3 = 0, size_192ogg = 0, size_320mp3 = 0, size_320ogg = 0, size_96aac = 0, size_flac = 0, size_hires = 0;
        Vec<uint64_t> size_new;
    };
    struct QPay {
        int pay_play = 0, pay_album = 0, time_free = 0;
    };
    struct QAction {
        uint64_t bits = 0;
        struct glaze {
            static constexpr auto value = glz::object("switch", &QAction::bits);
        };
    };
    struct QVolume {
        float gain = 0, peak = 0;
    };
    struct QSong {
        uint64_t id = 0;
        Str mid, name, title, subtitle;
        Vec<QSinger> singer;
        std::optional<QAlbumRef> album;
        uint32_t interval = 0;
        int type = 0;
        std::optional<QFile> file;
        std::optional<QPay> pay;
        std::optional<QAction> action;
        std::optional<QVolume> volume;
    };
    // Song lists wrap each song.
    struct QSongInfo {
        std::optional<QSong> songInfo;
    };

    struct QWriteResult {
        int dirId = 0, retCode = 0;
    };
    struct QWrite {
        int retCode = 0;
        std::optional<QWriteResult> result;
    };

    constexpr glz::opts lax{.error_on_unknown_keys = false};

    template <class T>
    Result<T> parse(const Reply &r, std::source_location origin = std::source_location::current()) {
        if (!r.error.empty()) {
            return std::unexpected(r.error);
        }
        T v{};
        if (auto e = glz::read<lax>(v, r.body)) {
            log::warn("qq {} at line {}: {} at byte {} ({} bytes)", origin.function_name(), origin.line(), glz::format_error(e.ec), e.count, r.body.size());
            return std::unexpected("Could not parse QQ Music response");
        }
        return v;
    }

    // Moves a part's data out of the reply, or returns why it has none.
    template <class T>
    Result<T> take_data(std::optional<Part<T>> &p, std::source_location origin = std::source_location::current()) {
        if (!p) {
            return std::unexpected("QQ Music returned no data");
        }
        if (p->code != 0) {
            log::warn("qq {} at line {}: code {}", origin.function_name(), origin.line(), p->code);
        }
        if (p->code == 2001) {
            return std::unexpected("Sign in to QQ Music and try again");
        }
        if (p->code != 0) {
            return std::unexpected(lyren::trf("QQ Music request failed ({})", p->code));
        }
        if (!p->data) {
            return std::unexpected("QQ Music returned no data");
        }
        return std::move(*p->data);
    }

    template <class T>
    Result<T> parse_data(const Reply &reply, std::source_location origin = std::source_location::current()) {
        return parse<One<T>>(reply, origin).and_then([origin](One<T> r) {
            return take_data(r.req_0, origin);
        });
    }

    template <class Fallback>
    std::string nonempty_or(const Str &s, Fallback &&fallback) {
        if (s && !s->empty()) {
            return *s;
        }
        return std::forward<Fallback>(fallback)();
    }

    inline constexpr std::string_view top_prefix = "top:";

    std::string photo(int kind, std::string_view mid);
    std::string_view nonempty(const Str &s);
    std::string first_nonempty(std::initializer_list<std::string_view> values);
    Track track(const QSong &s);
    std::vector<Track> tracks_of(const Vec<QSong> &songs);
    std::vector<Track> tracks_of(const Vec<QSongInfo> &songs);
    Result<QWrite> written(const Reply &reply);
    Card album_card(std::string mid, std::string title, std::string_view date, int count);
    Result<uint64_t> directory_id(std::string_view id);

} // namespace lyren::qq::detail
