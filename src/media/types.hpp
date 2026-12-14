#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/crypto.hpp"

namespace lyren {

    // Stable persisted identifiers. Append new kinds to keep saved state compatible.
    enum class Source : uint8_t {
        netease,
        qq,
        qishui,
        kugou,
        bodian,
        local,
        subsonic
    };

    // Stable state-file values: list = 0, one = 1, shuffle = 2.
    enum class PlayMode : uint8_t {
        list,
        one,
        shuffle
    };

    struct Platform {
        Source source;
        std::string_view id, name, short_name, scan_hint;
        std::string_view logo; // the service's mark, an icon in assets/icons drawn in the text's colour
    };

    // Built-in online streaming platforms.
    inline constexpr std::array platforms{
        Platform{Source::netease, "netease", "NetEase Music", "NetEase", "Scan with the NetEase Music app", "source-netease"},
        Platform{Source::qq, "qq", "QQ Music", "QQ Music", "Scan with QQ, then confirm QQ Music sign-in", "source-qq"},
        Platform{Source::qishui, "qishui", "Qishui Music", "Qishui", "Connect your Qishui Music session", "source-qishui"},
        Platform{Source::kugou, "kugou", "Kugou Music", "Kugou", "Scan with the Kugou Music app", "source-kugou"},
        Platform{Source::bodian, "bodian", "Bodian Music", "Bodian", "Scan with the Bodian Music app", "source-bodian"},
    };

    // Metadata for every Source kind, including accountless and multi-instance kinds.
    inline constexpr std::array source_kinds{
        platforms[0],
        platforms[1],
        platforms[2],
        platforms[3],
        platforms[4],
        Platform{Source::local, "local", "Local library", "Local", "", "folder"},
        Platform{Source::subsonic, "subsonic", "Subsonic", "Subsonic", "Connect your Subsonic server", "source-subsonic"},
    };

    inline bool valid_source(Source source) {
        return static_cast<size_t>(source) < source_kinds.size();
    }

    inline const Platform &platform(Source source) {
        return source_kinds[valid_source(source) ? static_cast<size_t>(source) : 0];
    }

    // Canonical source identifier: "netease", "local", or "<kind>:<instance>" for multi-instance sources.
    inline std::string source_id(Source source, std::string_view instance = {}) {
        const std::string_view base = platform(source).id;
        return instance.empty() ? std::string(base) : std::format("{}:{}", base, instance);
    }

    struct SourceKey {
        Source source = Source::netease;
        std::string instance; // empty for singleton sources; slug for multi-instance servers

        SourceKey() = default;
        SourceKey(Source s, std::string inst = {})
        : source(s),
          instance(std::move(inst)) {}

        std::string id() const {
            return source_id(source, instance);
        }
        bool operator==(const SourceKey &) const = default;
    };

    std::optional<Source> parse_source(std::string_view id);
    std::optional<SourceKey> parse_source_key(std::string_view id);

    struct ArtistRef {
        std::string id;
        std::string name;
    };

    enum class Entitlement : uint8_t {
        free,
        vip,        // full playback requires platform VIP (preview otherwise)
        paid_album, // separate digital album/single purchase required
        unplayable  // unavailable due to copyright or regional restriction
    };

    struct Track {
        std::string id;           // QQ Music: the numeric song id
        std::string mid, media;   // QQ Music: the song's mid and its audio file's
        std::string title, alias; // alias: translated or alternative title, shown dimmed
        std::string artist;       // all artists, joined with " / "
        std::string album;
        std::string artist_id, album_id; // the first artist; QQ Music: mids
        std::string cover;               // cover_url() sizes it
        uint32_t duration = 0;           // whole seconds; zero when the service supplies no duration
        int type = 0;                    // QQ Music's song type, also used when editing a playlist
        Source source = Source::netease;
        bool cloud = false; // uploaded to the user's cloud drive
        Entitlement entitlement = Entitlement::free;
        std::string instance;           // non-empty for multi-instance sources (e.g. Subsonic servers)
        std::vector<ArtistRef> artists; // full artist list when provided by the service
    };

