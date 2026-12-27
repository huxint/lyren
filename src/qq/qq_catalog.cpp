#include "qq/qq_internal.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <iterator>
#include <ranges>

#include "core/time.hpp"

namespace lyren::qq {

    using namespace detail;

    namespace {
        struct QDiss {
            Vec<QSong> songlist;
            int total_song_num = 0;
            struct Tag {
                Str name;
            };
            struct Creator {
                Str nick, encrypt_uin;
            };
            struct Info {
                uint64_t id = 0;
                Str title, picurl, picurl2, logo, desc, host_nick, encrypt_uin;
                std::optional<int64_t> listennum, ordernum;
                int songnum = 0;
                Vec<int> vec_tagid;
                Vec<std::string> vec_tagname;
                Vec<Tag> tag;
                std::optional<Creator> creator;
            };
            std::optional<Info> dirinfo;
        };
        struct QSongList {
            Vec<QSongInfo> songList;
            int totalNum = 0;
        };
        struct QTopDetail {
            struct Meta {
                Str title, frontPicUrl, mbFrontLogoUrl, intro;
                std::optional<int64_t> listenNum;
                int totalNum = 0;
            };
            std::optional<Meta> data;
            Vec<QSong> songInfoList;
        };
        struct QGridCreator {
            Str nick;
        };
        struct QGrid {
            uint64_t id = 0;
            Str title, picurl;
            std::optional<QGridCreator> creator;
        };
        struct QModule {
            Vec<QGrid> grids;
        };
        struct QRecommend {
            Vec<QModule> modules;
        };
        struct QTop {
            int topId = 0;
            Str title, frontPicUrl, updateTips;
        };
        struct QTopGroup {
            Vec<QTop> toplist;
        };
        struct QToplists {
            Vec<QTopGroup> group;
        };

        struct QAlbumBasic {
            Str albumMid, albumName, publishDate, desc;
            uint64_t albumID = 0;
        };
        struct QCompany {
            Str name;
        };
        struct QAlbumSinger {
            Str mid, name;
        };
        struct QAlbumSingers {
            Vec<QAlbumSinger> singerList;
        };
        struct QAlbumDetail {
            std::optional<QAlbumBasic> basicInfo;
            std::optional<QCompany> company;
            std::optional<QAlbumSingers> singer;
        };

        struct QSingerBasic {
            Str name;
        };
        struct QSingerEx {
            Str desc, foreign_name;
        };
        struct QSingerPic {
            Str pic;
        };
        struct QSingerEntry {
            std::optional<QSingerBasic> basic_info;
            std::optional<QSingerEx> ex_info;
            std::optional<QSingerPic> pic;
            Str wiki;
        };
        struct QSingerDetail {
            Vec<QSingerEntry> singer_list;
        };
        struct QAlbumEntry {
            Str albumMid, albumName, publishDate;
            int totalNum = 0;
        };
        struct QAlbumList {
            Vec<QAlbumEntry> albumList;
            int total = 0;
        };

        struct QReplied {
            Str Nick, Content;
        };
        struct QComment {
            Str Nick, Avatar, Content, SeqNo, CmId, RankScore, Pic, PicSize, EmoPic, EncryptUin;
            int64_t PubTime = 0;
            int PraiseNum = 0, ReplyCnt = 0, IsPraised = 0, IsSelf = 0;
            Vec<QReplied> RepliedComments;
        };
        struct QCommentList {
            Vec<QComment> Comments;
            int HasMore = 0, Total = 0;
        };
        struct QComments {
            std::optional<QCommentList> CommentList;
            int SubCode = 0;
        };
        struct QCommentPost {
            int SubCode = 0;
            Str Msg, AddedCmId, VerifyUrl;
        };
        struct QFeedMisc {
            Str dirid;
        };
        struct QFeedCard {
            Str id, title, sub_title, cover;
            int type = 0, jumptype = 0;
            std::optional<QFeedMisc> miscellany;
        };
        struct QFeedNiche {
            Vec<QFeedCard> v_card;
        };
        struct QFeedShelf {
            Vec<QFeedNiche> v_niche;
        };
        struct QFeed {
            Vec<QFeedShelf> v_shelf;
        };
        struct QAssetSongs {
            Vec<glz::raw_json_view> list; // only used while parse_playlist's reply is alive
            bool hasmore = false;
        };

