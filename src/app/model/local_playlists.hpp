#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/env.hpp"
#include "media/types.hpp"

namespace lyren {

    enum class PlaylistFormat : uint8_t {
        auto_detect,
        m3u8,
        json,
        text
    };

    struct ImportEntry {
        std::optional<Track> track;
        std::optional<ShareLink> link;
        std::string local_path;
        std::string title;
        std::string artist;
        int duration = 0;
    };

    struct ParsedImport {
        std::string name;
        std::vector<ImportEntry> entries;
    };

    struct MigrationProgress {
        size_t done = 0, total = 0, matched = 0, skipped = 0;
        bool running = false;
        std::string current;
    };

    // Pure serialization & parsing helpers for local/online playlist export and import.
    std::string export_playlist_m3u8(std::string_view name, std::span<const Track> tracks);
    std::string export_playlist_json(std::string_view name, std::span<const Track> tracks);
    std::string export_playlist_text(std::span<const Track> tracks);
    ParsedImport parse_playlist_import(std::string_view content, PlaylistFormat format = PlaylistFormat::auto_detect, const std::filesystem::path &base_dir = {});

    // Resolves parsed import entries or migrates existing tracks onto a target platform using matcher.
    Task<std::vector<Track>> resolve_import_entries(Env &env, std::vector<ImportEntry> entries, std::optional<SourceKey> preferred_target,
                                                    std::move_only_function<void(const MigrationProgress &)> on_progress = {}, std::move_only_function<bool()> cancelled = {});

    // Cross-platform local mixed playlists persisted in SQLite Store.
    class LocalPlaylists {
    public:
        static constexpr std::string_view card_prefix = "local_pl:";

        explicit LocalPlaylists(Env &env);

        std::move_only_function<void()> on_change;

        static bool is_local_playlist(const Card &c) {
            return c.source == Source::local && c.kind == CardKind::playlist && c.id.starts_with(card_prefix);
        }
        static std::string raw_id(std::string_view id) {
            return id.starts_with(card_prefix) ? std::string(id.substr(card_prefix.size())) : std::string(id);
        }
        static std::string card_id(std::string_view id) {
            return id.starts_with(card_prefix) ? std::string(id) : std::string(card_prefix) + std::string(id);
        }

        const std::vector<Card> &cards() const;
        std::optional<Card> card(std::string_view id) const;
        std::vector<Track> tracks(std::string_view id) const;

        std::string create(std::string_view name, std::span<const Track> initial = {});
        bool rename(std::string_view id, std::string_view name);
        bool remove(std::string_view id);
        int add_tracks(std::string_view id, std::span<const Track> tracks);
        std::vector<Store::RemovedTrack> remove_tracks(std::string_view id, std::span<const Track> tracks);
        bool move_track(std::string_view id, int from, int to);
        bool restore_tracks(std::string_view id, std::span<const Store::RemovedTrack> removed);

    private:
        void refresh_if_needed() const;
        void notify();

        Env &env_;
        mutable uint64_t cached_serial_ = 0;
        mutable std::vector<Card> cards_;
    };

} // namespace lyren