    // Returns the track's artists (falling back to splitting Track::artist on " / " when Track::artists is empty).
    std::vector<ArtistRef> track_artists(const Track &track);
    // Iterates the track's artists without allocating a vector or strings.
    void for_each_track_artist(const Track &track, std::function_ref<void(std::string_view id, std::string_view name)> fn);
    // Populates Track::artist, Track::artist_id, and (when multi-artist or containing " / ") Track::artists.
    template <class Range, class IdFn, class NameFn>
    void set_track_artists(Track &track, const Range &items, IdFn &&get_id, NameFn &&get_name) {
        const size_t n = std::ranges::size(items);
        if (n == 0) {
            return;
        }
        bool keep_list = n > 1;
        size_t idx = 0;
        for (const auto &item : items) {
            const std::string_view name = get_name(item);
            if (idx == 0) {
                if (n == 1 && name.contains(" / ")) {
                    keep_list = true;
                }
                if (keep_list) {
                    track.artists.reserve(n);
                }
                track.artist_id = std::string(get_id(item));
            }
            if (!name.empty()) {
                if (!track.artist.empty()) {
                    track.artist += " / ";
                }
                track.artist += name;
            }
            if (keep_list) {
                auto id = get_id(item);
                if (!name.empty() || !std::string_view(id).empty()) {
                    track.artists.push_back({std::string(std::move(id)), std::string(name)});
                }
            }
            ++idx;
        }
    }

    inline bool same(const Track &a, const Track &b) {
        return a.source == b.source && a.instance == b.instance && a.id == b.id;
    }

    inline std::string key(Source source, std::string_view id, std::string_view instance = {}) {
        return std::format("{}:{}", source_id(source, instance), id);
    }
    inline std::string key(const Track &t) {
        return key(t.source, t.id, t.instance);
    }
    // Calls fn with key(t) as a string_view, using a stack buffer when it fits.
    template <class F>
    auto with_track_key(const Track &t, F &&fn) {
        const std::string_view base = platform(t.source).id;
        const size_t need = base.size() + (t.instance.empty() ? 0 : 1 + t.instance.size()) + 1 + t.id.size();
        if (need <= 256) {
            std::array<char, 256> buf;
            char *out = std::ranges::copy(base, buf.data()).out;
            if (!t.instance.empty()) {
                *out++ = ':';
                out = std::ranges::copy(t.instance, out).out;
            }
            *out++ = ':';
            out = std::ranges::copy(t.id, out).out;
            return fn(std::string_view(buf.data(), static_cast<size_t>(out - buf.data())));
        }
        const std::string owned = key(t);
        return fn(std::string_view(owned));
    }
    // Compares a stored key(track) string against track without allocating.
    inline bool same_track_key(std::string_view k, const Track &t) {
        const std::string_view base = platform(t.source).id;
        if (!k.starts_with(base)) {
            return false;
        }
        k.remove_prefix(base.size());
        if (!t.instance.empty()) {
            if (!k.starts_with(':') || !k.substr(1).starts_with(t.instance)) {
                return false;
            }
            k.remove_prefix(1 + t.instance.size());
        }
        return k.starts_with(':') && k.substr(1) == t.id;
    }

    // Normalizes cover/picture URLs to HTTPS and collapses interchangeable NetEase CDN shards (p1..p4 -> p1).
    std::string canonical_image_url(std::string url);
    // A cover, avatar or playlist picture at the service's size closest to px.
    std::string cover_url(std::string_view url, int px);
    // A picture whose whole frame matters, such as one attached to a comment, about px on its longer side when the
    // service can scale it.
    std::string picture_url(std::string_view url, int px);
    std::string share_url(const Track &track);

    enum class CardKind : uint8_t {
        playlist,
        album,
        artist,
        user // a listener; opens their profile
    };

    // An album, artist, playlist or listener tile.
    struct Card {
        enum class Count : uint8_t {
            none,
            songs,
            albums,
            fans
        };
        CardKind kind = CardKind::playlist;
        Source source = Source::netease;
        std::string instance; // non-empty for multi-instance sources
        std::string id, title, subtitle, cover;
        std::string thread; // an owned QQ directory's public playlist id, for comments
        int count = 0;      // tracks behind it, if known
        Count count_kind = Count::none;
        bool owned = false;       // a playlist the signed-in user created, so it can be edited
        bool commentable = true;  // private directories may not have a public comment thread
        bool collectable = false; // a public playlist that can be saved to the account
        std::optional<bool> hidden;
    };

    std::string card_subtitle(const Card &card);
    // Counts as "1.2K", "1.2M", "1.2B".
    std::string short_number(int64_t n);
    std::string share_url(const Card &card);