        Result<std::vector<Track>> asset_tracks(const Vec<glz::raw_json_view> &songs) {
            std::vector<Track> out;
            if (!songs) {
                return out;
            }
            out.reserve(songs->size());
            for (size_t i = 0; i < songs->size(); ++i) {
                std::string_view json = (*songs)[i].str;
                std::string_view path = "direct";
                if (json.contains("\"songInfo\"")) {
                    if (auto view = glz::get_view_json<"/songInfo">(json)) {
                        json = {view->data(), view->size()};
                        path = "songInfo";
                    }
                }
                if (path == "direct" && json.contains("\"track\"")) {
                    if (auto view = glz::get_view_json<"/track">(json)) {
                        json = {view->data(), view->size()};
                        path = "track";
                    }
                }
                QSong s;
                if (auto e = glz::read<lax>(s, json)) {
                    log::warn("qq playlist item {} ({}): {} at byte {} ({} bytes)", i, path, glz::format_error(e.ec), e.count, json.size());
                    return std::unexpected("Could not parse QQ Music song details");
                }
                if (s.id == 0) {
                    log::warn("qq playlist item {} ({}): missing song id", i, path);
                    return std::unexpected("QQ Music returned incomplete song details");
                }
                out.push_back(track(s));
            }
            return out;
        }

        // Comment times use the day and year relative to today.
        std::string when(int64_t seconds, std::chrono::year_month_day today) {
            const auto a = local_calendar(std::chrono::seconds(seconds));
            if (a.date == today) {
                return std::format("{:%R}", a.time);
            }
            if (a.date.year() == today.year()) {
                return std::format("{}/{}", unsigned(a.date.month()), unsigned(a.date.day()));
            }
            return std::format("{}/{}/{}", int(a.date.year()), unsigned(a.date.month()), unsigned(a.date.day()));
        }

        // The text of the next <tag><![CDATA[…]]></tag> in s after at, moving at past it; at becomes npos when there is none.
        std::string cdata(std::string_view s, std::string_view tag, size_t &at) {
            std::string open = '<' + std::string(tag) + "><![CDATA[";
            size_t b = s.find(open, at), e = b == s.npos ? b : s.find("]]>", b);
            if (e == s.npos) {
                at = s.npos;
                return {};
            }
            b += open.size();
            at = e + 3;
            return std::string(s.substr(b, e - b));
        }

        PlaylistInfo playlist_detail(const QDiss::Info &d, bool owned) {
            PlaylistInfo info;
            info.title = d.title.value_or("");
            info.cover = first_nonempty({nonempty(d.picurl), nonempty(d.picurl2), nonempty(d.logo)});
            info.creator = d.creator && !d.creator->nick.value_or("").empty() ? *d.creator->nick : d.host_nick.value_or("");
            info.creator_id = d.creator && !d.creator->encrypt_uin.value_or("").empty() ? *d.creator->encrypt_uin : d.encrypt_uin.value_or("");
            info.about = trimmed(d.desc);
            if (d.tag && !d.tag->empty()) {
                info.tags.reserve(d.tag->size());
                for (const auto &t : *d.tag) {
                    if (auto name = trimmed(t.name); !name.empty()) {
                        info.tags.push_back(std::move(name));
                    }
                }
            } else if (d.vec_tagname) {
                info.tags.reserve(d.vec_tagname->size());
                for (const auto &t : *d.vec_tagname) {
                    if (auto name = trim(t); !name.empty()) {
                        info.tags.emplace_back(name);
                    }
                }
            }
            if (d.listennum) {
                info.play_count = std::max<int64_t>(0, *d.listennum);
            }
            if (d.ordernum) {
                info.subscribed_count = std::max<int64_t>(0, *d.ordernum);
            }
            info.count = d.songnum;
            info.collectable = !owned;
            return info;
        }

        std::string strip_br(std::string s) {
            for (size_t pos = 0; (pos = s.find("<br>", pos)) != s.npos;) {
                s.replace(pos, 4, "\n");
                ++pos;
            }
            return std::string(trim(s));
        }

        template <class Fn>
        void visit_feed_cards(const QFeed &d, Fn &&fn) {
            if (!d.v_shelf) {
                return;
            }
            for (const auto &shelf : *d.v_shelf) {
                if (!shelf.v_niche) {
                    continue;
                }
                for (const auto &niche : *shelf.v_niche) {
                    if (!niche.v_card) {
                        continue;
                    }
                    for (const auto &c : *niche.v_card) {
                        if (!fn(c)) {
                            return;
                        }
                    }
                }
            }
        }

