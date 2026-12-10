#include <ogg/ogg.h>
#include <opus/opus_multistream.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "audio/decoder.hpp"
#include "audio/spool.hpp"
#include "audio/ogg.hpp"

namespace lyren::audio {

    namespace {

        constexpr uint32_t opus_rate = 48000;
        constexpr size_t max_opus_frame = 5760; // 120 ms at 48 kHz
        constexpr uint64_t seek_preroll = 3840; // 80 ms at 48 kHz (RFC 7845 section 4.6)
        constexpr uint64_t tail_scan_bytes = 65536;
        constexpr uint64_t small_chain_scan_limit = 256 * 1024;

        uint16_t u16_le(const uint8_t *p) {
            return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
        }

        int16_t i16_le(const uint8_t *p) {
            return static_cast<int16_t>(u16_le(p));
        }

        // True when no Ogg packet continues from `og` onto a subsequent page (RFC 3533 section 6).
        bool page_ends_packet(const ogg_page &og) {
            if (og.header_len < 27) {
                return false;
            }
            const uint8_t nseg = og.header[26];
            if (og.header_len < 27 + static_cast<long>(nseg)) {
                return false;
            }
            return nseg == 0 || og.header[26 + nseg] < 255;
        }

        struct SyncGuard {
            ogg_sync_state oy{};
            SyncGuard() {
                ogg_sync_init(&oy);
            }
            ~SyncGuard() {
                ogg_sync_clear(&oy);
            }
            SyncGuard(const SyncGuard &) = delete;
            SyncGuard &operator=(const SyncGuard &) = delete;
        };

        struct StreamGuard {
            ogg_stream_state os{};
            explicit StreamGuard(int serialno) {
                ogg_stream_init(&os, serialno);
            }
            ~StreamGuard() {
                ogg_stream_clear(&os);
            }
            StreamGuard(const StreamGuard &) = delete;
            StreamGuard &operator=(const StreamGuard &) = delete;
        };

        class Opus final : public Decoder {
        public:
            explicit Opus(Spool &s)
            : spool_(s) {}

            bool open() {
                Segment seg{};
                if (!parse_segment_headers(true, seg)) {
                    return false;
                }
                const uint64_t file_size = spool_.size();

                // Fast path for single-stream files: probe first audio page and the tail window.
                std::optional<TailInfo> tail;
                if (file_size > seg.audio_start + small_chain_scan_limit) {
                    const auto probe = scan_tail(seg, file_size);
                    if (probe.last_granule > 0 && !probe.has_other_serial && !probe.has_later_bos) {
                        tail = probe;
                    }
                }
                for (;;) {
                    scan_audio_pages(seg, tail.has_value());
                    if (tail) {
                        seg.end_granule = tail->last_granule;
                        seg.audio_end = tail->saw_eos ? tail->eos_end_offset : file_size;
                    } else if (!seg.has_eos) {
                        seg.audio_end = file_size;
                    }
                    seg.pcm_offset = length;
                    length += seg.end_granule - std::min(seg.end_granule, seg.base_granule + seg.pre_skip);
                    segments_.push_back(seg);
                    if (tail || !seg.has_eos) {
                        break;
                    }
                    ogg_page og{};
                    if (!next_bos(og)) {
                        break;
                    }
                    seg = {};
                    if (!parse_segment_headers(false, seg, &og)) {
                        // Sequential decoding reports any incompatible trailing link when playback reaches it.
                        error.clear();
                        break;
                    }
                }
                if (!activate_segment(0, segments_[0].audio_start, segments_[0].base_granule, segments_[0].pre_skip)) {
                    return false;
                }
                pcm_.resize(max_opus_frame * format.channels);
                codec = "opus";
                return true;
            }

            size_t read(float *out, size_t frames) override {
                if (!error.empty() || frames == 0) {
                    return 0;
                }
                const size_t ch = format.channels;
                size_t done = 0;

                while (done < frames) {
                    if (head_ == end_ && !decode_packet()) {
                        break;
                    }
                    const size_t take = std::min(frames - done, end_ - head_);
                    std::copy_n(pcm_.data() + head_ * ch, take * ch, out + done * ch);
                    head_ += take;
                    done += take;
                }
                return done;
            }

