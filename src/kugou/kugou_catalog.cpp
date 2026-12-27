#include "kugou/kugou_internal.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <unordered_set>

#include "core/crypto.hpp"
#include "core/i18n.hpp"
#include "core/time.hpp"

namespace lyren::kugou {

    using namespace detail;

    namespace {
        constexpr std::string_view square_url = "http://www2.kugou.kugou.com/yueku/v9/special/getSpecial";
        constexpr std::string_view song_comment_code = "fc4be23b4e972707f36b8a828a93ba8a";
        constexpr std::string_view album_comment_code = "94f1792ced1df89aa68a7939eaf2efca";
        constexpr std::string_view playlist_comment_code = "ca53b96fe5a1d9c22d71c8f522ef7c4f";

        Result<CommentPage> parse_comments(std::string_view body, int page, int page_size, bool replies, std::string_view self_uid = {}) {
            auto parsed = parse_response(body);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            const auto &rows = field(*parsed, "list");
            const int total_count = count(field(*parsed, "count"), -1);
            if (rows.is_null() && (replies || total_count == 0)) {
                return CommentPage{.total = 0, .more = false};
            }
            if (!rows.is_array()) {
                return std::unexpected("KuGou Music returned an incomplete comment list");
            }
            CommentPage result;
            result.comments.reserve(rows.size());
            for (const auto &row : array(rows)) {
                Comment comment;
                const auto raw_id = text(row, "id");
                const auto tid = text(row, "tid");
                comment.id = replies && !tid.empty() && tid != raw_id ? tid + ':' + raw_id : raw_id;
                comment.user_id = text(row, "user_id");
                if (comment.user_id == "0") {
                    comment.user_id.clear();
                }
                comment.user = text(row, "user_name");
                comment.avatar = text(row, "user_pic");
                comment.text = text(row, "content");
                comment.time = text(row, "addtime");
                comment.reply = text(row, "pcontent");
                comment.reply_user = text(row, "puser");
                const auto &like_obj = field(row, "like");
                comment.likes = count(field(like_obj, "likenum"));
                comment.liked = count(field(like_obj, "islike")) != 0;
                comment.replies = count(field(row, "reply_num"));
                comment.owned = !self_uid.empty() && comment.user_id == self_uid;
                if (auto images = array(field(row, "images")); !images.empty()) {
                    comment.image = text(images.front(), "url");
                }
                for (const auto &mention : array(field(row, "atlist"))) {
                    const auto tag = "[at=" + text(mention, "id") + ']';
                    const auto name = '@' + text(mention, "name");
                    for (size_t at = 0; (at = comment.text.find(tag, at)) != std::string::npos; at += name.size()) {
                        comment.text.replace(at, tag.size(), name);
                    }
                }
                if (raw_id.empty()) {
                    return std::unexpected("KuGou Music returned an incomplete comment");
                }
                result.comments.push_back(std::move(comment));
            }
            result.total = replies ? (page - 1) * page_size + static_cast<int>(result.comments.size()) : count(field(*parsed, "count"));
            result.more = replies ? result.comments.size() == static_cast<size_t>(page_size) : page * page_size < result.total;
            return result;
        }
    } // namespace