        std::pair<int, std::string> comment_target(Subject subject, std::string id) {
            if (id.starts_with(top_prefix)) {
                return {4, id.substr(top_prefix.size())};
            }
            return {subject == Subject::song ? 1 : subject == Subject::album ? 2 : 3, std::move(id)};
        }
    } // namespace

    Result<PlaylistPage> parse_playlist(const Reply &reply) {
        return parse_data<QAssetSongs>(reply).and_then([&](auto d) -> Result<PlaylistPage> {
            return asset_tracks(d.list).transform([&](auto tracks) -> PlaylistPage {
                return PlaylistPage{std::move(tracks), d.hasmore};
            });
        });
    }

    Task<Result<PlaylistInfo>> Qq::playlist(Card card) {
        if (card.id.starts_with("dir:")) {
            const auto directory = co_await ok(directory_id(card.id));
            const std::string uin_json = glz::write_json(client.get("musicid")).value();
            const Reply reply = co_await client.call(
                {{"music.musicasset.PlaylistDetailRead", "GetUniformSongDetailInfo",
                  std::format(R"({{"uin":{},"dirid":{},"bPaged":true,"offset":0,"size":100}})", uin_json, directory)},
                 {"music.srfDissInfo.aiDissInfo", "uniform_get_Dissinfo", std::format(R"({{"dirid":{},"optype":3,"tag":1,"userinfo":1,"pic_dpi":300}})", directory)}});
            auto first = co_await ok(parse<Two<QAssetSongs, QDiss>>(reply));
            auto page0 = co_await ok(take_data(first.req_0).and_then([](auto d) {
                return asset_tracks(d.list).transform([more = d.hasmore](auto songs) {
                    return PlaylistPage{std::move(songs), more};
                });
            }));
            PlaylistInfo info;
            if (auto meta = take_data(first.req_1); meta && meta->dirinfo) {
                info = playlist_detail(*meta->dirinfo, true);
            }
            info.collectable = false;
            info.tracks = std::move(page0.tracks);
            bool more = !info.tracks.empty() && page0.more;
            for (int offset = static_cast<int>(info.tracks.size()), page_n = 0; more && page_n < 100; ++page_n) {
                auto page = co_await ok(
                    parse_playlist(co_await client.call({{"music.musicasset.PlaylistDetailRead", "GetUniformSongDetailInfo",
                                                          std::format(R"({{"uin":{},"dirid":{},"bPaged":true,"offset":{},"size":100}})", uin_json, directory, offset)}})));
                more = !page.tracks.empty() && page.more;
                offset += static_cast<int>(page.tracks.size());
                info.tracks.append_range(std::views::as_rvalue(page.tracks));
            }
            if (info.cover.empty()) {
                info.cover = std::string(first_track_cover(info.tracks));
            }
            info.count = std::max(info.count, static_cast<int>(info.tracks.size()));
            co_return info;
        }
        if (card.id.starts_with(top_prefix)) {
            co_return parse_data<QTopDetail>(
                co_await client.call({{"music.musicToplist.Toplist", "GetDetail", std::format(R"({{"topId":{},"num":300}})", card.id.substr(top_prefix.size()))}}))
                .transform([&](auto d) -> PlaylistInfo {
                    PlaylistInfo info{.collectable = false, .tracks = tracks_of(d.songInfoList)};
                    if (d.data) {
                        info.title = d.data->title.value_or("");
                        info.cover = first_nonempty({nonempty(d.data->frontPicUrl), nonempty(d.data->mbFrontLogoUrl)});
                        if (d.data->intro) {
                            info.about = strip_br(*d.data->intro);
                        }
                        if (d.data->listenNum) {
                            info.play_count = std::max<int64_t>(0, *d.data->listenNum);
                        }
                        info.count = std::max(d.data->totalNum, static_cast<int>(info.tracks.size()));
                    } else {
                        info.count = static_cast<int>(info.tracks.size());
                    }
                    if (info.cover.empty()) {
                        info.cover = std::string(first_track_cover(info.tracks));
                    }
                    return info;
                });
        }
        PlaylistInfo info;
        bool more = true, has_meta = false;
        for (int begin = 0; more;) {
            auto d =
                co_await ok(parse_data<QDiss>(co_await client.call({{"music.srfDissInfo.aiDissInfo", "uniform_get_Dissinfo",
                                                                     std::format(R"({{"disstid":{},"userinfo":1,"tag":1,"song_begin":{},"song_num":1000}})", card.id, begin)}})));
            if (!has_meta && d.dirinfo) {
                info = playlist_detail(*d.dirinfo, card.owned);
                has_meta = true;
            }
            auto part = tracks_of(d.songlist);
            begin += static_cast<int>(part.size());
            more = !part.empty() && begin < d.total_song_num;
            info.tracks.append_range(std::views::as_rvalue(part));
        }
        if (info.cover.empty()) {
            info.cover = std::string(first_track_cover(info.tracks));
        }
        info.count = std::max(info.count, static_cast<int>(info.tracks.size()));
        co_return info;
    }

