#include "bili/bili.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>
#include <tuple>

#include "core/encoding.hpp"
#include "core/i18n.hpp"
#include "core/time.hpp"

namespace lyren::bili {

    namespace {
        constexpr std::string_view referer = "Referer: https://www.bilibili.com/";

        Result<json::Value> data_of(json::Value body) {
            if (!body.is_object()) {
                return std::unexpected("Bilibili returned an invalid response");
            }
            const int code = json::count(json::field(body, "code"), -1);
            if (code != 0) {
                if (code == -101) {
                    return std::unexpected("Sign in to Bilibili and try again");
                }
                std::string message = json::text(body, "message");
                if (message.empty()) {
                    message = json::text(body, "msg");
                }
                return std::unexpected(message.empty() ? lyren::trf("Bilibili request failed ({})", code) : std::move(message));
            }
            json::Value data = json::field(body, "data");
            if (data.is_null()) {
                return std::unexpected("Bilibili returned an invalid response");
            }
            return data;
        }

        std::string plain(std::string_view raw) {
            std::string text;
            text.reserve(raw.size());
            bool tag = false;
            for (size_t i = 0; i < raw.size(); ++i) {
                const char c = raw[i];
                if (c == '<') {
                    tag = true;
                    continue;
                }
                if (c == '>') {
                    tag = false;
                    continue;
                }
                if (tag) {
                    continue;
                }
                if (c == '&') {
                    const auto semi = raw.find(';', i + 1);
                    const auto token = raw.substr(i, semi == raw.npos ? raw.npos : semi - i + 1);
                    if (token == "&amp;") {
                        text.push_back('&');
                    } else if (token == "&lt;") {
                        text.push_back('<');
                    } else if (token == "&gt;") {
                        text.push_back('>');
                    } else if (token == "&quot;") {
                        text.push_back('"');
                    } else if (token == "&#39;" || token == "&apos;") {
                        text.push_back('\'');
                    } else if (token == "&nbsp;") {
                        text.push_back(' ');
                    } else {
                        text.push_back(c);
                        continue;
                    }
                    if (semi == raw.npos) {
                        break;
                    }
                    i = semi;
                    continue;
                }
                text.push_back(c);
            }
            return text;
        }

        uint32_t duration_of(const json::Value &value) {
            if (!json::text(value).empty() && !value.is_number()) {
                uint32_t total = 0;
                std::string_view text = json::text_view(value);
                while (!text.empty()) {
                    const auto colon = text.find(':');
                    const auto part = text.substr(0, colon);
                    uint32_t n = 0;
                    const auto parsed = std::from_chars(part.data(), part.data() + part.size(), n);
                    if (parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size()) {
                        return 0;
                    }
                    total = total * 60 + n;
                    if (colon == text.npos) {
                        break;
                    }
                    text.remove_prefix(colon + 1);
                }
                return total;
            }
            const double n = json::number(value);
            return n > 0 && n < 100000 ? static_cast<uint32_t>(n) : 0;
        }

        std::string cover_of(const json::Value &value, std::string_view key = "pic") {
            std::string url = json::text(value, key);
            if (url.empty()) {
                url = json::text(value, "cover");
            }
            if (url.empty()) {
                url = json::text(value, "mv_cover");
            }
            url = canonical_image_url(std::move(url));
            // Search responses often contain a CDN resize suffix such as
            // `@672w_378h_1c.webp`. Keep the source image for the cover cache.
            if (url.contains("bilibili.com/") || url.contains("hdslb.com/")) {
                if (const auto at = url.find('@'); at != std::string::npos) {
                    url.erase(at);
                }
            }
            return url;
        }

        bool digits(std::string_view text) {
            return !text.empty() && std::ranges::all_of(text, [](unsigned char c) {
                return c >= '0' && c <= '9';
            });
        }

        bool bvid_text(std::string_view text) {
            return text.size() >= 3 && text.size() <= 32 && (text.starts_with("BV") || text.starts_with("bv")) && std::ranges::all_of(text, [](unsigned char c) {
                       return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
                   });
        }

        Track video_track(std::string bvid, std::string cid, std::string aid, std::string title, std::string owner, std::string mid, std::string cover, uint32_t duration, int page,
                          int pages) {
            Track track;
            track.id = cid.empty() ? std::move(bvid) : std::format("{}:{}", bvid, cid);
            track.title = plain(title);
            track.artist = std::move(owner);
            track.artist_id = std::move(mid);
            track.cover = std::move(cover);
            track.duration = duration;
            track.type = page;
            track.media = std::move(aid);
            track.source = Source::bilibili;
            if (pages > 1) {
                track.album = track.title;
                track.album_id = bvid;
            }
            return track;
        }