            bool seek(uint64_t frame) override {
                if (length > 0 && frame > length) {
                    return false;
                }
                const auto &seg = *std::prev(std::ranges::upper_bound(segments_, frame, {}, &Segment::pcm_offset));
                const size_t seg_idx = static_cast<size_t>(&seg - segments_.data());
                const uint64_t local_frame = frame - seg.pcm_offset;
                if (local_frame > std::numeric_limits<uint64_t>::max() - seg.base_granule - seg.pre_skip) {
                    return false;
                }
                const uint64_t target = seg.base_granule + seg.pre_skip + local_frame;
                const uint64_t preroll = target > seg.base_granule + seek_preroll ? target - seek_preroll : seg.base_granule;

                error.clear();
                head_ = end_ = 0;

                uint64_t best_off = seg.audio_start;
                uint64_t best_granule = seg.base_granule;

                if (preroll > seg.base_granule && seg.audio_end > seg.audio_start) {
                    // Interpolated bisection in [seg.audio_start, seg.audio_end] to minimize remote Range restarts.
                    SyncGuard sg;
                    uint64_t lo = seg.audio_start, hi = seg.audio_end;
                    uint64_t lo_g = seg.base_granule, hi_g = seg.end_granule;
                    while (hi - lo > 4096) {
                        uint64_t probe_off = lo + (hi - lo) / 2;
                        if (hi_g > lo_g && preroll > lo_g && preroll < hi_g) {
                            const double frac = static_cast<double>(preroll - lo_g) / static_cast<double>(hi_g - lo_g);
                            const uint64_t interp = lo + static_cast<uint64_t>(frac * static_cast<double>(hi - lo));
                            const uint64_t margin = std::max<uint64_t>(4096, (hi - lo) / 8);
                            if (lo + margin < hi - margin) {
                                probe_off = std::clamp(interp, lo + margin, hi - margin);
                            }
                        }
                        ogg_sync_reset(&sg.oy);
                        const auto found = find_clean_page_in_range(sg.oy, probe_off, hi, seg.serialno);
                        if (!found) {
                            hi = probe_off;
                            continue;
                        }
                        if (found->granule <= preroll) {
                            best_off = found->end_off;
                            best_granule = found->granule;
                            lo = found->end_off;
                            lo_g = found->granule;
                        } else {
                            hi = probe_off;
                            hi_g = std::min(hi_g, found->granule);
                        }
                    }
                    // Linearly refine from `lo` until passing `preroll`, accepting only pages that end cleanly on a packet boundary.
                    ogg_sync_reset(&sg.oy);
                    uint64_t cur = lo;
                    uint64_t page_off = lo;
                    ogg_page og{};
                    while (read_page_from(sg.oy, cur, page_off, seg.audio_end, og)) {
                        if (ogg_page_serialno(&og) != seg.serialno) {
                            continue;
                        }
                        const int64_t gp = ogg_page_granulepos(&og);
                        if (gp < 0) {
                            continue;
                        }
                        if (static_cast<uint64_t>(gp) <= preroll) {
                            if (page_ends_packet(og)) {
                                best_off = page_off;
                                best_granule = static_cast<uint64_t>(gp);
                            }
                        } else {
                            break;
                        }
                    }
                }

                return activate_segment(seg_idx, best_off, best_granule, target - best_granule);
            }

        private:
            struct Segment {
                int serialno = 0;
                uint64_t head_offset = 0;
                uint64_t audio_start = 0;
                uint64_t audio_end = 0;
                uint64_t base_granule = 0;
                uint64_t end_granule = 0;
                uint64_t pcm_offset = 0;
                uint16_t pre_skip = 0;
                int16_t output_gain = 0;
                int streams = 0;
                int coupled = 0;
                std::array<unsigned char, 8> mapping{};
                bool has_eos = false;
            };

            struct PageInfo {
                uint64_t end_off = 0;
                uint64_t granule = 0;
            };

            struct TailInfo {
                uint64_t last_granule = 0;
                uint64_t eos_end_offset = 0;
                bool saw_eos = false;
                bool has_other_serial = false;
                bool has_later_bos = false;
            };