    Task<Result<std::vector<Track>>> Qq::tracks(Card card) {
        if (card.kind == CardKind::album) {
            co_return (co_await album(card.id)).transform([&](auto a) -> std::vector<Track> {
                return std::move(a.tracks);
            });
        }
        if (card.kind == CardKind::artist) {
            co_return (co_await artist_songs(card.id, 0)).transform([&](auto b) -> std::vector<Track> {
                return std::move(b.tracks);
            });
        }
        co_return (co_await playlist(std::move(card))).transform([](PlaylistInfo r) {
            return std::move(r.tracks);
        });
    }

    Task<Result<std::vector<Card>>> Qq::recommended_playlists() {
        co_return parse_data<QRecommend>(co_await client.call({{"playlist.HotRecommendServer", "get_new_hot_recommend", R"({"cmd":0,"page":0,"daily_page":0,"size":30})"}}))
            .transform([&](auto d) -> std::vector<Card> {
                std::vector<Card> out;
                if (d.modules) {
                    for (const auto &m : *d.modules) {
                        if (m.grids) {
                            for (const auto &g : *m.grids) {
                                out.push_back({.kind = CardKind::playlist,
                                               .source = Source::qq,
                                               .id = std::to_string(g.id),
                                               .title = g.title.value_or(""),
                                               .subtitle = g.creator ? g.creator->nick.value_or("") : "",
                                               .cover = g.picurl.value_or(""),
                                               .collectable = true});
                            }
                        }
                    }
                }
                return out;
            });
    }

    Result<std::string> parse_daily_song_playlist(const Reply &reply) {
        return parse_data<QFeed>(reply).and_then([](const QFeed &d) -> Result<std::string> {
            std::string found;
            visit_feed_cards(d, [&](const QFeedCard &c) {
                if (c.type != 500 || c.jumptype != 10014 || !c.miscellany || nonempty(c.miscellany->dirid) != "202") {
                    return true;
                }
                if (const auto id = nonempty(c.id); !id.empty() && id != "0") {
                    found = std::string(id);
                }
                return false;
            });
            if (found.empty()) {
                return std::unexpected("Sign in to QQ Music and try again");
            }
            return found;
        });
    }

    Result<std::vector<Card>> parse_daily_playlists(const Reply &reply) {
        return parse_data<QFeed>(reply).transform([](auto d) -> std::vector<Card> {
            std::vector<Card> out;
            StringHashSet seen;
            visit_feed_cards(d, [&](const QFeedCard &c) {
                const auto id = nonempty(c.id);
                // type 500 with jumptype 10014 identifies playable public playlists (virtual collections use 3003; dirid 202 is daily songs).
                if (c.type == 500 && c.jumptype == 10014 && !id.empty() && id != "0" && !(c.miscellany && nonempty(c.miscellany->dirid) == "202") &&
                    seen.insert(std::string(id)).second) {
                    out.push_back({.kind = CardKind::playlist,
                                   .source = Source::qq,
                                   .id = std::string(id),
                                   .title = std::string(nonempty(c.title)),
                                   .subtitle = std::string(nonempty(c.sub_title)),
                                   .cover = std::string(nonempty(c.cover)),
                                   .collectable = true});
                }
                return true;
            });
            return out;
        });
    }

    Task<Result<std::vector<Track>>> Qq::daily_songs() {
        auto id = co_await ok(parse_daily_song_playlist(
            co_await client.call({{"music.recommend.RecommendFeed", "get_recommend_feed", R"({"direction":0,"page":1,"v_cache":[],"v_uniq":[],"s_num":0})"}})));
        co_return co_await tracks({.source = Source::qq, .id = std::move(id)});
    }

    Task<Result<std::vector<Card>>> Qq::daily_playlists() {
        co_return parse_daily_playlists(
            co_await client.call({{"music.recommend.RecommendFeed", "get_recommend_feed", R"({"direction":0,"page":1,"v_cache":[],"v_uniq":[],"s_num":0})"}}));
    }

