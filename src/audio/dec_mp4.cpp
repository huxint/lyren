#include <fdk-aac/aacdecoder_lib.h>
#include <openssl/evp.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <limits>
#include <vector>

#include "audio/decoder.hpp"
#include "audio/spool.hpp"

namespace lyren::audio {

    namespace {

        constexpr uint32_t fourcc(const char (&s)[5]) {
            return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 24 | static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 16 |
                   static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 8 | static_cast<uint8_t>(s[3]);
        }

        // Big-endian cursor over [at, end) of a buffer. Reading past the end sets bad and yields zeros.
        struct Cursor {
            const std::vector<uint8_t> &buf;
            size_t at, end;
            bool bad = false;

            bool take(size_t n) {
                if (bad || end - at < n) {
                    return bad = true, false;
                }
                at += n;
                return true;
            }
            uint64_t be(size_t n) {
                if (!take(n)) {
                    return 0;
                }
                uint64_t v = 0;
                for (size_t i = at - n; i < at; ++i) {
                    v = v << 8 | buf[i];
                }
                return v;
            }
            uint32_t u8() {
                return static_cast<uint32_t>(be(1));
            }
            uint32_t u16() {
                return static_cast<uint32_t>(be(2));
            }
            uint32_t u32() {
                return static_cast<uint32_t>(be(4));
            }
            uint64_t u64() {
                return be(8);
            }
            void skip(size_t n) {
                take(n);
            }
        };

        // Calls f(type, body, end) for each box in [b, e).
        template <class F>
        void each_box(const std::vector<uint8_t> &buf, size_t b, size_t e, F &&f) {
            while (b < e && e - b >= 8) {
                Cursor c{buf, b, e};
                uint64_t size = c.u32();
                uint32_t type = c.u32();
                if (size == 1) {
                    size = c.u64();
                } else if (size == 0) {
                    size = e - b;
                }
                if (c.bad || size < c.at - b || size > e - b) {
                    return;
                }
                f(type, c.at, b + static_cast<size_t>(size));
                b += static_cast<size_t>(size);
            }
        }

        struct Encryption {
            // Variable-length subsample records need an index; whole-sample IVs have a fixed stride.
            std::vector<uint8_t> entries;
            std::vector<uint32_t> offsets;
            uint32_t scheme = 0;
            uint8_t iv_size = 0;
            bool subsamples = false;
        };

        struct Track {
            std::vector<uint8_t> asc; // AudioSpecificConfig
            uint32_t codec = 0, timescale = 0;
            uint64_t duration = 0;
            std::vector<uint32_t> sizes;
            std::vector<uint64_t> offsets;
            std::optional<Encryption> encryption;
        };

        // The AudioSpecificConfig sits in esds: ES_Descriptor(3) > DecoderConfigDescriptor(4) > DecoderSpecificInfo(5).
        void parse_esds(Cursor c, Track &t) {
            c.skip(4);
            auto descriptor = [&](uint32_t &tag) -> size_t {
                tag = c.u8();
                size_t len = 0;
                for (int i = 0; i < 4; ++i) {
                    uint32_t b = c.u8();
                    len = len << 7 | (b & 0x7f);
                    if (!(b & 0x80)) {
                        break;
                    }
                }
                return len;
            };
            uint32_t tag;
            size_t len = descriptor(tag);
            if (tag != 3) {
                return;
            }
            c.skip(2);
            uint32_t flags = c.u8();
            if (flags & 0x80) {
                c.skip(2);
            }
            if (flags & 0x40) {
                c.skip(c.u8());
            }
            if (flags & 0x20) {
                c.skip(2);
            }
            while (!c.bad && c.at < c.end) {
                len = descriptor(tag);
                if (tag == 4) {
                    c.skip(13);
                    continue;
                }
                if (tag == 5 && c.end - c.at >= len) {
                    t.asc.assign(c.buf.begin() + static_cast<ptrdiff_t>(c.at), c.buf.begin() + static_cast<ptrdiff_t>(c.at + len));
                    return;
                }
                c.skip(len);
            }
        }