            void reset_sync_at(uint64_t off) {
                ogg_sync_reset(&sync_.oy);
                read_pos_ = off;
                sync_offset_ = off;
            }

            bool read_page_from(ogg_sync_state &oy, uint64_t &read_pos, uint64_t &sync_off, uint64_t limit, ogg_page &og) {
                for (;;) {
                    const long ret = ogg_sync_pageseek(&oy, &og);
                    if (ret > 0) {
                        sync_off += static_cast<uint64_t>(ret);
                        return true;
                    }
                    if (ret < 0) {
                        sync_off += static_cast<uint64_t>(-ret);
                        continue;
                    }
                    if (read_pos >= limit) {
                        return false;
                    }
                    const size_t chunk = static_cast<size_t>(std::min<uint64_t>(4096, limit - read_pos));
                    char *dst = ogg_sync_buffer(&oy, static_cast<long>(chunk));
                    if (!dst) {
                        return false;
                    }
                    const size_t got = spool_.read(read_pos, dst, chunk);
                    if (got == 0) {
                        return false;
                    }
                    read_pos += got;
                    ogg_sync_wrote(&oy, static_cast<long>(got));
                }
            }

            bool next_page(ogg_page &og) {
                return read_page_from(sync_.oy, read_pos_, sync_offset_, std::numeric_limits<uint64_t>::max(), og);
            }

            bool next_bos(ogg_page &og) {
                while (next_page(og)) {
                    if (ogg_page_bos(&og)) {
                        return true;
                    }
                }
                return false;
            }

            bool parse_opus_head(const ogg_packet &op, bool initial, Segment &seg) {
                if (op.bytes < 19 || std::string_view(reinterpret_cast<const char *>(op.packet), 8) != "OpusHead") {
                    return false;
                }
                const auto *p = reinterpret_cast<const uint8_t *>(op.packet);
                if ((p[8] & 0xf0u) != 0) {
                    return false;
                }
                const uint32_t channels = p[9];
                if (channels == 0 || channels > seg.mapping.size()) {
                    return false;
                }
                if (!initial && channels != format.channels) {
                    error = "opus stream channel count changed";
                    return false;
                }
                seg.pre_skip = u16_le(p + 10);
                seg.output_gain = i16_le(p + 16);
                const uint8_t family = p[18];

                seg.mapping.fill(0);
                if (family == 0) {
                    if (channels > 2) {
                        return false;
                    }
                    seg.streams = 1;
                    seg.coupled = channels == 2 ? 1 : 0;
                    seg.mapping[0] = 0;
                    seg.mapping[1] = 1;
                } else if (family == 1) {
                    if (op.bytes < static_cast<long>(21 + channels)) {
                        return false;
                    }
                    seg.streams = p[19];
                    seg.coupled = p[20];
                    if (seg.streams <= 0 || seg.coupled > seg.streams || seg.streams + seg.coupled > 255) {
                        return false;
                    }
                    // Remap Vorbis channel order to canonical SMPTE/WAVE order directly via libopus's channel map.
                    for (uint32_t c = 0; c < channels; ++c) {
                        const auto mapped = p[21 + vorbis_channel(channels, c)];
                        if (mapped != 255 && mapped >= seg.streams + seg.coupled) {
                            return false;
                        }
                        seg.mapping[c] = mapped;
                    }
                } else {
                    return false;
                }

                if (initial) {
                    format = {opus_rate, channels, 0};
                }
                return true;
            }