    Task<Result<std::vector<Card>>> Qq::toplists() {
        co_return parse_data<QToplists>(co_await client.call({{"music.musicToplist.Toplist", "GetAll", "{}"}})).transform([&](auto d) -> std::vector<Card> {
            std::vector<Card> out;
            if (d.group) {
                for (const auto &g : *d.group) {
                    if (g.toplist) {
                        for (const auto &t : *g.toplist) {
                            out.push_back({.kind = CardKind::playlist,
                                           .source = Source::qq,
                                           .id = top_prefix + std::to_string(t.topId),
                                           .title = t.title.value_or(""),
                                           .subtitle = t.updateTips.value_or(""),
                                           .cover = t.frontPicUrl.value_or("")});
                        }
                    }
                }
            }
            return out;
        });
    }

    Task<Result<AlbumInfo>> Qq::album(std::string mid) {
        if (mid.empty()) {
            co_return std::unexpected("Invalid album ID");
        }
        const bool numeric = std::ranges::all_of(mid, [](unsigned char c) {
            return c >= '0' && c <= '9';
        });
        const std::string key_field = numeric ? std::format(R"("albumID":{})", mid) : std::format(R"("albumMid":{})", glz::write_json(mid).value());
        int total_songs = 0, fetched = 0;
        auto result = parse<Two<QAlbumDetail, QSongList>>(
                          co_await client.call({{"music.musichallAlbum.AlbumInfoServer", "GetAlbumDetail", std::format("{{{}}}", key_field)},
                                                {"music.musichallAlbum.AlbumSongList", "GetAlbumSongList", std::format(R"({{{},"begin":0,"num":500,"order":2}})", key_field)}}))
                          .and_then([&](Two<QAlbumDetail, QSongList> r) {
                              return take_data(r.req_0).and_then([&](const QAlbumDetail &a) {
                                  return take_data(r.req_1).transform([&](const QSongList &s) {
                                      total_songs = s.totalNum;
                                      fetched = s.songList ? static_cast<int>(s.songList->size()) : 0;
                                      AlbumInfo out{.tracks = tracks_of(s.songList)};
                                      if (a.singer && a.singer->singerList) {
                                          for (const auto &x : *a.singer->singerList) {
                                              out.artist += (out.artist.empty() ? "" : " / ") + x.name.value_or("");
                                          }
                                          if (!a.singer->singerList->empty()) {
                                              out.artist_id = a.singer->singerList->front().mid.value_or("");
                                          }
                                      }
                                      if (a.basicInfo) {
                                          out.id = a.basicInfo->albumMid.value_or("");
                                          out.title = a.basicInfo->albumName.value_or("");
                                          out.date = a.basicInfo->publishDate.value_or("");
                                          out.about = trimmed(a.basicInfo->desc);
                                          out.thread = std::to_string(a.basicInfo->albumID);
                                      }
                                      if (out.id.empty()) {
                                          out.id = !numeric ? mid : (!out.tracks.empty() && !out.tracks.front().album_id.empty() ? out.tracks.front().album_id : mid);
                                      }
                                      if (!out.id.empty() && !std::ranges::all_of(out.id, [](unsigned char c) {
                                              return c >= '0' && c <= '9';
                                          })) {
                                          out.cover = photo(2, out.id);
                                      } else if (!out.tracks.empty()) {
                                          out.cover = out.tracks.front().cover;
                                      }
                                      if (a.company) {
                                          out.company = a.company->name.value_or("");
                                      }
                                      return out;
                                  });
                              });
                          });
        for (int page_n = 0; result && fetched > 0 && fetched < total_songs && page_n < 100; ++page_n) {
            const std::string page_key = !result->id.empty() && !std::ranges::all_of(result->id,
                                                                                     [](unsigned char c) {
                                                                                         return c >= '0' && c <= '9';
                                                                                     })
                                             ? std::format(R"("albumMid":{})", glz::write_json(result->id).value())
                                             : key_field;
            auto page = co_await ok(parse_data<QSongList>(
                co_await client.call({{"music.musichallAlbum.AlbumSongList", "GetAlbumSongList", std::format(R"({{{},"begin":{},"num":500,"order":2}})", page_key, fetched)}})));
            if (!page.songList || page.songList->empty()) {
                break;
            }
            fetched += static_cast<int>(page.songList->size());
            total_songs = std::max(total_songs, page.totalNum);
            auto part = tracks_of(page.songList);
            result->tracks.insert(result->tracks.end(), std::make_move_iterator(part.begin()), std::make_move_iterator(part.end()));
        }
        co_return result;
    }

