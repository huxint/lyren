#pragma once
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "kugou/json.hpp"
#include "kugou/kugou.hpp"

namespace lyren::kugou::detail {

    using json::array;
    using json::count;
    using json::field;
    using json::first;
    using json::text;
    using json::Value;

    std::string hash_id(std::string value);
    std::string lower_hash(std::string value);
    bool numeric_id(std::string_view value);
    uint64_t parse_uint64(std::string_view value);
    double ms_number(const Value &v);
    Result<std::string_view> account_list_id(std::string_view id);
    void apply_artists(Track &track, const Value &people, std::string_view id_field, std::string_view name_field);
    Entitlement kugou_entitlement(int pay_type, int privilege);
    std::string page_key(std::span<const std::string> hashes);
    Card album_card(const Value &row);
    Card artist_card(const Value &row);
    Card playlist_card(const Value &row);
    Result<void> continue_page(Batch &batch, int offset, int limit, size_t raw_rows);
    std::string row_hash(const Value &row);
    Result<std::vector<std::string>> hashes_in(const Value &rows);
    std::string playlist_row_gid(const Value &row);
    bool playlist_row_owned(const Value &row, std::string_view self_uid);
    void put_bounded(StringHashMap<std::string> &map, std::string_view key, std::string value, size_t limit = 256);
    std::optional<int64_t> row_sort(const Value &row);
    Task<Result<Value>> playlist_page(Client &client, int page, int page_size);
    Task<std::optional<bool>> concept_vip(Client &client);

    // Returning true from visit stops after the requested row. Both reads use the same pagination checks.
    inline Task<Result<bool>> visit_playlists(Client &client, auto visit) {
        co_await ok(co_await client.ensure_account());
        StringHashSet seen;
        size_t received = 0;
        int total = -1, version = 0;
        for (int page = 1; page <= 100; ++page) {
            auto parsed = co_await ok(co_await playlist_page(client, page, 100));
            const auto &data = field(parsed, "data"), &rows = first(data, {"info", "list"});
            const int current_total = count(first(data, {"total", "count"}), -1);
            if (page == 1) {
                total = current_total;
                version = count(field(data, "total_ver"));
            }
            if (total >= 0 && current_total >= 0 && total != current_total) {
                co_return std::unexpected("KuGou Music library changed while loading; refresh it");
            }
            if (rows.is_null() && (total <= 0 || page > 1)) {
                co_return false;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete account library");
            }
            if (rows.empty()) {
                co_return false;
            }
            for (const auto &row : array(rows)) {
                auto id = text(first(row, {"listid", "list_id"}));
                if (id.empty()) {
                    continue;
                }
                if (!seen.insert(std::format("{}:{}:{}", count(field(row, "type")), count(field(row, "source")), id)).second) {
                    co_return std::unexpected("KuGou Music returned an incomplete account library");
                }
                if (visit(row, id, version)) {
                    co_return true;
                }
            }
            received += rows.size();
            if (total >= 0 ? received >= static_cast<size_t>(total) : rows.size() < 100) {
                co_return false;
            }
        }
        co_return false;
    }

    template <class Overlay>
    Overlay row_overlay(const Value &row) {
        auto media = text(row, "mixsongid");
        if (media == "0") {
            media.clear();
        }
        Track artists;
        apply_artists(artists, field(row, "singerinfo"), "id", "name");
        return {std::move(media), std::move(artists.artist), std::move(artists.artist_id), std::move(artists.artists)};
    }

    template <class Overlay>
    void apply_overlays(std::vector<Track> &songs, std::vector<Overlay> &overlays) {
        for (size_t i = 0; i < songs.size(); ++i) {
            if (songs[i].id.empty()) {
                continue;
            }
            if (!overlays[i].media.empty()) {
                songs[i].media = std::move(overlays[i].media);
            }
            if (!overlays[i].artist.empty()) {
                songs[i].artist = std::move(overlays[i].artist);
            }
            if (!overlays[i].artist_id.empty()) {
                songs[i].artist_id = std::move(overlays[i].artist_id);
            }
            if (!overlays[i].artists.empty()) {
                songs[i].artists = std::move(overlays[i].artists);
            }
        }
        std::erase_if(songs, [](const Track &t) {
            return t.id.empty();
        });
    }

} // namespace lyren::kugou::detail