            bool parse_segment_headers(bool initial, Segment &seg, const ogg_page *first_bos = nullptr) {
                ogg_page og{};
                if (first_bos) {
                    og = *first_bos;
                } else {
                    if (!next_page(og) || !ogg_page_bos(&og)) {
                        return false;
                    }
                }
                const uint64_t page_len = static_cast<uint64_t>(og.header_len + og.body_len);
                seg.serialno = ogg_page_serialno(&og);
                seg.head_offset = sync_offset_ >= page_len ? sync_offset_ - page_len : 0;

                StreamGuard sg(seg.serialno);
                if (ogg_stream_pagein(&sg.os, &og) != 0) {
                    return false;
                }
                ogg_packet op{};
                if (ogg_stream_packetout(&sg.os, &op) != 1 || !parse_opus_head(op, initial, seg)) {
                    return false;
                }

                // Consume the OpusTags packet (which may span multiple pages when carrying embedded artwork).
                int pages = 0;
                for (;;) {
                    const int rc = ogg_stream_packetout(&sg.os, &op);
                    if (rc == 1) {
                        if (op.bytes < 8 || std::string_view(reinterpret_cast<const char *>(op.packet), 8) != "OpusTags") {
                            return false;
                        }
                        seg.audio_start = sync_offset_;
                        return true;
                    }
                    if (rc < 0 || ++pages > 512 || !next_page(og)) {
                        return false;
                    }
                    if (ogg_page_serialno(&og) != seg.serialno) {
                        continue;
                    }
                    if (ogg_stream_pagein(&sg.os, &og) != 0) {
                        return false;
                    }
                }
            }

            bool activate_segment(size_t idx, uint64_t seek_off, uint64_t start_granule, uint64_t skip_frames) {
                const auto &seg = segments_[idx];
                if (!dec_ || idx != cur_seg_) {
                    dec_.reset(opus_multistream_decoder_create(opus_rate, static_cast<int>(format.channels), seg.streams, seg.coupled, seg.mapping.data(), nullptr));
                    if (!dec_) {
                        return false;
                    }
                    opus_multistream_decoder_ctl(dec_.get(), OPUS_SET_GAIN(static_cast<opus_int32>(seg.output_gain)));
                } else {
                    opus_multistream_decoder_ctl(dec_.get(), OPUS_RESET_STATE);
                }
                cur_seg_ = idx;
                reset_sync_at(seek_off);
                ogg_stream_reset_serialno(&stream_.os, seg.serialno);
                pcm_pos_ = start_granule;
                skip_ = skip_frames;
                saw_eos_ = false;
                return true;
            }

            void scan_audio_pages(Segment &seg, bool first_only) {
                StreamGuard stream(seg.serialno);
                uint64_t samples = 0;
                ogg_page og{};
                while (next_page(og)) {
                    if (ogg_page_serialno(&og) != seg.serialno) {
                        continue;
                    }
                    const auto gp = ogg_page_granulepos(&og);
                    if (!seg.end_granule && ogg_stream_pagein(&stream.os, &og) == 0) {
                        ogg_packet packet{};
                        while (ogg_stream_packetout(&stream.os, &packet) == 1) {
                            samples += std::max(0, opus_packet_get_nb_samples(packet.packet, static_cast<opus_int32>(packet.bytes), opus_rate));
                        }
                        if (gp > 0 && samples && static_cast<uint64_t>(gp) > samples) {
                            seg.base_granule = static_cast<uint64_t>(gp) - samples;
                        }
                    }
                    if (gp > 0) {
                        seg.end_granule = static_cast<uint64_t>(gp);
                    }
                    seg.audio_end = sync_offset_;
                    seg.has_eos = ogg_page_eos(&og);
                    if (seg.has_eos || (first_only && seg.end_granule)) {
                        break;
                    }
                }
            }

            TailInfo scan_tail(const Segment &seg0, uint64_t file_size) {
                TailInfo info{};
                if (file_size <= seg0.audio_start) {
                    return info;
                }
                const uint64_t window = std::min<uint64_t>(file_size - seg0.audio_start, tail_scan_bytes);
                SyncGuard sg;
                uint64_t read_pos = file_size - window;
                uint64_t sync_off = read_pos;
                ogg_page og{};
                while (read_page_from(sg.oy, read_pos, sync_off, file_size, og)) {
                    const uint64_t page_len = static_cast<uint64_t>(og.header_len + og.body_len);
                    const uint64_t page_start = sync_off >= page_len ? sync_off - page_len : 0;
                    if (ogg_page_bos(&og) && page_start > seg0.head_offset) {
                        info.has_later_bos = true;
                    }
                    if (ogg_page_serialno(&og) != seg0.serialno) {
                        info.has_other_serial = true;
                        continue;
                    }
                    const int64_t gp = ogg_page_granulepos(&og);
                    if (gp > 0) {
                        info.last_granule = static_cast<uint64_t>(gp);
                    }
                    if (ogg_page_eos(&og)) {
                        info.saw_eos = true;
                        info.eos_end_offset = sync_off;
                    }
                }
                return info;
            }