        bool parse_stsd(const std::vector<uint8_t> &buf, size_t b, size_t e, Track &t) {
            bool valid = false;
            each_box(buf, b + 8, e, [&](uint32_t type, size_t body, size_t end) {
                if (t.codec) {
                    return;
                }
                t.codec = type;
                if (type == fourcc("enca")) {
                    t.encryption.emplace();
                }
                Cursor c{buf, body, end};
                c.skip(8);
                uint32_t version = c.u16();
                c.skip(18);
                if (version == 1) {
                    c.skip(16);
                } else if (version == 2) {
                    c.skip(36);
                }
                if (c.bad) {
                    return;
                }
                valid = true;
                auto children = [&](this auto &self, size_t from, size_t to, int depth) -> void {
                    if (depth > 8) {
                        valid = false;
                        return;
                    }
                    each_box(buf, from, to, [&](uint32_t child, size_t cb, size_t ce) {
                        Cursor c{buf, cb, ce};
                        if (child == fourcc("esds")) {
                            parse_esds(c, t);
                        } else if (child == fourcc("wave") || child == fourcc("sinf") || child == fourcc("schi")) {
                            self(cb, ce, depth + 1);
                        } else if (t.encryption) {
                            auto &enc = *t.encryption;
                            if (child == fourcc("frma")) {
                                t.codec = c.u32();
                            } else if (child == fourcc("schm")) {
                                c.skip(4);
                                enc.scheme = c.u32();
                            } else if (child == fourcc("tenc")) {
                                uint32_t version = c.u8();
                                c.skip(4); // flags and reserved byte
                                uint32_t pattern = c.u8(), protected_sample = c.u8();
                                enc.iv_size = static_cast<uint8_t>(c.u8());
                                c.skip(16); // default KID; the selected stream already supplies its key
                                valid &= version <= 1 && !pattern && protected_sample == 1;
                            }
                        }
                        valid &= !c.bad;
                    });
                };
                children(c.at, end, 0);
                if (t.encryption) {
                    const auto &enc = *t.encryption;
                    valid &= enc.scheme == fourcc("cenc") && (enc.iv_size == 8 || enc.iv_size == 16);
                }
            });
            return valid;
        }

        bool parse_senc(Cursor c, Track &t) {
            auto &enc = *t.encryption;
            uint32_t flags = c.u32(), count = c.u32();
            if (c.bad || (flags & ~2u) || count != t.sizes.size()) {
                return false;
            }
            enc.subsamples = flags & 2;
            const size_t begin = c.at;
            if (enc.subsamples) {
                enc.offsets.reserve(count);
                for (uint32_t i = 0; i < count && !c.bad; ++i) {
                    enc.offsets.push_back(static_cast<uint32_t>(c.at - begin));
                    c.skip(enc.iv_size);
                    uint32_t n = c.u16();
                    uint64_t bytes = 0;
                    for (uint32_t j = 0; j < n && !c.bad; ++j) {
                        bytes += c.u16();
                        bytes += c.u32();
                    }
                    if (n && bytes != t.sizes[i]) {
                        return false;
                    }
                }
            } else {
                c.skip(static_cast<size_t>(count) * enc.iv_size);
            }
            if (c.bad || c.at != c.end) {
                return false;
            }
            enc.entries.assign(c.buf.begin() + static_cast<ptrdiff_t>(begin), c.buf.begin() + static_cast<ptrdiff_t>(c.end));
            return true;
        }