    struct ShareLink {
        enum class Kind : uint8_t {
            song,
            playlist,
            album,
            artist,
            user
        };
        Source source = Source::netease;
        Kind kind = Kind::song;
        std::string id;
    };

    // Reverse-parses share URLs from the five built-in music platforms (also extracts a URL from surrounding share text).
    std::optional<ShareLink> parse_share_url(std::string_view input);

    inline bool same(const Card &a, const Card &b) {
        return a.source == b.source && a.instance == b.instance && a.kind == b.kind && a.id == b.id;
    }
    inline std::string key(const Card &c) {
        return std::format("{}:{}:{}", source_id(c.source, c.instance), c.id, static_cast<int>(c.kind));
    }
    // Calls fn with key(c) as a string_view, using a stack buffer when it fits.
    template <class F>
    auto with_card_key(const Card &c, F &&fn) {
        const std::string_view base = platform(c.source).id;
        const size_t need = base.size() + (c.instance.empty() ? 0 : 1 + c.instance.size()) + 1 + c.id.size() + 4;
        if (need <= 256) {
            std::array<char, 256> buf;
            char *out = std::ranges::copy(base, buf.data()).out;
            if (!c.instance.empty()) {
                *out++ = ':';
                out = std::ranges::copy(c.instance, out).out;
            }
            *out++ = ':';
            out = std::ranges::copy(c.id, out).out;
            *out++ = ':';
            out = std::to_chars(out, buf.data() + buf.size(), std::to_underlying(c.kind)).ptr;
            return fn(std::string_view(buf.data(), static_cast<size_t>(out - buf.data())));
        }
        const std::string owned = key(c);
        return fn(std::string_view(owned));
    }

    enum class SearchKind : uint8_t {
        tracks,
        albums,
        artists,
        playlists,
        users
    };

    // One page of a longer listing: search results, an artist's songs or albums, the playlist square.
    struct Batch {
        std::vector<Track> tracks;
        std::vector<Card> cards;
        int total = 0;        // nonnegative service count; may be an estimate while more pages remain
        int next_offset = -1; // search continuation; -1 ends the results, independent of the visible row count
    };

    struct Category {
        std::string id; // empty for all categories; independent of the displayed name
        std::string name = "All";
    };

    enum class DislikeKind : uint8_t {
        song,
        artist,
        style
    };

    struct Dislike {
        std::string id, name, cover;
        int id_type = 0; // the service's ID type, retained when restoring an item
        Source source = Source::netease;
        DislikeKind kind = DislikeKind::song;
    };

    // Playlist square categories, under their headings.
    struct Categories {
        std::vector<Category> hot;
        std::vector<std::pair<std::string, std::vector<Category>>> groups;
    };

    // The head of an artist's page.
    struct ArtistInfo {
        std::string name, alias, avatar;
        int songs = 0, albums = 0;
        std::optional<bool> followed;
    };

    struct AlbumInfo {
        std::string id; // canonical album id when opened via numeric/share alias
        std::string title, cover;
        std::string artist, artist_id, date, company, about;
        std::string thread; // what its comments are filed under (QQ Music: the numeric id)
        std::optional<bool> collected;
        std::vector<Track> tracks;
    };

    struct PlaylistInfo {
        std::string title, cover, creator, creator_id, about;
        std::vector<std::string> tags;
        int64_t play_count = -1, subscribed_count = -1;
        int count = -1;
        std::optional<bool> collected, commentable, collectable, hidden;
        std::vector<Track> tracks;
    };

    struct SongCredits {
        std::vector<std::pair<std::string, std::string>> entries;
        std::string about;
    };

    inline std::string_view normalize_credit_role(std::string_view role) {
        if (role == "作词" || role == "词") {
            return "Lyricist";
        }
        if (role == "作曲" || role == "曲") {
            return "Composer";
        }
        if (role == "编曲") {
            return "Arranger";
        }
        if (role == "制作人" || role == "监制") {
            return "Producer";
        }
        if (role == "词曲") {
            return "Lyrics & Music";
        }
        if (role == "混音" || role == "混音师") {
            return "Mixing";
        }
        if (role == "母带" || role == "母带后期处理") {
            return "Mastering";
        }
        if (role == "录音" || role == "录音师") {
            return "Recording";
        }
        if (role == "流派") {
            return "Genre";
        }
        if (role == "专辑") {
            return "Album";
        }
        return role;
    }