        Track from_video_object(const json::Value &item) {
            const auto &owner = json::field(item, "owner");
            std::string name = json::text(item, "author");
            if (name.empty()) {
                name = json::text(item, "uname");
            }
            if (name.empty()) {
                name = json::text(item, "singer");
            }
            if (name.empty()) {
                name = json::text(owner, "name");
            }
            std::string mid = json::text(item, "mid");
            if (mid.empty()) {
                mid = json::text(owner, "mid");
            }
            std::string title = json::text(item, "title");
            if (title.empty()) {
                title = json::text(item, "music_title");
            }
            std::string bvid = json::text(item, "bvid");
            if (bvid.empty()) {
                bvid = json::text(item, "mv_bvid");
            }
            if (bvid.empty()) {
                const auto arcurl = json::text(item, "arcurl");
                const auto video = arcurl.find("/video/");
                if (video != std::string::npos) {
                    auto candidate = std::string_view(arcurl).substr(video + 7);
                    candidate = candidate.substr(0, candidate.find_first_of("/?#"));
                    if (bvid_text(candidate)) {
                        bvid = std::string(candidate);
                    }
                }
            }
            const auto &pages = json::field(item, "pages");
            const int page_count = pages.is_array() ? static_cast<int>(json::array(pages).size()) : 1;
            return video_track(std::move(bvid), json::text(item, "cid"), json::text(item, "aid"), std::move(title), std::move(name), std::move(mid), cover_of(item),
                               duration_of(json::first(item, {"duration", "length", "creation_duration"})), json::count(json::field(item, "page"), 1), page_count);
        }

        const json::Value &video_list(const json::Value &data) {
            static const json::Value empty;
            if (const auto &direct = json::field(data, "vlist"); direct.is_array()) {
                return direct;
            }
            for (const auto key : {"list", "all_period", "archives", "result"}) {
                const auto &item = json::field(data, key);
                if (item.is_array()) {
                    return item;
                }
                const auto &inner = json::field(item, "vlist");
                if (inner.is_array()) {
                    return inner;
                }
            }
            return data.is_array() ? data : empty;
        }

        std::vector<Track> videos_in(const json::Value &data) {
            std::vector<Track> out;
            for (const auto &item : json::array(video_list(data))) {
                auto track = from_video_object(item);
                if (!track.id.empty() && (track.id.starts_with("BV") || track.id.starts_with("bv"))) {
                    out.push_back(std::move(track));
                }
            }
            return out;
        }

        int host_rank(std::string_view url) {
            const auto scheme = url.find("://");
            auto host = scheme == url.npos ? url : url.substr(scheme + 3);
            host = host.substr(0, host.find('/'));
            if (host.starts_with("upos-") && host.contains("bilivideo.")) {
                return 0;
            }
            if (host.contains("bilivideo.")) {
                return 1;
            }
            return 2;
        }

        struct Audio {
            std::string url;
            uint64_t bandwidth = 0;
            std::string codecs;
            std::string mime;
            int kind = 0; // 0 aac, 1 flac, 2 dolby
        };

        void append_audio(std::vector<Audio> &out, const json::Value &item, int kind) {
            if (!item.is_object()) {
                return;
            }
            std::vector<std::string> urls;
            if (auto url = json::text(item, "baseUrl"); !url.empty()) {
                urls.push_back(std::move(url));
            }
            if (auto url = json::text(item, "base_url"); !url.empty()) {
                urls.push_back(std::move(url));
            }
            for (const auto &backup : json::array(json::first(item, {"backupUrl", "backup_url"}))) {
                if (auto url = json::text(backup); !url.empty()) {
                    urls.push_back(std::move(url));
                }
            }
            std::ranges::sort(urls, [](const std::string &a, const std::string &b) {
                return host_rank(a) < host_rank(b);
            });
            urls.erase(std::ranges::unique(urls).begin(), urls.end());
            if (urls.empty()) {
                return;
            }
            Audio audio;
            audio.url = std::move(urls.front());
            audio.bandwidth = static_cast<uint64_t>(std::max(0.0, json::number(json::field(item, "bandwidth"))));
            audio.codecs = json::text(item, "codecs");
            audio.mime = json::text(item, "mimeType");
            if (audio.mime.empty()) {
                audio.mime = json::text(item, "mime_type");
            }
            audio.kind = kind;
            out.push_back(std::move(audio));
        }

        Stream stream_of(const Audio &audio) {
            Stream out;
            out.url = audio.url;
            out.headers = {std::string(referer)};
            out.bitrate = audio.bandwidth > 0 ? static_cast<int>(audio.bandwidth / 1000) : 0;
            const bool flac = audio.kind == 1 || audio.mime.contains("flac") || audio.codecs == "flac";
            out.format = flac ? "flac" : "mp4";
            if (audio.kind == 2) {
                out.level = "master";
            } else if (flac) {
                out.level = "hires";
            } else if (audio.bandwidth < 100000) {
                out.level = "standard";
            } else if (audio.bandwidth < 160000) {
                out.level = "higher";
            } else {
                out.level = "exhigh";
            }
            return out;
        }

        std::string comment_time(int64_t unix_time) {
            if (unix_time <= 0) {
                return {};
            }
            const auto calendar = local_calendar(std::chrono::seconds(unix_time));
            const auto y = static_cast<int>(calendar.date.year());
            const auto m = static_cast<unsigned>(calendar.date.month());
            const auto d = static_cast<unsigned>(calendar.date.day());
            if (y <= 0) {
                return {};
            }
            return std::format("{:04}-{:02}-{:02}", y, m, d);
        }