    Task<Result<ArtistInfo>> Qq::artist(std::string mid) {
        const std::string mid_json = glz::write_json(mid).value();
        // The details have no counts; the first entry of each list brings its total.
        co_return parse<Three<QSingerDetail, QSongList, QAlbumList>>(
            co_await client.call({{"music.musichallSinger.SingerInfoInter", "GetSingerDetail",
                                   std::format(R"({{"singer_mids":[{}],"pic":1,"group_singer":0,"wiki_singer":0,"ex_singer":1}})", mid_json)},
                                  {"music.musichallSong.SongListInter", "GetSingerSongList", std::format(R"({{"singerMid":{},"begin":0,"num":1,"order":1}})", mid_json)},
                                  {"music.musichallAlbum.AlbumListServer", "GetAlbumList", std::format(R"({{"singerMid":{},"order":0,"begin":0,"num":1}})", mid_json)}}))
            .and_then([&](Three<QSingerDetail, QSongList, QAlbumList> r) {
                return take_data(r.req_0).and_then([&](const QSingerDetail &d) -> Result<ArtistInfo> {
                    if (!d.singer_list || d.singer_list->empty()) {
                        return std::unexpected("Artist not found");
                    }
                    const QSingerEntry &e = d.singer_list->front();
                    ArtistInfo out{.name = e.basic_info ? e.basic_info->name.value_or("") : ""};
                    if (e.ex_info) {
                        out.alias = e.ex_info->foreign_name.value_or("");
                    }
                    out.avatar = e.pic ? nonempty_or(e.pic->pic,
                                                     [&] {
                                                         return photo(1, mid);
                                                     })
                                       : photo(1, mid);
                    if (auto s = take_data(r.req_1)) {
                        out.songs = s->totalNum;
                    }
                    if (auto a = take_data(r.req_2)) {
                        out.albums = a->total;
                    }
                    return out;
                });
            });
    }

    Task<Result<Batch>> Qq::artist_songs(std::string mid, int offset, bool newest) {
        co_return parse_data<QSongList>(
            co_await client.call({{"music.musichallSong.SongListInter", "GetSingerSongList",
                                   std::format(R"({{"singerMid":{},"begin":{},"num":100,"order":{}}})", glz::write_json(mid).value(), offset, newest ? 0 : 1)}}))
            .transform([&](auto d) -> Batch {
                return Batch{.tracks = tracks_of(d.songList), .total = d.totalNum, .next_offset = offset + 100 < d.totalNum ? offset + 100 : -1};
            });
    }

    Task<Result<Batch>> Qq::artist_albums(std::string mid, int offset) {
        co_return parse_data<QAlbumList>(co_await client.call({{"music.musichallAlbum.AlbumListServer", "GetAlbumList",
                                                                std::format(R"({{"singerMid":{},"order":0,"begin":{},"num":30}})", glz::write_json(mid).value(), offset)}}))
            .transform([&](auto d) -> Batch {
                Batch out{.total = d.total};
                out.next_offset = offset + 30 < d.total ? offset + 30 : -1;
                if (d.albumList) {
                    for (const auto &a : *d.albumList) {
                        out.cards.push_back(album_card(a.albumMid.value_or(""), a.albumName.value_or(""), a.publishDate.value_or(""), a.totalNum));
                    }
                }
                return out;
            });
    }