        bool parse_stbl(const std::vector<uint8_t> &buf, size_t b, size_t e, Track &t) {
            std::vector<std::pair<uint32_t, uint32_t>> stsc; // first chunk (1-based), samples per chunk
            std::vector<uint64_t> chunks;
            size_t senc_begin = 0, senc_end = 0;
            bool bad = false;
            each_box(buf, b, e, [&](uint32_t type, size_t body, size_t end) {
                Cursor c{buf, body, end};
                if (type == fourcc("stsd")) {
                    bad |= !parse_stsd(buf, body, end, t);
                } else if (type == fourcc("senc")) {
                    senc_begin = body, senc_end = end;
                } else if (type == fourcc("stsc")) {
                    c.skip(4);
                    for (uint32_t n = c.u32(); n-- && !c.bad;) {
                        uint32_t first = c.u32(), per = c.u32();
                        c.skip(4);
                        stsc.emplace_back(first, per);
                    }
                } else if (type == fourcc("stsz")) {
                    c.skip(4);
                    uint32_t fixed = c.u32(), n = c.u32();
                    if (c.bad || n > 1u << 24 || (!fixed && n > (end - c.at) / 4)) {
                        bad = true;
                        return;
                    }
                    t.sizes.assign(n, fixed);
                    if (!fixed) {
                        for (auto &s : t.sizes) {
                            s = c.u32();
                        }
                    }
                } else if (type == fourcc("stco") || type == fourcc("co64")) {
                    c.skip(4);
                    uint32_t n = c.u32();
                    if (c.bad || n > (end - c.at) / (type == fourcc("co64") ? 8 : 4)) {
                        bad = true;
                        return;
                    }
                    chunks.resize(n);
                    for (auto &o : chunks) {
                        o = type == fourcc("co64") ? c.u64() : c.u32();
                    }
                } else {
                    return;
                }
                bad |= c.bad;
            });
            if (bad || (stsc.empty() && !t.sizes.empty())) {
                return false;
            }
            // Chunk k holds samples_per_chunk consecutive samples starting at the chunk offset.
            t.offsets.reserve(t.sizes.size());
            size_t s = 0;
            for (size_t k = 0, e_i = 0; k < chunks.size() && s < t.sizes.size(); ++k) {
                while (e_i + 1 < stsc.size() && stsc[e_i + 1].first <= k + 1) {
                    ++e_i;
                }
                uint64_t off = chunks[k];
                for (uint32_t i = 0; i < stsc[e_i].second && s < t.sizes.size(); ++i, ++s) {
                    t.offsets.push_back(off);
                    off += t.sizes[s];
                }
            }
            return s == t.sizes.size() && (!t.encryption || (senc_end && parse_senc({buf, senc_begin, senc_end}, t)));
        }

        // First sound track of the moov box.
        bool parse_moov(const std::vector<uint8_t> &buf, Track &out) {
            bool found = false;
            each_box(buf, 0, buf.size(), [&](uint32_t type, size_t body, size_t end) {
                if (found || type != fourcc("trak")) {
                    return;
                }
                Track t;
                bool sound = false, ok = false;
                each_box(buf, body, end, [&](uint32_t type, size_t body, size_t end) {
                    if (type != fourcc("mdia")) {
                        return;
                    }
                    each_box(buf, body, end, [&](uint32_t type, size_t body, size_t end) {
                        Cursor c{buf, body, end};
                        if (type == fourcc("mdhd")) {
                            const bool v1 = c.u8() == 1;
                            c.skip(v1 ? 19 : 11);
                            t.timescale = c.u32();
                            const uint64_t raw = v1 ? c.u64() : c.u32();
                            t.duration = raw == (v1 ? std::numeric_limits<uint64_t>::max() : std::numeric_limits<uint32_t>::max()) ? 0 : raw;
                        } else if (type == fourcc("hdlr")) {
                            c.skip(8);
                            sound = c.u32() == fourcc("soun");
                        } else if (type == fourcc("minf")) {
                            each_box(buf, body, end, [&](uint32_t type, size_t body, size_t end) {
                                if (type == fourcc("stbl")) {
                                    ok = parse_stbl(buf, body, end, t);
                                }
                            });
                        }
                    });
                });
                if (sound && ok) {
                    out = std::move(t), found = true;
                }
            });
            return found;
        }

        class FragmentedInput {
        public:
            explicit FragmentedInput(Spool &spool)
            : cursor_(spool) {}
            ~FragmentedInput() {
                av_packet_free(&packet_);
                if (format_) {
                    format_->pb = nullptr;
                    avformat_close_input(&format_);
                }
                if (io_) {
                    av_free(io_->buffer);
                }
                avio_context_free(&io_);
            }