        Comment comment_of(const json::Value &item, std::string_view self) {
            const auto &member = json::field(item, "member");
            const auto &content = json::field(item, "content");
            Comment comment;
            comment.id = json::text(item, "rpid");
            if (comment.id.empty()) {
                comment.id = json::text(item, "rpid_str");
            }
            comment.user_id = json::text(member, "mid");
            if (comment.user_id.empty()) {
                comment.user_id = json::text(item, "mid");
            }
            comment.user = json::text(member, "uname");
            comment.avatar = canonical_image_url(json::text(member, "avatar"));
            comment.text = json::text(content, "message");
            comment.time = comment_time(static_cast<int64_t>(json::number(json::field(item, "ctime"))));
            comment.likes = json::count(json::field(item, "like"));
            comment.replies = json::count(json::field(item, "rcount"));
            comment.liked = json::count(json::field(item, "action")) == 1;
            comment.owned = !self.empty() && comment.user_id == self;
            if (const auto pictures = json::array(json::field(content, "pictures")); !pictures.empty()) {
                comment.image = canonical_image_url(json::text(pictures.front(), "img_src"));
                comment.image_w = json::count(json::field(pictures.front(), "img_width"));
                comment.image_h = json::count(json::field(pictures.front(), "img_height"));
            }
            return comment;
        }
    } // namespace

    std::optional<TrackRef> split_id(std::string_view id) {
        if (id.starts_with("av:")) {
            const auto rest = id.substr(3);
            const auto colon = rest.find(':');
            const auto aid = colon == rest.npos ? rest : rest.substr(0, colon);
            if (!digits(aid)) {
                return std::nullopt;
            }
            TrackRef ref{.aid = std::string(aid)};
            if (colon == rest.npos) {
                return ref;
            }
            const auto page = rest.substr(colon + 1);
            if (!page.starts_with("p:") || !digits(page.substr(2))) {
                return std::nullopt;
            }
            auto [ptr, ec] = std::from_chars(page.data() + 2, page.data() + page.size(), ref.page);
            if (ec != std::errc{} || ptr != page.data() + page.size() || ref.page < 1) {
                return std::nullopt;
            }
            return ref;
        }
        const auto first = id.find(':');
        const auto head = first == id.npos ? id : id.substr(0, first);
        if (!bvid_text(head)) {
            return std::nullopt;
        }
        TrackRef ref{.bvid = std::string(head)};
        if (first == id.npos) {
            return ref;
        }
        const auto rest = id.substr(first + 1);
        if (rest.starts_with("p:") && digits(rest.substr(2))) {
            auto [ptr, ec] = std::from_chars(rest.data() + 2, rest.data() + rest.size(), ref.page);
            if (ec != std::errc{} || ptr != rest.data() + rest.size() || ref.page < 1) {
                return std::nullopt;
            }
            return ref;
        }
        if (digits(rest)) {
            ref.cid = std::string(rest);
            return ref;
        }
        return std::nullopt;
    }

    Result<Batch> parse_video_search(const json::Value &data, int offset, int limit) {
        Batch batch;
        batch.tracks = videos_in(data);
        const int page = std::max(1, limit > 0 ? offset / limit + 1 : 1);
        const int pages = json::count(json::field(data, "numPages"), page);
        batch.total = json::count(json::field(data, "numResults"), static_cast<int>(batch.tracks.size()));
        batch.next_offset = page < pages ? offset + std::max(limit, 1) : -1;
        return batch;
    }

    Result<Batch> parse_uploader_search(const json::Value &data, int offset, int limit) {
        Batch batch;
        for (const auto &item : json::array(json::field(data, "result"))) {
            const std::string mid = json::text(item, "mid");
            const std::string name = json::text(item, "uname");
            if (mid.empty() || name.empty()) {
                continue;
            }
            Card card;
            card.kind = CardKind::artist;
            card.source = Source::bilibili;
            card.id = mid;
            card.title = name;
            card.subtitle = plain(json::text(item, "usign"));
            card.cover = cover_of(item, "upic");
            card.count = json::count(json::field(item, "fans"));
            card.count_kind = card.count > 0 ? Card::Count::fans : Card::Count::none;
            batch.cards.push_back(std::move(card));
        }
        const int page = std::max(1, limit > 0 ? offset / limit + 1 : 1);
        const int pages = json::count(json::field(data, "numPages"), page);
        batch.total = json::count(json::field(data, "numResults"), static_cast<int>(batch.cards.size()));
        batch.next_offset = page < pages ? offset + std::max(limit, 1) : -1;
        return batch;
    }

    Result<std::vector<Track>> pages_from_view(const json::Value &data) {
        const std::string bvid = json::text(data, "bvid");
        if (!bvid_text(bvid)) {
            return std::unexpected("Bilibili returned an invalid response");
        }
        const auto &owner = json::field(data, "owner");
        const std::string aid = json::text(data, "aid");
        const std::string title = json::text(data, "title");
        const std::string name = json::text(owner, "name");
        const std::string mid = json::text(owner, "mid");
        const std::string cover = cover_of(data);
        const auto pages = json::array(json::field(data, "pages"));
        std::vector<Track> tracks;
        if (pages.empty()) {
            tracks.push_back(video_track(bvid, json::text(data, "cid"), aid, title, name, mid, cover, duration_of(json::field(data, "duration")), 1, 1));
            return tracks;
        }
        tracks.reserve(pages.size());
        for (const auto &page : pages) {
            auto track = video_track(bvid, json::text(page, "cid"), aid, json::text(page, "part"), name, mid, cover, duration_of(json::field(page, "duration")),
                                     json::count(json::field(page, "page"), 1), static_cast<int>(pages.size()));
            if (track.title.empty() || pages.size() == 1) {
                track.title = plain(title);
            }
            track.album = pages.size() > 1 ? plain(title) : std::string{};
            track.album_id = pages.size() > 1 ? bvid : std::string{};
            tracks.push_back(std::move(track));
        }
        return tracks;
    }