    Task<Result<std::vector<std::pair<std::string, std::string>>>> Qq::artist_intro(std::string mid) {
        co_return parse_data<QSingerDetail>(
            co_await client.call({{"music.musichallSinger.SingerInfoInter", "GetSingerDetail",
                                   std::format(R"({{"singer_mids":[{}],"pic":0,"group_singer":0,"wiki_singer":1,"ex_singer":1}})", glz::write_json(mid).value())}}))
            .transform([&](auto d) -> std::vector<std::pair<std::string, std::string>> {
                std::vector<std::pair<std::string, std::string>> out;
                if (!d.singer_list || d.singer_list->empty()) {
                    return out;
                }
                const QSingerEntry &e = d.singer_list->front();
                // The wiki: <desc> is the summary, <basic> short facts, <other> headed sections; all in CDATA.
                std::string wiki = e.wiki.value_or("");
                size_t at = 0;
                std::string summary = cdata(wiki, "desc", at);
                if (summary.empty() && e.ex_info) {
                    summary = e.ex_info->desc.value_or("");
                }
                if (!trimmed(summary).empty()) {
                    out.emplace_back("", trimmed(summary));
                }
                for (std::string_view block : {"basic", "other"}) {
                    size_t b = wiki.find('<' + std::string(block) + '>'), end = wiki.find("</" + std::string(block) + '>');
                    if (b == wiki.npos || end == wiki.npos) {
                        continue;
                    }
                    std::string_view items = std::string_view(wiki).substr(b, end - b);
                    std::string facts;
                    for (size_t i = 0; i != items.npos;) {
                        std::string key = cdata(items, "key", i);
                        if (i == items.npos) {
                            break;
                        }
                        std::string value = trimmed(cdata(items, "value", i));
                        if (block == "basic") {
                            std::format_to(std::back_inserter(facts), "{}{}: {}", facts.empty() ? "" : "\n", key, value);
                        } else if (!value.empty()) {
                            out.emplace_back(std::move(key), std::move(value));
                        }
                    }
                    if (!facts.empty()) {
                        out.emplace_back(lyren::tr("Basic information"), std::move(facts));
                    }
                }
                return out;
            });
    }

    Task<Result<CommentPage>> Qq::comments(Subject subject, std::string id, bool hot, int page, std::string cursor) {
        auto [biz, biz_id] = comment_target(subject, std::move(id));
        std::string common = std::format(R"("BizType":{},"BizId":{},"LastCommentSeqNo":{},"PageSize":20,"PageNum":{})", biz, glz::write_json(biz_id).value(),
                                         glz::write_json(glz::escape_bytes_t{cursor}).value(), page - 1);
        Rpc rpc{"music.globalComment.CommentReadServer", hot ? "GetHotCommentList" : "GetNewCommentList",
                hot ? std::format(R"({{{},"HotType":1,"WithAirborne":0}})", common) : std::format(R"({{{},"FromCommentId":"","WithHot":0}})", common)};
        co_return parse_comments(co_await client.call({rpc}));
    }

    Result<CommentPage> parse_comments(const Reply &reply, bool replies) {
        return parse_data<QComments>(reply).and_then([&](auto d) -> Result<CommentPage> {
            if (d.SubCode != 0) {
                return std::unexpected(lyren::trf("QQ Music comments failed ({})", d.SubCode));
            }
            CommentPage out;
            if (!d.CommentList) {
                return std::unexpected("QQ Music returned no comment list");
            }
            const QCommentList &l = *d.CommentList;
            out.total = l.Total;
            out.more = l.HasMore != 0;
            if (l.Comments) {
                const auto today = local_calendar().date;
                for (const auto &c : *l.Comments) {
                    if (!c.CmId || c.CmId->empty()) {
                        return std::unexpected("QQ Music returned a comment without an ID");
                    }
                    Comment &m = out.comments.emplace_back();
                    m.user = c.Nick.value_or("");
                    m.avatar = c.Avatar.value_or("");
                    m.user_id = c.EncryptUin.value_or("");
                    m.text = trimmed(c.Content);
                    // The text holds a marker where the sticker or picture goes; the picture is drawn instead.
                    for (auto [url, marker] : {std::pair{&c.EmoPic, std::string_view("[表情]")}, std::pair{&c.Pic, std::string_view("[图片]")}}) {
                        if (url->value_or("").empty()) {
                            continue;
                        }
                        m.image = **url;
                        m.sticker = url == &c.EmoPic;
                        if (size_t at = m.text.rfind(marker); at != std::string::npos) {
                            m.text = trimmed(m.text.erase(at, marker.size()));
                        }
                    }
                    if (std::string size = c.PicSize.value_or(""); !m.sticker && size.contains('x')) {
                        std::from_chars(size.data(), size.data() + size.find('x'), m.image_w);
                        std::from_chars(size.data() + size.find('x') + 1, size.data() + size.size(), m.image_h);
                    }
                    m.time = when(c.PubTime, today);
                    m.likes = c.PraiseNum;
                    m.id = *c.CmId;
                    m.replies = c.ReplyCnt;
                    m.liked = c.IsPraised != 0;
                    m.owned = c.IsSelf != 0;
                    if (c.RepliedComments && !c.RepliedComments->empty()) {
                        m.reply_user = c.RepliedComments->front().Nick.value_or("");
                        m.reply = trimmed(c.RepliedComments->front().Content);
                    }
                }
                if (!l.Comments->empty()) {
                    const auto &last = l.Comments->back();
                    if (out.more && (!last.SeqNo || last.SeqNo->empty() || (replies && !last.RankScore))) {
                        return std::unexpected("QQ Music returned no comment pagination cursor");
                    }
                    out.cursor = replies ? glz::write_json(std::array{last.SeqNo.value_or(""), last.RankScore.value_or("")}).value() : last.SeqNo.value_or("");
                }
            }
            return out;
        });
    }