            bool open() {
                auto *buffer = static_cast<uint8_t *>(av_malloc(32u << 10));
                if (!buffer) {
                    error_ = "cannot allocate FFmpeg input buffer";
                    return false;
                }
                io_ = avio_alloc_context(buffer, 32u << 10, 0, this, read_packet, nullptr, seek);
                if (!io_) {
                    av_free(buffer);
                    error_ = "cannot allocate FFmpeg input";
                    return false;
                }
                format_ = avformat_alloc_context();
                if (!format_) {
                    error_ = "cannot allocate FFmpeg format context";
                    return false;
                }
                format_->pb = io_;
                format_->flags |= AVFMT_FLAG_CUSTOM_IO;
                int result = avformat_open_input(&format_, nullptr, nullptr, nullptr);
                if (result < 0) {
                    set_error(result);
                    return false;
                }
                result = avformat_find_stream_info(format_, nullptr);
                if (result < 0) {
                    set_error(result);
                    return false;
                }
                for (unsigned i = 0; i < format_->nb_streams; ++i) {
                    const auto *parameters = format_->streams[i]->codecpar;
                    if (parameters->codec_type == AVMEDIA_TYPE_AUDIO && parameters->codec_id == AV_CODEC_ID_AAC) {
                        stream_index_ = static_cast<int>(i);
                        break;
                    }
                }
                if (stream_index_ < 0) {
                    error_ = "fragmented MP4 has no AAC audio stream";
                    return false;
                }
                packet_ = av_packet_alloc();
                if (!packet_) {
                    error_ = "cannot allocate FFmpeg packet";
                    return false;
                }
                return true;
            }

            bool next(std::vector<uint8_t> &data, int64_t &pts) {
                for (;;) {
                    const int result = av_read_frame(format_, packet_);
                    if (result < 0) {
                        if (result != AVERROR_EOF) {
                            set_error(result);
                        }
                        return false;
                    }
                    if (packet_->stream_index == stream_index_ && packet_->size > 0) {
                        data.assign(packet_->data, packet_->data + packet_->size);
                        pts = packet_->pts;
                        av_packet_unref(packet_);
                        return true;
                    }
                    av_packet_unref(packet_);
                }
            }

            bool seek(uint64_t frame, uint32_t rate, uint32_t preroll) {
                if (frame > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                    return false;
                }
                const auto *stream = format_->streams[stream_index_];
                const int64_t base = stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time;
                const uint64_t start = frame > preroll ? frame - preroll : 0;
                const int64_t delta = av_rescale_q(static_cast<int64_t>(start), AVRational{1, static_cast<int>(rate)}, stream->time_base);
                if (delta > 0 && base > std::numeric_limits<int64_t>::max() - delta) {
                    return false;
                }
                const int64_t target = base + delta;
                if (avformat_seek_file(format_, stream_index_, std::numeric_limits<int64_t>::min(), target, target, AVSEEK_FLAG_BACKWARD) < 0) {
                    return false;
                }
                avformat_flush(format_);
                error_.clear();
                return true;
            }

            uint64_t duration(uint32_t rate) const {
                const auto *stream = format_->streams[stream_index_];
                int64_t ticks = stream->duration;
                if ((ticks == AV_NOPTS_VALUE || ticks <= 0) && format_->duration != AV_NOPTS_VALUE) {
                    ticks = av_rescale_q(format_->duration, AV_TIME_BASE_Q, stream->time_base);
                }
                return ticks > 0 ? static_cast<uint64_t>(av_rescale_q(ticks, stream->time_base, AVRational{1, static_cast<int>(rate)})) : 0;
            }

            uint64_t frame_at(int64_t pts, uint32_t rate) const {
                if (pts == AV_NOPTS_VALUE) {
                    return 0;
                }
                const auto *stream = format_->streams[stream_index_];
                const int64_t start = stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time;
                return pts > start ? static_cast<uint64_t>(av_rescale_q(pts - start, stream->time_base, AVRational{1, static_cast<int>(rate)})) : 0;
            }

            const std::string &error() const {
                return error_;
            }

        private:
            static int read_packet(void *opaque, uint8_t *buffer, int size) {
                if (size <= 0) {
                    return AVERROR(EINVAL);
                }
                auto &self = *static_cast<FragmentedInput *>(opaque);
                const size_t count = self.cursor_.read(buffer, static_cast<size_t>(size));
                if (count) {
                    return static_cast<int>(count);
                }
                self.error_ = self.cursor_.spool.error();
                return self.error_.empty() ? AVERROR_EOF : AVERROR(EIO);
            }

            static int64_t seek(void *opaque, int64_t offset, int whence) {
                auto &self = *static_cast<FragmentedInput *>(opaque);
                if (whence & AVSEEK_SIZE) {
                    return static_cast<int64_t>(self.cursor_.size());
                }
                return self.cursor_.seek(offset, whence & ~AVSEEK_FORCE);
            }