    Result<Stream> select_audio(const json::Value &data, Quality quality) {
        const auto &dash = json::field(data, "dash");
        std::vector<Audio> audio;
        for (const auto &item : json::array(json::field(dash, "audio"))) {
            append_audio(audio, item, 0);
        }
        const auto &dolby_audio = json::field(json::field(dash, "dolby"), "audio");
        if (dolby_audio.is_array()) {
            for (const auto &item : json::array(dolby_audio)) {
                append_audio(audio, item, 2);
            }
        } else {
            append_audio(audio, dolby_audio, 2);
        }
        append_audio(audio, json::field(json::field(dash, "flac"), "audio"), 1);
        std::vector<Audio> aac, flac, dolby;
        for (auto &item : audio) {
            (item.kind == 2 ? dolby : item.kind == 1 ? flac : aac).push_back(std::move(item));
        }
        std::ranges::sort(aac, [](const Audio &a, const Audio &b) {
            return a.bandwidth < b.bandwidth;
        });
        const Audio *chosen = nullptr;
        auto last_aac = aac.empty() ? nullptr : &aac.back();
        auto best = [](const std::vector<Audio> &items) -> const Audio * {
            return items.empty() ? nullptr : std::ranges::max_element(items, [](const Audio &a, const Audio &b) {
                                                 return a.bandwidth < b.bandwidth;
                                             }).operator->();
        };
        switch (quality) {
            case Quality::standard:
                chosen = aac.empty() ? nullptr : &aac.front();
                break;
            case Quality::higher:
                chosen = aac.empty() ? nullptr : &aac[aac.size() / 2];
                break;
            case Quality::exhigh:
                chosen = last_aac;
                break;
            case Quality::lossless:
            case Quality::hires:
                chosen = best(flac);
                if (!chosen) {
                    chosen = last_aac;
                }
                break;
            case Quality::master:
                chosen = best(dolby);
                if (!chosen) {
                    chosen = best(flac);
                }
                if (!chosen) {
                    chosen = last_aac;
                }
                break;
        }
        if (!chosen) {
            chosen = best(flac);
        }
        if (!chosen) {
            chosen = best(dolby);
        }
        if (chosen) {
            return stream_of(*chosen);
        }
        for (const auto &item : json::array(json::field(data, "durl"))) {
            Audio progressive;
            progressive.url = json::text(item, "url");
            if (progressive.url.empty()) {
                continue;
            }
            progressive.mime = "video/mp4";
            auto stream = stream_of(progressive);
            stream.level = "standard";
            stream.format = "mp4";
            return stream;
        }
        return std::unexpected("This video is unavailable");
    }

    Result<CommentPage> parse_replies(const json::Value &data, std::string_view self) {
        CommentPage page;
        const auto &replies = json::field(data, "replies");
        if (replies.is_array()) {
            for (const auto &item : json::array(replies)) {
                auto comment = comment_of(item, self);
                if (!comment.id.empty()) {
                    page.comments.push_back(std::move(comment));
                }
            }
        }
        const auto &pager = json::field(data, "page");
        const int count = json::count(json::field(pager, "count"));
        const int size = std::max(1, json::count(json::field(pager, "size"), 20));
        const int num = std::max(1, json::count(json::field(pager, "num"), 1));
        page.total = count;
        page.more = num * size < count;
        if (!pager.is_object()) {
            page.more = !page.comments.empty();
        }
        return page;
    }

    Bilibili::Bilibili(Loop &loop, net::Http &http, std::string api, std::string passport, std::string search)
    : client(loop, http, std::move(api), std::move(passport), std::move(search)) {
        capabilities.search = {true, false, true, false, false};
        capabilities.toplists = true;
        capabilities.artist_intro = true;
        capabilities.comments = {true, false, false, false};
        capabilities.comment_sort = capabilities.comment_replies = capabilities.comment_likes = capabilities.comment_post = true;
        capabilities.qr_login = true;
    }

    Task<Result<void>> Bilibili::initialize() {
        client.load_session();
        co_return Result<void>{};
    }

    Task<Result<QrCode>> Bilibili::qr_start() {
        const uint64_t generation = ++qr_gen_;
        qr_key_.clear();
        auto body = co_await client.get_url(client.passport() + "/x/passport-login/web/qrcode/generate?source=main-fe-header");
        if (generation != qr_gen_) {
            co_return std::unexpected("Login cancelled");
        }
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        qr_key_ = json::text(*data, "qrcode_key");
        auto url = json::text(*data, "url");
        if (qr_key_.empty() || url.empty()) {
            co_return std::unexpected("Could not get a Bilibili login QR code");
        }
        co_return QrCode{.text = std::move(url)};
    }

