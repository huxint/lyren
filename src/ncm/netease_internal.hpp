#pragma once
#include <glaze/glaze.hpp>

#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/log.hpp"
#include "ncm/netease.hpp"

namespace lyren::ncm::detail {

    using Str = std::optional<std::string>;
    using Strs = std::optional<std::vector<std::string>>;

    struct NArtist {
        uint64_t id = 0;
        Str name;
    };
    struct NAlbum {
        uint64_t id = 0;
        Str name, picUrl;
    };
    struct NQuality {
        int32_t br = 0;
    };
    struct NPrivilege {
        uint64_t id = 0;
        int st = 0, fee = 0, payed = 0;
        std::optional<bool> cs;
        Str plLevel, playMaxBrLevel, maxBrLevel;
    };
    // Newer endpoints use ar/al/dt, older ones artists/album/duration.
    struct NSong {
        uint64_t id = 0;
        Str name;
        std::optional<std::vector<NArtist>> ar, artists;
        std::optional<NAlbum> al, album;
        uint32_t dt = 0, duration = 0;
        int fee = 0;
        Strs alia, tns, alias, transNames;
        std::optional<NQuality> l, m, h, sq, hr;
        std::optional<NPrivilege> privilege;
    };
    struct NCreator {
        Str nickname;
        uint64_t userId = 0;
    };
    struct NPlaylist {
        uint64_t id = 0;
        Str name, coverImgUrl, picUrl, updateFrequency;
        int32_t trackCount = 0;
        std::optional<NCreator> creator;
        int specialType = 0;
        int privacy = 0;
        std::optional<bool> subscribed;
    };
    struct NAlbumInfo {
        uint64_t id = 0;
        Str name, picUrl;
        std::optional<NArtist> artist;
        std::optional<std::vector<NArtist>> artists;
        int64_t publishTime = 0;
        int32_t size = 0;
    };
    struct NArtistInfo {
        uint64_t id = 0;
        Str name, picUrl, img1v1Url;
        int32_t musicSize = 0, albumSize = 0;
    };

    // A listener as lists, searches and posts describe them.
    struct NUser {
        uint64_t userId = 0;
        Str nickname, avatarUrl, signature;
        std::optional<int32_t> followeds;
        std::optional<bool> followed, mutual;
    };

    struct NTrackId {
        uint64_t id = 0;
    };
    struct PlaylistsReply {
        std::optional<std::vector<NPlaylist>> playlist, result, list, recommend;
        bool more = false;
    };

    constexpr glz::opts lax{.error_on_unknown_keys = false};

    template <class T>
    Result<T> parse(const Reply &r, std::source_location origin = std::source_location::current()) {
        if (!r.error.empty()) {
            return std::unexpected(r.error);
        }
        T v{};
        if (auto e = glz::read<lax>(v, r.body)) {
            log::warn("ncm {} at line {}: {} at byte {} ({} bytes)", origin.function_name(), origin.line(), glz::format_error(e.ec), e.count, r.body.size());
            return std::unexpected("Could not parse server response");
        }
        return v;
    }

    std::string https(std::string url);
    Entitlement entitlement_of(int fee, const std::optional<NPrivilege> &priv);
    void attach_privileges(std::vector<NSong> &songs, const std::vector<NPrivilege> &privs);
    Track track(const NSong &s);
    std::vector<Track> tracks_of(const std::optional<std::vector<NSong>> &songs);
    Card playlist_card(const NPlaylist &p);
    Card listed_playlist(const NPlaylist &p);
    std::vector<Card> playlist_cards(const std::optional<std::vector<NPlaylist>> &items);
    std::string names(const std::optional<std::vector<NArtist>> &artists);
    Card album_card(const NAlbumInfo &a);
    Result<void> done(const Reply &r);
    Person person(const NUser &u);
    Task<Result<std::vector<NSong>>> song_details(Client &client, std::span<const NTrackId> ids);

} // namespace lyren::ncm::detail