            void set_error(int result) {
                std::array<char, AV_ERROR_MAX_STRING_SIZE> message{};
                av_strerror(result, message.data(), message.size());
                error_ = message.data();
            }

            SpoolCursor cursor_;
            AVIOContext *io_ = nullptr;
            AVFormatContext *format_ = nullptr;
            AVPacket *packet_ = nullptr;
            int stream_index_ = -1;
            std::string error_;
        };

        class Aac final : public Decoder {
        public:
            Aac(Spool &s, Track t)
            : s_(s),
              t_(std::move(t)) {}
            ~Aac() override {
                if (h_) {
                    aacDecoder_Close(h_);
                }
                EVP_CIPHER_CTX_free(cipher_);
            }

            bool open(const std::optional<crypto::Aes128Key> &key) {
                if (t_.sizes.empty()) {
                    if (t_.encryption) {
                        error = "encrypted fragmented MP4 is not supported";
                        return false;
                    }
                    fragmented_ = std::make_unique<FragmentedInput>(s_);
                    if (!fragmented_->open()) {
                        error = fragmented_->error();
                        return false;
                    }
                    packet_.reserve(8192);
                } else {
                    packet_.reserve(std::ranges::max(t_.sizes));
                }
                if (t_.encryption) {
                    cipher_ = EVP_CIPHER_CTX_new();
                    if (!cipher_ || EVP_DecryptInit_ex(cipher_, EVP_aes_128_ctr(), nullptr, key->data(), nullptr) != 1) {
                        return false;
                    }
                }
                if (!reset()) {
                    return false;
                }
                // The first frame tells the output rate and channels (SBR and PS change them).
                if (!decode_next()) {
                    return false;
                }
                CStreamInfo *si = aacDecoder_GetStreamInfo(h_);
                if (!si || si->sampleRate <= 0 || si->numChannels <= 0 || si->frameSize <= 0) {
                    return false;
                }
                format = {static_cast<uint32_t>(si->sampleRate), static_cast<uint32_t>(si->numChannels)};
                frame_size_ = static_cast<size_t>(si->frameSize);
                src_channels_ = format.channels;
                if (fragmented_) {
                    length = fragmented_->duration(format.rate);
                } else if (t_.timescale) {
                    const unsigned __int128 scaled = (static_cast<unsigned __int128>(t_.duration) * format.rate) / t_.timescale;
                    length = scaled > std::numeric_limits<uint64_t>::max() ? std::numeric_limits<uint64_t>::max() : static_cast<uint64_t>(scaled);
                } else {
                    length = 0;
                }
                codec = "aac";
                return true;
            }

            size_t read(float *out, size_t frames) override {
                size_t ch = format.channels, done = 0;
                while (done < frames) {
                    if (head_ == frame_size_) {
                        if (!decode_next()) {
                            break;
                        }
                        const CStreamInfo *si = aacDecoder_GetStreamInfo(h_);
                        if (!si || si->numChannels <= 0 || si->frameSize <= 0 || static_cast<uint32_t>(si->sampleRate) != format.rate) {
                            bad_ = true;
                            break;
                        }
                        frame_size_ = static_cast<size_t>(si->frameSize);
                        src_channels_ = static_cast<size_t>(si->numChannels);
                        head_ = 0;
                    }
                    if (skip_) {
                        size_t k = std::min(skip_, frame_size_ - head_);
                        head_ += k, skip_ -= k;
                        continue;
                    }
                    const size_t n = std::min(frames - done, frame_size_ - head_);
                    const size_t src_ch = src_channels_;
                    const INT_PCM *__restrict pcm = pcm_.data() + head_ * src_ch;
                    float *__restrict dst = out + done * ch;
                    constexpr float scale = 1.f / 32768.f;
                    if (src_ch == ch) {
                        const size_t total = n * ch;
                        for (size_t i = 0; i < total; ++i) {
                            dst[i] = static_cast<float>(pcm[i]) * scale;
                        }
                    } else {
                        for (size_t i = 0; i < n; ++i) {
                            for (size_t c = 0; c < ch; ++c) {
                                dst[i * ch + c] = static_cast<float>(pcm[i * src_ch + std::min(c, src_ch - 1)]) * scale;
                            }
                        }
                    }
                    head_ += n, done += n;
                }
                if (done == 0 && bad_) {
                    error = fragmented_ && !fragmented_->error().empty() ? fragmented_->error() : "corrupt or truncated mp4 stream";
                }
                return done;
            }