    Task<Result<QrStatus>> Bilibili::qr_poll() {
        const uint64_t generation = qr_gen_;
        if (qr_key_.empty()) {
            co_return QrStatus{.state = QrState::expired};
        }
        auto body = co_await client.get_url(client.passport() + "/x/passport-login/web/qrcode/poll?qrcode_key=" + encoding::url_encode(qr_key_) + "&source=main-fe-header");
        if (generation != qr_gen_) {
            co_return QrStatus{.state = QrState::expired};
        }
        if (!body) {
            co_return std::unexpected(body.error());
        }
        if (json::count(json::field(*body, "code"), -1) != 0) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        const auto &data = json::field(*body, "data");
        switch (json::count(json::field(data, "code"), -1)) {
            case 86101:
                co_return QrStatus{};
            case 86090:
                co_return QrStatus{.state = QrState::scanned};
            case 0:
                // New passport responses return a confirmation URL and defer the
                // actual cookie exchange to that URL. Older responses set cookies
                // directly on the poll response, so keep both paths working.
                if (const auto url = json::text(data, "url"); !url.empty() && client.cookie("SESSDATA").empty()) {
                    const auto exchange_url = url.starts_with("http://") || url.starts_with("https://") ? url : client.passport() + url;
                    auto exchanged = co_await client.get_url(exchange_url);
                    if (!exchanged && client.cookie("SESSDATA").empty()) {
                        co_return std::unexpected(exchanged.error());
                    }
                }
                if (client.cookie("SESSDATA").empty()) {
                    co_return std::unexpected("Could not complete Bilibili login");
                }
                if (const auto mid = client.cookie("DedeUserID"); !mid.empty()) {
                    client.session["mid"] = mid;
                }
                co_return QrStatus{.state = QrState::confirmed, .nickname = client.get("name"), .avatar = client.get("avatar")};
            default:
                co_return QrStatus{.state = QrState::expired};
        }
    }

    Task<Result<Account>> Bilibili::account() {
        auto body = co_await client.get("/x/web-interface/nav", {}, false);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        const auto &nav = json::field(*body, "data");
        const bool is_login = json::boolean(json::field(nav, "isLogin")) || json::count(json::field(nav, "isLogin")) != 0;
        if (json::count(json::field(*body, "code"), -1) != 0 || !is_login) {
            client.clear_login();
            co_return std::unexpected("Sign in to Bilibili and try again");
        }
        const auto &data = nav;
        Account account;
        account.id = json::text(data, "mid");
        account.name = json::text(data, "uname");
        account.avatar = canonical_image_url(json::text(data, "face"));
        account.vip = json::count(json::field(data, "vipStatus")) > 0;
        if (account.id.empty()) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        client.session["mid"] = account.id;
        client.session["name"] = account.name;
        client.session["avatar"] = account.avatar;
        client.session["vip"] = account.vip ? "1" : "0";
        if (client.on_session) {
            client.on_session();
        }
        co_return account;
    }

    Task<void> Bilibili::logout() {
        client.clear_login();
        aids_.clear();
        co_return;
    }