    struct CloudPage {
        std::vector<Track> tracks;
        uint64_t used_bytes = 0, total_bytes = 0;
    };

    // What a comment thread is about.
    enum class Subject : uint8_t {
        song,
        album,
        playlist,
        post
    };

    struct Comment {
        std::string id;
        std::string user_id;                  // the author's profile, when the service names it
        std::string user, avatar, text, time; // time as the service words it
        std::string reply_user, reply;        // the comment this one answers
        std::string image;                    // an attached picture, or a sticker
        int likes = 0, replies = 0;
        int image_w = 0, image_h = 0; // the picture's size when the service gives it
        bool liked = false;
        bool owned = false; // the signed-in account can delete it
        bool sticker = false;
    };

    struct CommentPage {
        std::vector<Comment> comments;
        int total = 0;
        bool more = false;
        std::string cursor; // where the next page starts
    };

    struct Stream {
        std::string url;
        std::string level;                            // the quality the server granted
        std::string format;                           // container/codec reported by the service (e.g. "flac", "ogg", "mp3")
        int bitrate = 0;                              // kbps, 0 when unknown
        int sample_rate = 0;                          // Hz, 0 when unknown
        int bit_depth = 0;                            // bits per sample, 0 when unknown / lossy
        double trial_start = 0;                       // nonnegative finite song seconds (QQ's RS02 file: always 0)
        double highlight_from = 0, highlight_to = 0;  // the service's chorus window in the song, s; empty when the end is not after the start
        float gain = 0;                               // finite loudness correction, dB
        float peak = 0;                               // nonnegative finite sample peak, 0 when unknown
        std::optional<crypto::Aes128Key> decrypt_key; // CENC AES-128-CTR; absent for clear media
        bool trial = false;                           // only a preview clip is playable
    };

    struct Account {
        std::string id, name, avatar;
        bool vip = false;
    };

    // A listener's page head. Counts are negative when the service does not tell them.
    struct Profile {
        std::string id, name, avatar, background, signature, location;
        int level = -1, follows = -1, fans = -1, posts = -1, playlists = -1;
        int listened = -1; // songs played in all
        int days = -1;     // since the account was made
        bool vip = false;
        bool followed = false;   // the signed-in account follows them
        bool follows_me = false; // they follow the signed-in account
    };

    // Someone in a follow list.
    struct Person {
        std::string id, name, avatar, signature;
        int fans = -1;
        bool followed = false, follows_me = false; // as seen from the signed-in account
    };

    // A listener as a tile: their avatar, name and fans.
    inline Card user_card(const Person &p, Source source = Source::netease) {
        return {.kind = CardKind::user,
                .source = source,
                .id = p.id,
                .title = p.name,
                .subtitle = p.signature,
                .cover = p.avatar,
                .count = std::max(p.fans, 0),
                .count_kind = p.fans >= 0 ? Card::Count::fans : Card::Count::none};
    }

    struct PeoplePage {
        std::vector<Person> people;
        int total = -1;
        bool more = false;
        std::string cursor; // where the next page starts
    };

    struct Picture {
        std::string url;
        int w = 0, h = 0;
    };

    // A post on a listener's timeline: words, pictures and what it shares.
    struct Post {
        std::string id;
        std::string thread; // its comment thread
        Person author;
        std::string text;
        int64_t time = 0; // ms since the epoch
        std::optional<Track> track;
        std::optional<Card> card; // a shared playlist or album
        std::vector<Picture> pictures;
        std::vector<Post> forwarded; // the post this one passes on
        std::string resource;        // what it shares when the app cannot show it, as the service words it
        int likes = 0, comments = 0, forwards = 0;
        bool liked = false, owned = false;
    };

    struct PostPage {
        std::vector<Post> posts;
        bool more = false;
        std::string cursor;
    };

    // The songs someone plays most, with how often.
    struct Ranking {
        std::vector<Track> tracks;
        std::vector<int> plays, scores; // scores 0..100, the top song 100
        bool hidden = false;            // listener keeps their chart private
    };

    enum class QrState : uint8_t {
        waiting,
        scanned,
        confirmed,
        expired
    };

    struct QrStatus {
        QrState state = QrState::waiting;
        std::string nickname, avatar; // once scanned
    };

    struct QrCode {
        std::string text;  // NetEase: encode this URL
        std::string image; // QQ: the PNG returned by the login service
    };

} // namespace lyren