            // A fresh decoder starts one packet early: the packet before the target primes the overlap-add.
            bool seek(uint64_t frame) override {
                if (!frame_size_ || (length > 0 && frame > length) || (!fragmented_ && frame / frame_size_ > t_.sizes.size())) {
                    return false;
                }
                error.clear(), bad_ = false;
                if (fragmented_) {
                    if (!fragmented_->seek(frame, format.rate, static_cast<uint32_t>(frame_size_))) {
                        return false;
                    }
                    pending_frame_ = frame;
                    positioning_ = true;
                    next_ = 0;
                    skip_ = 0;
                } else {
                    uint64_t k = frame / frame_size_, start = k ? k - 1 : 0;
                    next_ = std::min<uint64_t>(start, t_.sizes.size());
                    skip_ = static_cast<size_t>(frame - next_ * frame_size_);
                }
                head_ = frame_size_;
                return reset();
            }

        private:
            // Clearing only the transport buffer would keep the previous position's overlap state.
            bool reset() {
                if (h_) {
                    aacDecoder_Close(h_);
                }
                h_ = aacDecoder_Open(TT_MP4_RAW, 1);
                UCHAR *conf = t_.asc.data();
                UINT len = static_cast<UINT>(t_.asc.size());
                if (!h_ || aacDecoder_ConfigRaw(h_, &conf, &len) != AAC_DEC_OK) {
                    return false;
                }
                aacDecoder_SetParam(h_, AAC_PCM_MAX_OUTPUT_CHANNELS, 2);
                // Energy interpolation, the default concealment, delays the output by a frame.
                aacDecoder_SetParam(h_, AAC_CONCEAL_METHOD, 1);
                return true;
            }

            bool decode_next() {
                while (fragmented_ || next_ < t_.sizes.size()) {
                    if (fragmented_) {
                        int64_t pts = AV_NOPTS_VALUE;
                        if (!fragmented_->next(packet_, pts)) {
                            bad_ = !fragmented_->error().empty();
                            return false;
                        }
                        if (positioning_) {
                            const uint64_t packet_frame = fragmented_->frame_at(pts, format.rate);
                            skip_ = static_cast<size_t>(pending_frame_ > packet_frame ? pending_frame_ - packet_frame : 0);
                            positioning_ = false;
                        }
                    } else {
                        packet_.resize(t_.sizes[next_]);
                        if (!reader_.read_exact(t_.offsets[next_], packet_.data(), packet_.size())) {
                            bad_ = true;
                            return false;
                        }
                    }
                    if (cipher_ && !fragmented_ && !decrypt(next_)) {
                        bad_ = true;
                        return false;
                    }
                    if (!fragmented_) {
                        ++next_;
                    }
                    UCHAR *p = packet_.data();
                    UINT size = static_cast<UINT>(packet_.size()), valid = size;
                    if (aacDecoder_Fill(h_, &p, &size, &valid) != AAC_DEC_OK) {
                        bad_ = true;
                        return false;
                    }
                    const AAC_DECODER_ERROR err = aacDecoder_DecodeFrame(h_, pcm_.data(), static_cast<INT>(pcm_.size()), 0);
                    if (err == AAC_DEC_OK) {
                        bad_ = false;
                        return true;
                    }
                    if (err != AAC_DEC_NOT_ENOUGH_BITS) {
                        bad_ = true;
                    }
                }
                return false;
            }