    Task<Result<Batch>> Bilibili::search(std::string query, SearchKind kind, int offset, int limit) {
        if (!capabilities.supports_search(kind) || trim(query).empty()) {
            co_return std::unexpected("This feature is not available on this platform");
        }
        const int size = std::clamp(limit, 1, 50);
        const int page = offset / size + 1;
        Query fields{{"keyword", std::move(query)}, {"page", std::to_string(page)}, {"page_size", std::to_string(size)}};
        fields.emplace_back("search_type", kind == SearchKind::artists ? "bili_user" : "video");
        auto body = co_await client.get("/x/web-interface/wbi/search/type", std::move(fields), true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return kind == SearchKind::artists ? parse_uploader_search(*data, offset, size) : parse_video_search(*data, offset, size);
    }

    Task<Result<std::vector<std::string>>> Bilibili::search_suggest(std::string query) {
        if (trim(query).empty()) {
            co_return std::vector<std::string>{};
        }
        auto body = co_await client.get_url(client.search() + "/main/suggest?term=" + encoding::url_encode(query));
        if (!body) {
            co_return std::vector<std::string>{};
        }
        std::vector<std::string> out;
        for (const auto &item : json::array(json::field(json::field(*body, "result"), "tag"))) {
            if (auto text = json::text(item, "value"); !text.empty()) {
                out.push_back(std::move(text));
            }
        }
        co_return out;
    }

    Task<Result<json::Value>> Bilibili::view(const TrackRef &id) {
        Query query;
        if (!id.bvid.empty()) {
            query.emplace_back("bvid", id.bvid);
        } else if (!id.aid.empty()) {
            query.emplace_back("aid", id.aid);
        } else {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        auto body = co_await client.get("/x/web-interface/wbi/view", std::move(query), true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        if (const auto bvid = json::text(*data, "bvid"); !bvid.empty()) {
            if (const auto aid = json::text(*data, "aid"); !aid.empty()) {
                aids_[bvid] = aid;
            }
        }
        co_return std::move(*data);
    }

    Task<Result<Track>> Bilibili::track_detail(std::string id) {
        auto ref = split_id(id);
        if (!ref) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        auto data = co_await view(*ref);
        if (!data) {
            co_return std::unexpected(data.error());
        }
        auto pages = pages_from_view(*data);
        if (!pages || pages->empty()) {
            co_return std::unexpected(pages ? "This video is unavailable" : pages.error());
        }
        if (!ref->cid.empty()) {
            const auto it = std::ranges::find_if(*pages, [&](const Track &track) {
                return track.id.ends_with(":" + ref->cid);
            });
            if (it != pages->end()) {
                co_return std::move(*it);
            }
        }
        if (ref->page > 1) {
            const auto it = std::ranges::find_if(*pages, [&](const Track &track) {
                return track.type == ref->page;
            });
            if (it != pages->end()) {
                co_return std::move(*it);
            }
        }
        co_return std::move(pages->front());
    }

    Task<Result<Stream>> Bilibili::stream(Track track, Quality quality) {
        auto ref = split_id(track.id);
        if (!ref) {
            co_return std::unexpected("This video is unavailable");
        }
        if (ref->cid.empty()) {
            auto detail = co_await track_detail(track.id);
            if (!detail) {
                co_return std::unexpected(detail.error());
            }
            ref = split_id(detail->id);
            if (!ref || ref->cid.empty()) {
                co_return std::unexpected("This video is unavailable");
            }
        }
        Query query{{"cid", ref->cid}, {"fnval", "4048"}, {"fnver", "0"}, {"fourk", "1"}, {"qn", "127"}};
        if (ref->bvid.empty()) {
            query.emplace(query.begin(), "aid", ref->aid);
        } else {
            query.emplace(query.begin(), "bvid", ref->bvid);
        }
        auto body = co_await client.get("/x/player/wbi/playurl", query, true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        auto chosen = select_audio(*data, quality);
        if (chosen) {
            co_return std::move(*chosen);
        }
        query[2].second = "1";
        query.emplace_back("platform", "html5");
        query.emplace_back("high_quality", "1");
        body = co_await client.get("/x/player/wbi/playurl", std::move(query), true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return select_audio(*data, quality);
    }

    Task<Result<std::vector<LyricLine>>> Bilibili::lyrics(Track track) {
        if (trim(track.title).empty()) {
            co_return std::vector<LyricLine>{};
        }
        const auto key = [](std::string_view text) {
            std::string result;
            for (const unsigned char c : text) {
                if (c >= 0x80 || std::isalnum(c)) {
                    result.push_back(static_cast<char>(c));
                }
            }
            return result;
        };
        const auto title_key = key(track.title);
        auto body = co_await client.get_url("https://lrclib.net/api/search?q=" + encoding::url_encode(track.title));
        if (!body) {
            co_return std::vector<LyricLine>{};
        }
        const json::Value *best = nullptr;
        std::tuple<int, uint32_t, int> best_score{std::numeric_limits<int>::max(), std::numeric_limits<uint32_t>::max(), std::numeric_limits<int>::max()};
        int index = 0;
        for (const auto &item : json::array(*body)) {
            const auto synced = json::text(item, "syncedLyrics");
            if (synced.empty()) {
                ++index;
                continue;
            }
            const auto candidate_key = key(json::text(item, "trackName"));
            const int title_score = candidate_key == title_key                                                                                 ? 0
                                    : candidate_key.find(title_key) != std::string::npos || title_key.find(candidate_key) != std::string::npos ? 1
                                                                                                                                               : 2;
            const auto duration = static_cast<uint32_t>(std::max(0.0, json::number(json::field(item, "duration"))));
            const auto diff = track.duration > 0 && duration > 0 ? (track.duration > duration ? track.duration - duration : duration - track.duration) : 0;
            const std::tuple score{title_score, diff, index++};
            if (score < best_score) {
                best = &item;
                best_score = score;
            }
        }
        if (!best) {
            co_return std::vector<LyricLine>{};
        }
        co_return parse_lyrics(json::text(*best, "syncedLyrics"), json::text(*best, "translatedLyrics"));
    }

    Task<Result<std::vector<Track>>> Bilibili::season_tracks(std::string mid, std::string season) {
        std::vector<Track> tracks;
        for (int page = 1;; ++page) {
            auto body = co_await client.get("/x/polymer/web-space/seasons_archives_list",
                                            {{"mid", mid}, {"season_id", season}, {"page_num", std::to_string(page)}, {"page_size", "30"}}, true);
            if (!body) {
                co_return std::unexpected(body.error());
            }
            auto data = data_of(std::move(*body));
            if (!data) {
                co_return std::unexpected(data.error());
            }
            auto page_tracks = videos_in(*data);
            const bool full = page_tracks.size() >= 30;
            tracks.insert(tracks.end(), std::make_move_iterator(page_tracks.begin()), std::make_move_iterator(page_tracks.end()));
            if (!full) {
                break;
            }
        }
        co_return tracks;
    }

    Task<Result<std::vector<Track>>> Bilibili::tracks(Card card) {
        if (card.kind == CardKind::album) {
            auto info = co_await album(card.id);
            if (!info) {
                co_return std::unexpected(info.error());
            }
            co_return std::move(info->tracks);
        }
        if (card.id == "rank:music") {
            auto periods = co_await client.get("/x/copyright-music-publicity/toplist/all_period", {{"list_type", "1"}}, false);
            if (!periods) {
                co_return std::unexpected(periods.error());
            }
            auto data = data_of(std::move(*periods));
            if (!data) {
                co_return std::unexpected(data.error());
            }
            std::string list_id;
            int64_t best = -1;
            auto periods_in = [&](const auto &self, const json::Value &value) -> void {
                for (const auto &item : json::array(value)) {
                    const int64_t period = static_cast<int64_t>(json::number(json::first(item, {"period", "publish_time", "id", "ID"})));
                    std::string id = json::text(item, "id");
                    if (id.empty()) {
                        id = json::text(item, "list_id");
                    }
                    if (id.empty()) {
                        id = json::text(item, "ID");
                    }
                    if (!id.empty() && period >= best) {
                        best = period;
                        list_id = std::move(id);
                    }
                    self(self, json::field(item, "list"));
                    self(self, json::field(item, "all_period"));
                }
                if (const auto *object = value.get_if<json::Value::object_t>()) {
                    for (const auto &[key, child] : *object) {
                        if (key != "data") {
                            self(self, child);
                        }
                    }
                }
            };
            periods_in(periods_in, *data);
            periods_in(periods_in, json::field(*data, "all_period"));
            periods_in(periods_in, json::field(*data, "list"));
            /* Older responses expose the periods directly under one of these keys. */
            for (const auto &item : json::array(video_list(*data))) {
                const int64_t period = static_cast<int64_t>(json::number(json::first(item, {"period", "publish_time", "id"})));
                if (period >= best) {
                    best = period;
                    list_id = json::text(item, "id");
                    if (list_id.empty()) {
                        list_id = json::text(item, "list_id");
                    }
                }
            }
            if (list_id.empty()) {
                co_return std::unexpected("Bilibili returned an invalid response");
            }
            auto list = co_await client.get("/x/copyright-music-publicity/toplist/music_list", {{"list_id", list_id}}, false);
            if (!list) {
                co_return std::unexpected(list.error());
            }
            data = data_of(std::move(*list));
            if (!data) {
                co_return std::unexpected(data.error());
            }
            co_return videos_in(*data);
        }
        if (card.id == "rank:hot") {
            auto body = co_await client.get("/x/web-interface/ranking/v2", {{"rid", "3"}, {"type", "all"}}, false);
            if (!body) {
                co_return std::unexpected(body.error());
            }
            auto data = data_of(std::move(*body));
            if (!data) {
                co_return std::unexpected(data.error());
            }
            co_return videos_in(*data);
        }
        if (card.id.starts_with("season:")) {
            const auto rest = std::string_view(card.id).substr(7);
            const auto colon = rest.find(':');
            if (colon == rest.npos || colon == 0 || colon + 1 >= rest.size()) {
                co_return std::unexpected("Bilibili returned an invalid response");
            }
            co_return co_await season_tracks(std::string(rest.substr(0, colon)), std::string(rest.substr(colon + 1)));
        }
        co_return std::unexpected("This feature is not available on this platform");
    }

    Task<Result<PlaylistInfo>> Bilibili::playlist(Card card) {
        auto songs = co_await tracks(card);
        if (!songs) {
            co_return std::unexpected(songs.error());
        }
        PlaylistInfo info;
        info.title = card.title;
        info.cover = card.cover;
        info.count = static_cast<int>(songs->size());
        info.commentable = false;
        info.tracks = std::move(*songs);
        co_return info;
    }

    Task<Result<std::vector<Card>>> Bilibili::toplists() {
        std::vector<Card> cards;
        cards.push_back({.kind = CardKind::playlist, .source = Source::bilibili, .id = "rank:music", .title = std::string(lyren::tr("Music chart")), .commentable = false});
        cards.push_back({.kind = CardKind::playlist, .source = Source::bilibili, .id = "rank:hot", .title = std::string(lyren::tr("Music hot")), .commentable = false});
        co_return cards;
    }

    Task<Result<std::vector<Card>>> Bilibili::recommended_playlists() {
        auto cards = co_await toplists();
        if (!cards) {
            co_return std::unexpected(cards.error());
        }
        std::vector<Card> available;
        std::string error;
        for (auto &card : *cards) {
            auto songs = co_await tracks(card);
            if (!songs) {
                if (error.empty()) {
                    error = songs.error();
                }
                continue;
            }
            if (songs->empty()) {
                continue;
            }
            card.cover = songs->front().cover;
            card.count = static_cast<int>(songs->size());
            card.count_kind = Card::Count::songs;
            available.push_back(std::move(card));
        }
        if (available.empty() && !error.empty()) {
            co_return std::unexpected(std::move(error));
        }
        co_return available;
    }

    Task<Result<AlbumInfo>> Bilibili::album(std::string id) {
        auto data = co_await view(TrackRef{.bvid = std::move(id)});
        if (!data) {
            co_return std::unexpected(data.error());
        }
        auto pages = pages_from_view(*data);
        if (!pages) {
            co_return std::unexpected(pages.error());
        }
        const auto &owner = json::field(*data, "owner");
        AlbumInfo info;
        info.id = json::text(*data, "bvid");
        info.title = plain(json::text(*data, "title"));
        info.cover = cover_of(*data);
        info.artist = json::text(owner, "name");
        info.artist_id = json::text(owner, "mid");
        info.tracks = std::move(*pages);
        co_return info;
    }

    Task<Result<ArtistInfo>> Bilibili::artist(std::string id) {
        auto body = co_await client.get("/x/space/wbi/acc/info", {{"mid", id}}, true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        ArtistInfo info;
        info.name = json::text(*data, "name");
        info.avatar = canonical_image_url(json::text(*data, "face"));
        if (info.name.empty()) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        co_return info;
    }

    Task<Result<Batch>> Bilibili::artist_songs(std::string id, int offset, bool) {
        const int size = 30;
        const int page = offset / size + 1;
        auto body = co_await client.get("/x/space/wbi/arc/search", {{"mid", std::move(id)}, {"pn", std::to_string(page)}, {"ps", std::to_string(size)}}, true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        Batch batch;
        const auto &list = json::field(*data, "list");
        batch.tracks = videos_in(list.is_object() ? list : *data);
        const int count = json::count(json::field(json::field(*data, "page"), "count"));
        batch.total = count;
        batch.next_offset = page * size < count ? offset + size : -1;
        co_return batch;
    }

    Task<Result<Batch>> Bilibili::artist_albums(std::string id, int offset) {
        const int size = 20;
        const int page = offset / size + 1;
        auto body = co_await client.get("/x/polymer/web-space/seasons_series_list", {{"mid", id}, {"page_num", std::to_string(page)}, {"page_size", std::to_string(size)}}, true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        Batch batch;
        const auto &seasons = json::field(json::field(*data, "items_lists"), "seasons_list");
        for (const auto &item : json::array(seasons)) {
            const auto &meta = json::field(item, "meta");
            const std::string sid = json::text(meta, "season_id");
            if (sid.empty()) {
                continue;
            }
            Card card;
            card.kind = CardKind::playlist;
            card.source = Source::bilibili;
            card.id = std::format("season:{}:{}", id, sid);
            card.title = json::text(meta, "name");
            card.cover = canonical_image_url(json::text(meta, "cover"));
            card.count = json::count(json::field(meta, "total"));
            card.count_kind = card.count > 0 ? Card::Count::songs : Card::Count::none;
            card.commentable = false;
            batch.cards.push_back(std::move(card));
        }
        const int count = json::count(json::field(json::field(*data, "items_lists"), "seasons_count"), static_cast<int>(batch.cards.size()));
        batch.total = count;
        batch.next_offset = page * size < count ? offset + size : -1;
        co_return batch;
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Bilibili::artist_intro(std::string id) {
        auto body = co_await client.get("/x/space/wbi/acc/info", {{"mid", std::move(id)}}, true);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        std::vector<std::pair<std::string, std::string>> sections;
        if (auto sign = json::text(*data, "sign"); !sign.empty()) {
            sections.emplace_back("", std::move(sign));
        }
        co_return sections;
    }

    Task<Result<std::string>> Bilibili::aid_of(std::string id) {
        auto ref = split_id(id);
        if (!ref) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        if (!ref->aid.empty()) {
            co_return ref->aid;
        }
        if (!ref->bvid.empty()) {
            if (const auto it = aids_.find(ref->bvid); it != aids_.end()) {
                co_return it->second;
            }
        }
        auto detail = co_await track_detail(std::move(id));
        if (!detail) {
            co_return std::unexpected(detail.error());
        }
        if (detail->media.empty()) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        co_return detail->media;
    }

    Task<Result<CommentPage>> Bilibili::comments(Subject subject, std::string id, bool hot, int page, std::string) {
        if (subject != Subject::song) {
            co_return std::unexpected("This feature is not available on this platform");
        }
        auto aid = co_await aid_of(std::move(id));
        if (!aid) {
            co_return std::unexpected(aid.error());
        }
        auto body = co_await client.get("/x/v2/reply", {{"type", "1"}, {"oid", *aid}, {"sort", hot ? "1" : "0"}, {"pn", std::to_string(std::max(page, 1))}, {"ps", "20"}}, false);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return parse_replies(*data, client.get("mid"));
    }

    Task<Result<CommentPage>> Bilibili::comment_replies(Subject subject, std::string id, std::string root, int page, std::string) {
        if (subject != Subject::song) {
            co_return std::unexpected("This feature is not available on this platform");
        }
        auto aid = co_await aid_of(std::move(id));
        if (!aid) {
            co_return std::unexpected(aid.error());
        }
        auto body =
            co_await client.get("/x/v2/reply/reply", {{"type", "1"}, {"oid", *aid}, {"root", std::move(root)}, {"pn", std::to_string(std::max(page, 1))}, {"ps", "20"}}, false);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return parse_replies(*data, client.get("mid"));
    }

    Task<Result<void>> Bilibili::like_comment(Subject subject, std::string id, std::string comment, bool on) {
        if (subject != Subject::song) {
            co_return std::unexpected("This feature is not available on this platform");
        }
        const uint64_t gen = client.session_gen;
        auto aid = co_await aid_of(std::move(id));
        if (gen != client.session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!aid) {
            co_return std::unexpected(aid.error());
        }
        auto body = co_await client.post("/x/v2/reply/action", {{"oid", *aid}, {"type", "1"}, {"rpid", std::move(comment)}, {"action", on ? "1" : "0"}});
        if (gen != client.session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        co_return Result<void>{};
    }

    Task<Result<std::string>> Bilibili::post_comment(Subject subject, std::string id, std::string content, std::string reply, std::string root) {
        if (subject != Subject::song) {
            co_return std::unexpected("This feature is not available on this platform");
        }
        const uint64_t gen = client.session_gen;
        auto aid = co_await aid_of(std::move(id));
        if (gen != client.session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!aid) {
            co_return std::unexpected(aid.error());
        }
        Query form{{"oid", *aid}, {"type", "1"}, {"message", std::move(content)}, {"plat", "1"}};
        if (!reply.empty()) {
            form.emplace_back("parent", reply);
            form.emplace_back("root", root.empty() ? reply : root);
        }
        auto body = co_await client.post("/x/v2/reply/add", std::move(form));
        if (gen != client.session_gen) {
            co_return std::unexpected("Bilibili session changed; retry the action");
        }
        if (!body) {
            co_return std::unexpected(body.error());
        }
        auto data = data_of(std::move(*body));
        if (!data) {
            co_return std::unexpected(data.error());
        }
        auto rpid = json::text(*data, "rpid_str");
        if (rpid.empty()) {
            rpid = json::text(*data, "rpid");
        }
        if (rpid.empty()) {
            co_return std::unexpected("Bilibili returned an invalid response");
        }
        co_return rpid;
    }

} // namespace lyren::bili