            std::optional<PageInfo> find_clean_page_in_range(ogg_sync_state &oy, uint64_t from, uint64_t to, int serialno) {
                uint64_t read_pos = from;
                uint64_t sync_off = from;
                ogg_page og{};
                while (read_page_from(oy, read_pos, sync_off, to, og)) {
                    if (ogg_page_serialno(&og) != serialno) {
                        continue;
                    }
                    const int64_t gp = ogg_page_granulepos(&og);
                    if (gp >= 0 && page_ends_packet(og)) {
                        return PageInfo{sync_off, static_cast<uint64_t>(gp)};
                    }
                }
                return std::nullopt;
            }

            bool decode_packet() {
                ogg_page og{};
                for (;;) {
                    ogg_packet packet{};
                    const int rc = ogg_stream_packetout(&stream_.os, &packet);
                    if (rc > 0) {
                        const int n = opus_multistream_decode_float(dec_.get(), packet.packet, static_cast<opus_int32>(packet.bytes), pcm_.data(), max_opus_frame, 0);
                        if (n < 0) {
                            error = "corrupt opus stream";
                            return false;
                        }
                        end_ = static_cast<size_t>(n);
                        if (page_end_ >= 0) {
                            const auto limit = static_cast<uint64_t>(page_end_);
                            end_ = std::min<uint64_t>(end_, limit - std::min(limit, pcm_pos_));
                        }
                        pcm_pos_ += end_;
                        head_ = std::min<uint64_t>(skip_, end_);
                        skip_ -= head_;
                        if (head_ < end_) {
                            return true;
                        }
                        continue;
                    }
                    if (rc < 0) {
                        continue;
                    }
                    if (saw_eos_) {
                        if (cur_seg_ + 1 == segments_.size()) {
                            if (!next_bos(og)) {
                                return false;
                            }
                            Segment next{};
                            if (!parse_segment_headers(false, next, &og)) {
                                if (error.empty()) {
                                    error = "corrupt opus stream";
                                }
                                return false;
                            }
                            next.pcm_offset = length;
                            next.audio_end = spool_.size();
                            segments_.push_back(next);
                        }
                        const auto &next = segments_[cur_seg_ + 1];
                        if (!activate_segment(cur_seg_ + 1, next.audio_start, next.base_granule, next.pre_skip)) {
                            error = "corrupt opus stream";
                            return false;
                        }
                        continue;
                    }
                    if (!next_page(og)) {
                        error = "corrupt or truncated opus stream";
                        return false;
                    }
                    if (ogg_page_serialno(&og) != segments_[cur_seg_].serialno) {
                        continue;
                    }
                    if (ogg_stream_pagein(&stream_.os, &og) != 0) {
                        error = "corrupt opus stream";
                        return false;
                    }
                    saw_eos_ = ogg_page_eos(&og);
                    page_end_ = saw_eos_ ? ogg_page_granulepos(&og) : -1;
                }
            }

            BufferedSpool spool_;
            SyncGuard sync_;
            StreamGuard stream_{0};
            std::unique_ptr<OpusMSDecoder, decltype(&opus_multistream_decoder_destroy)> dec_{nullptr, opus_multistream_decoder_destroy};

            std::vector<Segment> segments_;
            size_t cur_seg_ = 0;

            uint64_t read_pos_ = 0;
            uint64_t sync_offset_ = 0;
            uint64_t pcm_pos_ = 0;
            uint64_t skip_ = 0;
            bool saw_eos_ = false;

            int64_t page_end_ = -1;
            std::vector<float> pcm_;
            size_t head_ = 0, end_ = 0;
        };

    } // namespace

    namespace detail {
        std::unique_ptr<Decoder> open_opus(Spool &spool) {
            auto d = std::make_unique<Opus>(spool);
            return d->open() ? std::move(d) : nullptr;
        }
    } // namespace detail

} // namespace lyren::audio