            bool decrypt(size_t sample) {
                const auto &enc = *t_.encryption;
                const auto *entry = enc.entries.data() + (enc.subsamples ? enc.offsets[sample] : sample * enc.iv_size);
                std::array<unsigned char, 16> iv{};
                std::copy_n(entry, enc.iv_size, iv.data());
                entry += enc.iv_size;
                if (EVP_DecryptInit_ex(cipher_, nullptr, nullptr, nullptr, iv.data()) != 1) {
                    return false;
                }
                auto crypt = [&](uint8_t *bytes, size_t size) {
                    int written;
                    return EVP_DecryptUpdate(cipher_, bytes, &written, bytes, static_cast<int>(size)) == 1;
                };
                // The table was checked against sample sizes once, while opening the external file.
                auto be = [&](size_t n) {
                    uint32_t value = 0;
                    while (n--) {
                        value = value << 8 | *entry++;
                    }
                    return value;
                };
                uint32_t count = enc.subsamples ? be(2) : 0;
                if (!count) {
                    return crypt(packet_.data(), packet_.size());
                }
                auto *at = packet_.data();
                for (uint32_t i = 0; i < count; ++i) {
                    at += be(2);
                    uint32_t encrypted = be(4);
                    if (!crypt(at, encrypted)) {
                        return false;
                    }
                    at += encrypted;
                }
                return true;
            }

            Spool &s_;
            BufferedSpool reader_{s_};
            Track t_;
            std::unique_ptr<FragmentedInput> fragmented_;
            HANDLE_AACDECODER h_ = nullptr;
            EVP_CIPHER_CTX *cipher_ = nullptr;
            std::vector<uint8_t> packet_;
            std::array<INT_PCM, 2048 * 8> pcm_;
            size_t frame_size_ = 0, src_channels_ = 0, head_ = 0, skip_ = 0;
            uint64_t next_ = 0;
            uint64_t pending_frame_ = 0;
            bool bad_ = false;
            bool positioning_ = false;
        };

    } // namespace

    namespace detail {
        Result<std::unique_ptr<Decoder>> open_mp4(Spool &spool, std::optional<crypto::Aes128Key> key) {
            // Top-level boxes; moov may come after mdat, which costs one extra range request.
            uint64_t at = 0, size = spool.size();
            std::vector<uint8_t> moov;
            while (at + 8 <= size) {
                std::array<uint8_t, 16> h;
                if (!spool.read_exact(at, h.data(), std::min<uint64_t>(h.size(), size - at))) {
                    return std::unexpected("");
                }
                uint64_t n = static_cast<uint64_t>(h[0]) << 24 | h[1] << 16 | h[2] << 8 | h[3], hdr = 8;
                uint32_t type = static_cast<uint32_t>(h[4]) << 24 | h[5] << 16 | h[6] << 8 | h[7];
                if (n == 1) {
                    if (size - at < 16) {
                        break;
                    }
                    n = 0, hdr = 16;
                    for (int i = 8; i < 16; ++i) {
                        n = n << 8 | h[i];
                    }
                } else if (n == 0) {
                    n = size - at;
                }
                if (n < hdr || n > size - at) {
                    break;
                }
                if (type == fourcc("moov")) {
                    if (n > 64 << 20) {
                        break;
                    }
                    moov.resize(n - hdr);
                    if (!spool.read_exact(at + hdr, moov.data(), moov.size())) {
                        return std::unexpected("");
                    }
                    break;
                }
                at += n;
            }
            Track t;
            if (moov.empty() || !parse_moov(moov, t)) {
                return std::unexpected("no audio track in mp4");
            }
            if (t.codec != fourcc("mp4a") || t.asc.empty()) {
                std::string cc = {static_cast<char>(t.codec >> 24), static_cast<char>(t.codec >> 16), static_cast<char>(t.codec >> 8), static_cast<char>(t.codec)};
                return std::unexpected("unsupported mp4 codec " + cc);
            }
            if (!t.sizes.empty() && t.offsets.size() != t.sizes.size()) {
                return std::unexpected("mp4 contains no audio samples");
            }
            if (t.encryption && !key) {
                return std::unexpected("encrypted mp4 requires a stream key");
            }
            for (size_t i = 0; i < t.sizes.size(); ++i) {
                if (t.sizes[i] > std::numeric_limits<int>::max() || t.offsets[i] > size || t.sizes[i] > size - t.offsets[i]) {
                    return std::unexpected("mp4 sample exceeds the file bounds");
                }
            }
            auto d = std::make_unique<Aac>(spool, std::move(t));
            if (!d->open(key)) {
                return std::unexpected(d->error.empty() ? "cannot decode mp4 audio" : std::move(d->error));
            }
            return std::unique_ptr<Decoder>(std::move(d));
        }
    } // namespace detail

} // namespace lyren::audio