    Task<Result<Batch>> Kugou::song_page(std::string url, Params query, int offset, int limit, std::string album_id) {
        query["page"] = std::to_string(offset / limit + 1);
        query["pagesize"] = std::to_string(limit);
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(std::move(url), std::move(query))))));
        const auto &data = response_data(parsed);
        const auto &rows = field(data, "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete song list");
        }
        std::vector<std::string> hashes;
        std::vector<const Value *> kept_rows;
        hashes.reserve(rows.size());
        kept_rows.reserve(rows.size());
        for (const auto &row : array(rows)) {
            if (auto h = row_hash(row); !h.empty()) {
                hashes.push_back(std::move(h));
                kept_rows.push_back(&row);
            }
        }
        Batch batch;
        batch.total = count(field(data, "total"));
        co_await ok(continue_page(batch, offset, limit, rows.size()));
        batch.tracks = co_await ok(co_await metadata(hashes, 0, true));
        for (size_t i = 0; i < batch.tracks.size(); ++i) {
            auto &track = batch.tracks[i];
            if (track.id.empty()) {
                continue;
            }
            const auto &row = *kept_rows[i];
            track.media = text(row, "album_audio_id");
            if (!album_id.empty()) {
                track.album_id = album_id;
            }
            apply_artists(track, field(row, "authors"), "author_id", "author_name");
        }
        std::erase_if(batch.tracks, [](const Track &t) {
            return t.id.empty();
        });
        co_return batch;
    }

    Task<Result<Kugou::PlaylistSnapshot>> Kugou::account_playlist_snapshot(std::string_view listid, bool with_overlays) {
        co_await ok(co_await client.ensure_account());
        PlaylistSnapshot snapshot;
        std::unordered_set<std::string> seen_pages;
        int received = 0, total = -1;
        size_t next_index = 0;
        for (int page = 1; page <= 100; ++page) {
            auto query = client.common();
            query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
            Value body{{"listid", std::string(listid)},
                       {"userid", client.get("userid")},
                       {"token", client.get("token")},
                       {"type", 0},
                       {"page", page},
                       {"pagesize", 300},
                       {"area_code", 1},
                       {"allplatform", 1},
                       {"show_cover", 1}};
            auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/v4/get_list_all_file_v3", query, json::write(body),
                                                                                              client.sign_salt(), client.headers(query, "cloudlist.service.kugou.com")))),
                                                     true));
            const auto &data = field(parsed, "data");
            const auto &rows = first(data, {"info", "list"});
            const int current_total = count(first(data, {"count", "total"}), -1);
            if (page == 1) {
                total = current_total;
                snapshot.list_ver = count(first(data, {"list_ver", "ver"}));
            }
            if (total >= 0 && current_total >= 0 && total != current_total) {
                co_return std::unexpected("KuGou Music playlist changed while loading; refresh it");
            }
            if (rows.is_null() && (total <= 0 || page > 1)) {
                break;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete playlist");
            }
            if (rows.empty()) {
                break;
            }
            std::vector<std::string> page_hashes;
            std::vector<PlaylistEntry> page_entries;
            page_hashes.reserve(rows.size());
            page_entries.reserve(rows.size());
            for (const auto &row : array(rows)) {
                auto h = row_hash(row);
                if (h.empty()) {
                    continue;
                }
                page_hashes.push_back(h);
                page_entries.push_back({.hash = std::move(h),
                                        .fileid = parse_uint64(text(first(row, {"fileid", "file_id"}))),
                                        .sort = row_sort(row),
                                        .index = next_index++,
                                        .overlay = with_overlays ? row_overlay<TrackOverlay>(row) : TrackOverlay{}});
            }
            if (!page_hashes.empty() && !seen_pages.insert(page_key(page_hashes)).second) {
                co_return std::unexpected("KuGou Music playlist changed while loading; refresh it");
            }
            snapshot.entries.insert(snapshot.entries.end(), std::make_move_iterator(page_entries.begin()), std::make_move_iterator(page_entries.end()));
            received += static_cast<int>(rows.size());
            if ((total >= 0 && received >= total) || rows.size() < 300) {
                break;
            }
        }
        // /v4/get_list_all_file_v3 returns pages in oldest-added (fileid) order while `sort` holds
        // each row's 0-based global display position (0 = top). Sort globally across pages; rows
        // missing `sort` sink after positioned rows, and ties break newest-first.
        std::ranges::sort(snapshot.entries, [](const PlaylistEntry &a, const PlaylistEntry &b) {
            if (a.sort.has_value() != b.sort.has_value()) {
                return a.sort.has_value();
            }
            if (a.sort && *a.sort != *b.sort) {
                return *a.sort < *b.sort;
            }
            if (a.fileid != b.fileid) {
                return a.fileid > b.fileid;
            }
            return a.index > b.index;
        });
        co_return snapshot;
    }

    Task<Result<std::vector<Kugou::PlaylistEntry>>> Kugou::account_playlist_entries(std::string_view listid) {
        co_return (co_await account_playlist_snapshot(listid)).transform([](PlaylistSnapshot snapshot) {
            return std::move(snapshot.entries);
        });
    }

    Task<Result<std::vector<Track>>> Kugou::collection_tracks(std::string_view gid) {
        if (logged_in()) {
            co_await ok(co_await client.ensure_device());
        } else {
            client.ensure_mid();
        }
        std::vector<std::string> hashes;
        std::vector<TrackOverlay> overlays;
        std::unordered_set<std::string> seen_pages;
        int received = 0, total = -1;
        for (int page = 0; page < 100; ++page) {
            auto query = client.common();
            if (logged_in()) {
                query.insert({{"userid", client.get("userid")}, {"token", client.get("token")}});
            }
            query.insert({{"area_code", "1"},
                          {"begin_idx", std::to_string(page * 100)},
                          {"plat", "1"},
                          {"type", "1"},
                          {"mode", "1"},
                          {"personal_switch", "1"},
                          {"pagesize", "100"},
                          {"global_collection_id", std::string(gid)}});
            auto parsed = co_await ok(parse_response(co_await ok(
                co_await client.send(request("https://gateway.kugou.com/pubsongs/v2/get_other_list_file_nofilt", query, {}, client.sign_salt(), client.headers(query))))));
            const auto &data = response_data(parsed);
            const auto &rows = first(data, {"songs", "info"});
            int current_total = count(first(data, {"count", "total"}), -1);
            if (current_total < 0) {
                current_total = count(field(field(data, "list_info"), "count"), -1);
            }
            if (page == 0) {
                total = current_total;
            }
            if (rows.is_null() && (total <= 0 || page > 0)) {
                break;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete playlist");
            }
            if (rows.empty()) {
                break;
            }
            std::vector<std::string> page_hashes;
            page_hashes.reserve(rows.size());
            overlays.reserve(hashes.size() + rows.size());
            for (const auto &row : array(rows)) {
                auto h = row_hash(row);
                if (h.empty()) {
                    continue;
                }
                page_hashes.push_back(h);
                hashes.push_back(std::move(h));
                overlays.push_back(row_overlay<TrackOverlay>(row));
            }
            if (!page_hashes.empty() && !seen_pages.insert(page_key(page_hashes)).second) {
                break;
            }
            received += static_cast<int>(rows.size());
            if ((total >= 0 && received >= total) || rows.size() < 100) {
                break;
            }
        }
        auto songs = co_await ok(co_await metadata(hashes, 0, true));
        apply_overlays(songs, overlays);
        co_return songs;
    }

    Task<Result<std::string>> Kugou::resolve_album_id(std::string_view id) {
        if (id.starts_with("info:")) {
            const std::string_view slug = id.substr(5);
            if (slug.empty() || !std::ranges::all_of(slug, [](unsigned char c) {
                    return std::isalnum(c) || c == '_' || c == '-';
                })) {
                co_return std::unexpected("Invalid KuGou Music album link");
            }
            auto html = co_await ok(co_await client.send(
                request(std::format("https://m.kugou.com/album/info/{}/", slug), {}, {}, {}, {"User-Agent: Mozilla/5.0 (iPhone; CPU iPhone OS 15_0 like Mac OS X)"})));
            constexpr std::string_view marker = "list_id";
            for (size_t pos = html.find(marker); pos != html.npos; pos = html.find(marker, pos + marker.size())) {
                auto value = trim(std::string_view(html).substr(pos + marker.size()));
                if (!value.starts_with('=')) {
                    continue;
                }
                value = trim(value.substr(1));
                if (value.starts_with('"') || value.starts_with('\'')) {
                    value.remove_prefix(1);
                }
                const auto digits = value.substr(0, value.find_first_not_of("0123456789"));
                if (!digits.empty()) {
                    co_return std::string(digits);
                }
            }
            co_return std::unexpected("KuGou Music returned no album ID for this link");
        }
        if (!numeric_id(id)) {
            co_return std::unexpected("Invalid KuGou Music album ID");
        }
        co_return std::string(id);
    }

    Task<Result<std::vector<Track>>> Kugou::tracks(Card card) {
        if (card.kind == CardKind::artist) {
            auto songs = co_await ok(co_await artist_songs(card.id, 0));
            co_return std::move(songs.tracks);
        }
        if (card.kind == CardKind::album || card.id.starts_with("top:")) {
            const bool is_album = card.kind == CardKind::album;
            std::string album_id;
            std::string url = is_album ? "http://mobiles.kugou.com/api/v3/album/song" : "http://mobilecdnbj.kugou.com/api/v3/rank/song";
            Params query{{"version", "9108"}, {"plat", "0"}, {"area_code", is_album ? "0" : "1"}, {"with_res_tag", "0"}};
            if (is_album) {
                album_id = co_await ok(co_await resolve_album_id(card.id));
                query["albumid"] = album_id;
            } else {
                query.insert({{"rankid", card.id.substr(4)}, {"ranktype", "1"}, {"show_portrait_mv", "1"}});
            }
            std::vector<Track> result;
            int offset = 0, page_n = 0;
            do {
                auto page = co_await ok(co_await song_page(url, query, offset, 100, album_id));
                result.insert(result.end(), std::make_move_iterator(page.tracks.begin()), std::make_move_iterator(page.tracks.end()));
                offset = page.next_offset;
            } while (offset >= 0 && ++page_n < 100);
            co_return result;
        }
        if (card.id.starts_with("account:")) {
            const auto listid = co_await ok(account_list_id(card.id));
            if (!card.owned && card.id != liked_list_id_) {
                if (auto it = collected_gids_.find(card.id); it != collected_gids_.end()) {
                    co_return co_await collection_tracks(it->second);
                }
            }
            auto snapshot = co_await account_playlist_snapshot(listid, true);
            if ((!snapshot || snapshot->entries.empty()) && !card.owned && card.id != liked_list_id_) {
                std::string collected_gid;
                (void)co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int) {
                    if (count(field(row, "source")) == 2 || row_id != listid) {
                        return false;
                    }
                    if (!playlist_row_owned(row, client.get("userid"))) {
                        collected_gid = playlist_row_gid(row);
                    }
                    return true;
                });
                if (!collected_gid.empty()) {
                    put_bounded(collected_gids_, card.id, collected_gid);
                    co_return co_await collection_tracks(collected_gid);
                }
            }
            auto resolved = co_await ok(std::move(snapshot));
            std::vector<std::string> hashes;
            std::vector<TrackOverlay> overlays;
            hashes.reserve(resolved.entries.size());
            overlays.reserve(resolved.entries.size());
            for (auto &entry : resolved.entries) {
                hashes.push_back(std::move(entry.hash));
                overlays.push_back(std::move(entry.overlay));
            }
            auto songs = co_await ok(co_await metadata(hashes, 0, true));
            apply_overlays(songs, overlays);
            co_return songs;
        }
        if (!numeric_id(card.id)) {
            co_return std::unexpected("Invalid KuGou Music playlist ID");
        }
        std::vector<std::string> hashes;
        std::vector<TrackOverlay> overlays;
        std::unordered_set<std::string> seen_pages;
        int received = 0, total = -1;
        for (int page = 1; page <= 100; ++page) {
            Params query{{"srcappid", "2919"},   {"clientver", "20000"},         {"appid", "1058"},   {"type", "0"},
                         {"module", "playlist"}, {"page", std::to_string(page)}, {"pagesize", "100"}, {"specialid", card.id}};
            auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(
                "https://pubsongscdn.kugou.com/v2/get_other_list_file", std::move(query), {}, login_salt,
                {"Referer: https://m3ws.kugou.com/share/index.php", "dfid: -",
                 "User-Agent: Mozilla/5.0 (iPhone; CPU iPhone OS 11_0 like Mac OS X) AppleWebKit/604.1.38 (KHTML, like Gecko) Version/11.0 Mobile/15A372 Safari/604.1"})))));
            const auto &data = response_data(parsed), &rows = field(data, "info");
            const int current_total = count(field(data, "count"), -1);
            if (page == 1) {
                total = current_total;
            }
            if (total >= 0 && current_total >= 0 && total != current_total) {
                co_return std::unexpected("KuGou Music returned inconsistent playlist pagination");
            }
            if (rows.is_null() && (total <= 0 || page > 1)) {
                break;
            }
            if (!rows.is_array()) {
                co_return std::unexpected("KuGou Music returned an incomplete public playlist");
            }
            if (rows.empty()) {
                break;
            }
            std::vector<std::string> batch;
            batch.reserve(rows.size());
            overlays.reserve(hashes.size() + rows.size());
            for (const auto &row : array(rows)) {
                auto h = row_hash(row);
                if (h.empty()) {
                    continue;
                }
                batch.push_back(h);
                hashes.push_back(std::move(h));
                overlays.push_back(row_overlay<TrackOverlay>(row));
            }
            if (!batch.empty() && !seen_pages.insert(page_key(batch)).second) {
                co_return std::unexpected("KuGou Music returned inconsistent playlist pagination");
            }
            received += static_cast<int>(rows.size());
            if ((total >= 0 && received >= total) || rows.size() < 100) {
                break;
            }
        }
        auto songs = co_await ok(co_await metadata(hashes, 0, true));
        apply_overlays(songs, overlays);
        co_return songs;
    }

    Task<Result<std::vector<Card>>> Kugou::recommended_playlists() {
        auto page = co_await ok(co_await square({}, 0));
        co_return std::move(page.cards);
    }

    Task<Result<std::vector<Card>>> Kugou::toplists() {
        Params query{{"version", "9108"}, {"plat", "0"}, {"showtype", "2"}, {"parentid", "0"}, {"apiver", "6"}, {"area_code", "1"}, {"withsong", "1"}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v5/rank/list", std::move(query))))));
        const auto &rows = field(response_data(parsed), "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete chart list");
        }
        std::vector<Card> cards;
        for (const auto &row : array(rows)) {
            if (count(field(row, "isvol")) != 1) {
                continue;
            }
            auto id = text(row, "rankid");
            if (id.empty()) {
                co_return std::unexpected("KuGou Music returned an incomplete chart list");
            }
            cards.push_back({.source = Source::kugou,
                             .id = "top:" + id,
                             .title = text(row, "rankname"),
                             .subtitle = text(row, "update_frequency"),
                             .cover = text(first(row, {"imgurl", "img_cover"})),
                             .commentable = false});
        }
        co_return cards;
    }

    Task<Result<Categories>> Kugou::categories() {
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(std::string(square_url), {{"is_smarty", "1"}})))));
        const auto &data = field(parsed, "data");
        Categories result;
        const auto &hot = field(data, "hotTag");
        if (count(field(hot, "status")) == 1) {
            if (const auto *tags = field(hot, "data").get_if<Value::object_t>()) {
                for (const auto &[key, tag] : *tags) {
                    result.hot.push_back({text(tag, "special_id"), text(tag, "special_name")});
                }
            }
        }
        const auto *groups = field(data, "tagids").get_if<Value::object_t>();
        if (!groups) {
            co_return std::unexpected("KuGou Music returned incomplete playlist categories");
        }
        for (const auto &[name, group] : *groups) {
            std::vector<Category> tags;
            for (const auto &tag : array(field(group, "data"))) {
                tags.push_back({text(tag, "id"), text(tag, "name")});
            }
            result.groups.emplace_back(name, std::move(tags));
        }
        co_return result;
    }

    Task<Result<Batch>> Kugou::square(std::string category, int offset, bool) {
        if (offset == 0 || square_page_size_ <= 0 || square_category_ != category) {
            Params query{{"is_smarty", "1"}};
            if (!category.empty()) {
                query.insert({{"cdn", "cdn"}, {"t", "5"}, {"c", category}});
            }
            auto parsed_info = co_await ok(parse_response(co_await ok(co_await client.send(request(std::string(square_url), std::move(query))))));
            const auto &params = field(field(parsed_info, "data"), "params");
            const auto page_size = count(field(params, "pagesize"));
            if (!page_size) {
                co_return std::unexpected("KuGou Music returned invalid playlist pagination");
            }
            square_category_ = category;
            square_page_size_ = page_size;
            square_total_ = count(field(params, "total"));
        }
        const int page_size = square_page_size_;
        const int total = square_total_;
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(
            request(std::string(square_url), {{"is_ajax", "1"}, {"cdn", "cdn"}, {"t", "5"}, {"c", category}, {"p", std::to_string(offset / page_size + 1)}})))));
        const auto &rows = field(parsed, "special_db");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete playlist page");
        }
        Batch result;
        result.total = total;
        for (const auto &row : array(rows)) {
            auto card = playlist_card(row);
            if (card.id.empty() || card.title.empty()) {
                co_return std::unexpected("KuGou Music returned incomplete playlist details");
            }
            result.cards.push_back(std::move(card));
        }
        co_await ok(continue_page(result, offset, page_size, rows.size()));
        co_return result;
    }

    Task<Result<std::vector<Track>>> Kugou::new_songs(std::string area) {
        auto page =
            co_await ok(co_await song_page("http://mobilecdnbj.kugou.com/api/v3/rank/newsong",
                                           {{"version", "9108"}, {"plat", "0"}, {"with_cover", "1"}, {"type", area.empty() ? "1" : std::move(area)}, {"area_code", "1"}}, 0, 30));
        co_return std::move(page.tracks);
    }

    Task<Result<Batch>> Kugou::new_albums(std::string area, int offset) {
        constexpr int limit = 20;
        auto parsed =
            co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/album/list", {{"version", "9108"},
                                                                                                                                   {"plat", "0"},
                                                                                                                                   {"type", area.empty() ? "1" : std::move(area)},
                                                                                                                                   {"page", std::to_string(offset / limit + 1)},
                                                                                                                                   {"pagesize", std::to_string(limit)}})))));
        const auto &data = response_data(parsed), &rows = field(data, "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete album list");
        }
        Batch result;
        result.total = count(field(data, "total"));
        result.cards.reserve(rows.size());
        for (const auto &row : array(rows)) {
            result.cards.push_back(album_card(row));
        }
        co_await ok(continue_page(result, offset, limit, rows.size()));
        co_return result;
    }

    Task<Result<AlbumInfo>> Kugou::album(std::string id) {
        const std::string album_id = co_await ok(co_await resolve_album_id(id));
        auto songs = co_await ok(co_await tracks({.kind = CardKind::album, .source = Source::kugou, .id = album_id}));
        AlbumInfo result;
        result.id = album_id;
        if (auto reply = co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/album/info", {{"albumid", album_id}}))) {
            if (auto parsed = parse_response(*reply)) {
                const auto &data = response_data(*parsed);
                result.title = text(data, "albumname");
                result.cover = text(first(data, {"imgurl", "sizable_cover"}));
                result.artist = text(data, "singername");
                result.artist_id = text(data, "singerid");
                auto published = text(data, "publishtime");
                if (published.size() >= 10) {
                    published.resize(10);
                }
                result.date = std::move(published);
                result.company = text(first(data, {"publishcompany", "company"}));
                result.about = std::string(trim(text(data, "intro")));
            }
        }
        if (result.title.empty() && !songs.empty()) {
            result.title = songs.front().album;
        }
        if (result.cover.empty() && !songs.empty()) {
            result.cover = songs.front().cover;
        }
        if (result.artist.empty() && !songs.empty()) {
            result.artist = songs.front().artist;
            result.artist_id = songs.front().artist_id;
        }
        result.thread = album_id;
        result.tracks = std::move(songs);
        co_return result;
    }

    Task<Result<ArtistInfo>> Kugou::artist(std::string id) {
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobiles.kugou.com/api/v5/singer/info", {{"singerid", std::move(id)}})))));
        const auto &data = response_data(parsed);
        auto name = text(data, "singername");
        if (name.empty()) {
            co_return std::unexpected("KuGou Music returned incomplete artist details");
        }
        const auto alias = text(data, "alias");
        co_return ArtistInfo{.name = std::move(name),
                             .alias = std::string(trim(alias)),
                             .avatar = text(data, "imgurl"),
                             .songs = count(field(data, "songcount")),
                             .albums = count(field(data, "albumcount"))};
    }

    Task<Result<Batch>> Kugou::artist_songs(std::string id, int offset, bool newest) {
        auto page = co_await ok(co_await song_page("http://mobiles.kugou.com/api/v5/singer/song", {{"singerid", id}, {"sorttype", newest ? "1" : "2"}}, offset, 100));
        for (auto &track : page.tracks) {
            track.artist_id = id;
        }
        co_return page;
    }

    Task<Result<Batch>> Kugou::artist_albums(std::string id, int offset) {
        constexpr int limit = 30;
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request(
            "http://mobiles.kugou.com/api/v5/singer/album", {{"singerid", std::move(id)}, {"page", std::to_string(offset / limit + 1)}, {"pagesize", std::to_string(limit)}})))));
        const auto &data = response_data(parsed), &rows = field(data, "info");
        if (!rows.is_array()) {
            co_return std::unexpected("KuGou Music returned an incomplete album list");
        }
        Batch result;
        result.total = count(field(data, "total"));
        for (const auto &row : array(rows)) {
            result.cards.push_back(album_card(row));
        }
        co_await ok(continue_page(result, offset, limit, rows.size()));
        co_return result;
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Kugou::artist_intro(std::string id) {
        if (!numeric_id(id)) {
            co_return std::unexpected("Invalid KuGou Music artist ID");
        }
        client.ensure_mid();
        auto query = client.common();
        auto hdrs = client.headers(query, "openapi.kugou.com");
        hdrs.emplace_back("kg-tid: 36");
        if (auto reply =
                co_await client.send(request("https://gateway.kugou.com/kmr/v3/author", query, json::write(Value{{"author_id", id}}), client.sign_salt(), std::move(hdrs)))) {
            if (auto parsed = parse_response(*reply)) {
                const auto &data = response_data(*parsed);
                std::vector<std::pair<std::string, std::string>> out;
                for (const auto &sec : array(field(data, "long_intro"))) {
                    if (auto content = trimmed(text(sec, "content")); !content.empty()) {
                        out.emplace_back(trimmed(text(sec, "title")), std::move(content));
                    }
                }
                if (!out.empty()) {
                    co_return out;
                }
                if (auto raw = trimmed(text(data, "intro")); !raw.empty()) {
                    co_return std::vector<std::pair<std::string, std::string>>{{"", std::move(raw)}};
                }
            }
        }
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobiles.kugou.com/api/v5/singer/info", {{"singerid", std::move(id)}})))));
        co_return std::vector<std::pair<std::string, std::string>>{{"", trimmed(text(first(response_data(parsed), {"profile", "intro"})))}};
    }

    Task<Result<std::string>> Kugou::resolve_song_mixsongid(std::string hash) {
        hash = hash_id(std::move(hash));
        if (hash.empty()) {
            co_return std::unexpected("Invalid KuGou Music song hash");
        }
        auto track = co_await ok(co_await song_detail(hash));
        if (parse_uint64(track.media)) {
            co_return std::move(track.media);
        }
        client.ensure_mid();
        const auto &prof = client.profile();
        auto query = client.common();
        Value body{{"appid", prof.appid_num},
                   {"area_code", "1"},
                   {"behavior", "play"},
                   {"clientver", prof.clientver_num},
                   {"need_hash_offset", 1},
                   {"relate", 1},
                   {"support_verify", 1},
                   {"resource", Value::array_t{Value{{"type", "audio"}, {"page_id", 0}, {"hash", lower_hash(hash)}, {"album_id", parse_uint64(track.album_id)}}}},
                   {"qualities", Value::array_t{"128", "320", "flac", "high"}}};
        auto parsed = co_await ok(parse_response(co_await ok(co_await client.send(
            request("https://gateway.kugou.com/v2/get_res_privilege/lite", query, json::write(body), prof.android_salt, client.headers(query, "media.store.kugou.com"))))));
        const auto rows = array(field(parsed, "data"));
        auto mixsongid = rows.empty() ? std::string{} : text(rows.front(), "album_audio_id");
        if (!parse_uint64(mixsongid)) {
            co_return std::unexpected("KuGou Music returned no audio ID for this song");
        }
        co_return mixsongid;
    }

    Task<Result<std::string>> Kugou::resolve_playlist_gid(std::string_view id) {
        if (id.starts_with("top:")) {
            co_return std::unexpected("KuGou Music comments are not available for charts");
        }
        if (id.starts_with("collection_")) {
            co_return std::string(id);
        }
        if (auto it = playlist_gids_.find(id); it != playlist_gids_.end()) {
            co_return it->second;
        }
        std::string gid;
        if (id.starts_with("account:")) {
            const auto listid = co_await ok(account_list_id(id));
            const bool found = co_await ok(co_await visit_playlists(client, [&](const Value &row, std::string_view row_id, int) {
                if (count(field(row, "source")) == 2 || row_id != listid) {
                    return false;
                }
                if (count(field(row, "is_pri")) != 0 || count(field(row, "is_def")) == 2) {
                    return true;
                }
                gid = playlist_row_gid(row);
                return true;
            }));
            if (!found || gid.empty()) {
                co_return std::unexpected("KuGou Music comments are unavailable for this playlist");
            }
        } else {
            if (!numeric_id(id)) {
                co_return std::unexpected("Invalid KuGou Music playlist ID");
            }
            auto parsed =
                co_await ok(parse_response(co_await ok(co_await client.send(request("http://mobilecdnbj.kugou.com/api/v3/special/info", {{"specialid", std::string(id)}})))));
            const auto &data = response_data(parsed);
            gid = text(data, "global_collection_id");
            if (gid.empty()) {
                const auto suid = text(data, "suid"), slid = text(data, "slid");
                if (parse_uint64(suid) && parse_uint64(slid)) {
                    gid = std::format("collection_3_{}_{}_0", suid, slid);
                }
            }
            if (gid.empty()) {
                co_return std::unexpected("KuGou Music comments are unavailable for this playlist");
            }
        }
        put_bounded(playlist_gids_, id, gid);
        co_return gid;
    }

    Task<Result<Kugou::CommentTarget>> Kugou::resolve_comment_target(Subject subject, std::string_view id, bool for_write) {
        if (subject == Subject::album) {
            auto album_id = co_await ok(co_await resolve_album_id(id));
            co_return CommentTarget{std::string(album_comment_code), album_id, {}, {}};
        }
        if (subject == Subject::playlist) {
            auto gid = co_await ok(co_await resolve_playlist_gid(id));
            co_return CommentTarget{std::string(playlist_comment_code), gid, {}, {}};
        }
        if (subject != Subject::song) {
            co_return std::unexpected("KuGou Music comments are not supported here");
        }
        std::string hash = hash_id(std::string(id));
        if (hash.empty()) {
            co_return std::unexpected("Invalid KuGou Music song hash");
        }
        if (!for_write) {
            co_return CommentTarget{std::string(song_comment_code), {}, {}, hash};
        }
        auto mixsongid = co_await ok(co_await resolve_song_mixsongid(hash));
        const auto &prof = client.profile();
        Params query{{"dfid", client.get("dfid").empty() ? "0" : client.get("dfid")},
                     {"mid", client.get("mid")},
                     {"clienttime", std::to_string(unix_timestamp())},
                     {"uuid", "-"},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mixsongid", mixsongid},
                     {"need_show_image", "1"},
                     {"p", "1"},
                     {"pagesize", "1"},
                     {"show_classify", "0"},
                     {"show_hotword_list", "0"},
                     {"extdata", "0"},
                     {"code", std::string(song_comment_code)}};
        auto parsed =
            co_await ok(parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/mcomment/v1/cmtlist", query, std::string{}, prof.android_salt)))));
        std::string special_id;
        if (const auto rows = array(field(parsed, "list")); !rows.empty()) {
            special_id = text(rows.front(), "special_child_id");
        }
        if (special_id.empty()) {
            special_id = text(parsed, "childrenid");
        }
        if (special_id.empty()) {
            co_return std::unexpected("KuGou Music returned no comment thread ID for this song");
        }
        co_return CommentTarget{std::string(song_comment_code), std::move(special_id), std::move(mixsongid), std::move(hash)};
    }

    Task<Result<CommentPage>> Kugou::comments(Subject subject, std::string id, bool hot, int page, std::string) {
        auto target = co_await ok(co_await resolve_comment_target(subject, id, false));
        const auto &prof = client.profile();
        Params query{{"dfid", "0"},
                     {"mid", client.get("mid")},
                     {"clienttime", std::to_string(unix_timestamp<std::chrono::milliseconds>())},
                     {"uuid", "0"},
                     {"extdata", target.childrenid.empty() ? target.schash : target.childrenid},
                     {"appid", std::string(prof.appid)},
                     {"code", target.code},
                     {"clientver", client.edition() == Edition::lite ? std::string(prof.clientver) : std::string("11409")},
                     {"p", std::to_string(page)},
                     {"clienttoken", client.logged_in() ? client.get("token") : ""},
                     {"pagesize", "20"},
                     {"ver", "10"},
                     {"kugouid", client.logged_in() ? client.get("userid") : "0"}};
        if (!target.childrenid.empty()) {
            query["childrenid"] = target.childrenid;
        }
        if (!target.schash.empty()) {
            query["schash"] = target.schash;
        }
        auto reply = co_await ok(
            co_await client.send(request(std::string("http://m.comment.service.kugou.com/r/v1/rank/") + (hot ? "topliked" : "newest"), std::move(query), {}, prof.android_salt)));
        co_return parse_comments(reply, page, 20, false, client.get("userid"));
    }

    Task<Result<CommentPage>> Kugou::comment_replies(Subject subject, std::string id, std::string root, int page, std::string) {
        CommentTarget target;
        if (subject == Subject::song) {
            auto track = co_await ok(co_await song_detail(std::move(id)));
            if (track.mid.empty()) {
                co_return std::unexpected("KuGou Music returned no audio ID for this comment thread");
            }
            target = {std::string(song_comment_code), std::move(track.mid), {}, {}};
        } else {
            target = co_await ok(co_await resolve_comment_target(subject, id, false));
        }
        Params query{{"r", "commentsv2/getReplyWithLike"},
                     {"code", std::move(target.code)},
                     {"p", std::to_string(page)},
                     {"pagesize", "100"},
                     {"ver", "1.01"},
                     {"clientver", "8373"},
                     {"kugouid", client.logged_in() ? client.get("userid") : "0"},
                     {"need_show_image", "1"},
                     {"appid", "1001"},
                     {"childrenid", std::move(target.childrenid)},
                     {"tid", std::move(root)}};
        auto reply = co_await ok(
            co_await client.send(request("http://comment.service.kugou.com/index.php", std::move(query), {}, {}, {"User-Agent: Android712-AndroidPhone-8983-18-0-COMMENT-wifi"})));
        co_return parse_comments(reply, page, 100, true, client.get("userid"));
    }

    Task<Result<std::string>> Kugou::post_comment(Subject subject, std::string id, std::string content, std::string reply, std::string root) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto target = co_await ok(co_await resolve_comment_target(subject, id, true));
        const std::string now = std::to_string(unix_timestamp());
        const auto &mid = client.get("mid");
        const auto &prof = client.profile();
        Params query{{"code", std::move(target.code)},
                     {"childrenid", std::move(target.childrenid)},
                     {"kugouid", client.get("userid")},
                     {"ver", "6"},
                     {"clienttoken", client.get("token")},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mid", mid},
                     {"clienttime", now},
                     {"uuid", "-"},
                     {"dfid", client.get("dfid")}};
        std::vector<std::string> hdrs{"x-router: m.comment.service.kugou.com"};
        std::string body_str;
        if (reply.empty() && root.empty()) {
            Value content_data{{"content", std::move(content)}, {"images", Value::array_t{}}};
            if (!target.mixsongid.empty()) {
                content_data["album_audio_id"] = target.mixsongid;
            }
            body_str = json::write(Value{{"data", std::move(content_data)}});
            query["r"] = "commentsv3/add";
            query["key"] = client.params_key(query, now + mid + body_str);
            hdrs.emplace_back("Content-Type: application/json; charset=UTF-8");
            auto resp = co_await ok(parse_response(
                co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", query, std::move(body_str), {}, std::move(hdrs)), net::Retry::never)), true));
            auto new_id = text(first(resp, {"id", "comment_id"}));
            if (new_id.empty()) {
                new_id = text(field(resp, "data"), "id");
            }
            co_return new_id;
        }
        const bool has_root = !root.empty();
        std::string tid = has_root ? std::move(root) : reply;
        if (const size_t colon = tid.find(':'); colon != tid.npos) {
            tid = tid.substr(0, colon);
        }
        std::string pid = "0";
        int is_t = 1;
        if (has_root && !reply.empty() && reply != tid) {
            if (const size_t colon = reply.find(':'); colon != reply.npos) {
                pid = reply.substr(colon + 1);
            } else {
                pid = std::move(reply);
            }
            is_t = 0;
        }
        query["r"] = "commentsv2/reply";
        query["key"] = client.params_key(query, now + mid);
        query["content"] = std::move(content);
        query["tid"] = std::move(tid);
        query["is_t"] = std::to_string(is_t);
        query["pid"] = std::move(pid);
        auto resp = co_await ok(
            parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", query, std::string{}, {}, std::move(hdrs)), net::Retry::never)), true));
        co_return text(first(resp, {"id", "comment_id"}));
    }

    Task<Result<void>> Kugou::like_comment(Subject subject, std::string id, std::string comment, bool on) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto target = co_await ok(co_await resolve_comment_target(subject, id, subject == Subject::song));
        std::string tid, cid = std::move(comment);
        bool is_reply = false;
        if (const size_t colon = cid.find(':'); colon != cid.npos) {
            tid = cid.substr(0, colon);
            cid = cid.substr(colon + 1);
            is_reply = true;
        } else {
            tid = cid;
        }
        const std::string now = std::to_string(unix_timestamp());
        const auto &mid = client.get("mid");
        const auto &prof = client.profile();
        Params query{{"r", is_reply ? (on ? "commentsv2/addreplylike" : "commentsv2/delreplylike") : (on ? "commentsv2/addlike" : "commentsv2/dellike")},
                     {"code", std::move(target.code)},
                     {"childrenid", std::move(target.childrenid)},
                     {"cid", std::move(cid)},
                     {"tid", std::move(tid)},
                     {"kugouid", client.get("userid")},
                     {"ver", "6"},
                     {"clienttoken", client.get("token")},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mid", mid},
                     {"clienttime", now},
                     {"uuid", "-"},
                     {"dfid", client.get("dfid")}};
        query["key"] = client.params_key(query, now + mid);
        (void)co_await ok(
            parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", std::move(query), {}, {}, {"x-router: m.comment.service.kugou.com"}),
                                                            net::Retry::never)),
                           true));
        co_return Result<void>{};
    }

    Task<Result<void>> Kugou::delete_comment(Subject subject, std::string id, std::string comment) {
        co_await ok(co_await client.ensure_account());
        co_await ok(co_await client.ensure_device());
        auto target = co_await ok(co_await resolve_comment_target(subject, id, true));
        std::string tid, cid = std::move(comment);
        if (const size_t colon = cid.find(':'); colon != cid.npos) {
            tid = cid.substr(0, colon);
            cid = cid.substr(colon + 1);
        } else {
            tid = cid;
        }
        const std::string now = std::to_string(unix_timestamp());
        const auto &mid = client.get("mid");
        const auto &prof = client.profile();
        Params query{{"r", "commentsv2/delcomment"},
                     {"code", std::move(target.code)},
                     {"childrenid", std::move(target.childrenid)},
                     {"cid", std::move(cid)},
                     {"tid", std::move(tid)},
                     {"kugouid", client.get("userid")},
                     {"ver", "6"},
                     {"clienttoken", client.get("token")},
                     {"appid", std::string(prof.appid)},
                     {"clientver", std::string(prof.clientver)},
                     {"mid", mid},
                     {"clienttime", now},
                     {"uuid", "-"},
                     {"dfid", client.get("dfid")}};
        query["key"] = client.params_key(query, now + mid);
        (void)co_await ok(
            parse_response(co_await ok(co_await client.send(request("https://gateway.kugou.com/index.php", std::move(query), {}, {}, {"x-router: m.comment.service.kugou.com"}),
                                                            net::Retry::never)),
                           true));
        co_return Result<void>{};
    }

} // namespace lyren::kugou