    Task<Result<CommentPage>> Qq::comment_replies(Subject, std::string, std::string root, int page, std::string cursor) {
        std::array<std::string, 2> continuation;
        if (!cursor.empty()) {
            static_cast<void>(glz::read_json(continuation, cursor));
        }
        std::string param =
            std::format(R"({{"RootCmId":{},"LastCommentSeqNo":{},"LastRankScore":{},"PageSize":10,"RankType":0,"PageNum":{}}})", glz::write_json(glz::escape_bytes_t{root}).value(),
                        glz::write_json(glz::escape_bytes_t{continuation[0]}).value(), glz::write_json(glz::escape_bytes_t{continuation[1]}).value(), page - 1);
        co_return parse_comments(co_await client.call({{"music.globalComment.CommentReadServer", "GetReplyCommentList", std::move(param)}}), true);
    }

    Result<void> parse_comment_like(const Reply &reply) {
        return parse<One<glz::raw_json>>(reply).and_then([&](auto r) -> Result<void> {
            if (!r.req_0) {
                return std::unexpected("QQ Music returned no comment operation result");
            }
            if (r.req_0->code == 2001) {
                return std::unexpected("Sign in to QQ Music and try again");
            }
            if (r.req_0->code != 0) {
                return std::unexpected(lyren::trf("QQ Music comment operation failed ({})", r.req_0->code));
            }
            return {};
        });
    }

    Task<Result<void>> Qq::like_comment(Subject, std::string, std::string id, bool on) {
        std::string param =
            std::format(R"({{"comment_id":{},"type":{},"uin":{}}})", glz::write_json(glz::escape_bytes_t{id}).value(), on ? 3 : 4, glz::write_json(client.get("musicid")).value());
        co_return parse_comment_like(co_await client.call({{"GlobalComment.GlobalCommentWriteServer", "UpdateHotComment", std::move(param)}}, Comm::app, net::Retry::never));
    }

    static Result<QCommentPost> comment_written(const Reply &reply) {
        return parse_data<QCommentPost>(reply).and_then([&](auto d) -> Result<QCommentPost> {
            if (d.VerifyUrl && !d.VerifyUrl->empty()) {
                return std::unexpected("Complete verification in QQ Music before commenting");
            }
            if (d.SubCode != 0) {
                return std::unexpected(d.Msg && !d.Msg->empty() ? *d.Msg : lyren::trf("QQ Music comment operation failed ({})", d.SubCode));
            }
            return d;
        });
    }

    Result<std::string> parse_comment_post(const Reply &reply) {
        return comment_written(reply).and_then([&](auto d) -> Result<std::string> {
            if (!d.AddedCmId || d.AddedCmId->empty()) {
                return std::unexpected("QQ Music returned no posted comment ID");
            }
            return *d.AddedCmId;
        });
    }

    Task<Result<std::string>> Qq::post_comment(Subject subject, std::string id, std::string content, std::string reply, std::string) {
        auto [biz, biz_id] = comment_target(subject, std::move(id));
        std::string param = std::format(R"({{"BizType":{},"BizId":{},"Content":{})", biz, glz::write_json(biz_id).value(), glz::write_json(glz::escape_bytes_t{content}).value());
        if (!reply.empty()) {
            param += std::format(R"(,"RepliedCmId":{})", glz::write_json(glz::escape_bytes_t{reply}).value());
        }
        param += '}';
        co_return parse_comment_post(co_await client.call({{"music.globalComment.CommentWriteServer", "AddComment", std::move(param)}}, Comm::app, net::Retry::never));
    }

    Result<void> parse_comment_delete(const Reply &reply) {
        return comment_written(reply).transform([](const auto &) {});
    }

    Task<Result<void>> Qq::delete_comment(Subject, std::string, std::string id) {
        auto param = std::format(R"({{"CommentId":{}}})", glz::write_json(glz::escape_bytes_t{id}).value());
        co_return parse_comment_delete(co_await client.call({{"music.globalComment.CommentWriteServer", "DelComment", std::move(param)}}, Comm::app, net::Retry::never));
    }

} // namespace lyren::qq
