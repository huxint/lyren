#include <vorbis/vorbisfile.h>

#include <algorithm>
#include <array>
#include <limits>

#include "audio/decoder.hpp"
#include "audio/spool.hpp"
#include "audio/ogg.hpp"

namespace lyren::audio {

    namespace {

        class Vorbis final : public Decoder {
        public:
            explicit Vorbis(Spool &s)
            : cursor_{s} {}
            ~Vorbis() override {
                if (open_) {
                    ov_clear(&vf_);
                }
            }

            bool open() {
                if (ov_open_callbacks(this, &vf_, nullptr, 0, {read_cb, seek_cb, nullptr, tell_cb}) != 0) {
                    return false;
                }
                open_ = true;
                vorbis_info *vi = ov_info(&vf_, -1);
                if (!vi || vi->channels <= 0 || vi->rate <= 0) {
                    return false;
                }
                format = {static_cast<uint32_t>(vi->rate), static_cast<uint32_t>(vi->channels)};
                ogg_int64_t n = ov_pcm_total(&vf_, -1);
                length = n > 0 ? static_cast<uint64_t>(n) : 0;
                codec = "vorbis";
                return true;
            }

            size_t read(float *out, size_t frames) override {
                if (!error.empty()) {
                    return 0;
                }
                size_t ch = format.channels, done = 0;
                int holes = 0;
                while (done < frames) {
                    float **pcm = nullptr;
                    int section = 0;
                    long n = ov_read_float(&vf_, &pcm, static_cast<int>(frames - done), &section);
                    if (n == OV_HOLE) {
                        if (++holes > 64) {
                            error = "corrupt vorbis stream";
                            break;
                        }
                        continue;
                    }
                    holes = 0;
                    if (n < 0) {
                        error = "corrupt vorbis stream";
                        break;
                    }
                    if (n == 0) {
                        break;
                    }
                    vorbis_info *vi = ov_info(&vf_, section);
                    if (!vi || vi->channels <= 0 || static_cast<uint32_t>(vi->rate) != format.rate) {
                        error = "vorbis stream sample rate changed";
                        break;
                    }
                    const size_t src = static_cast<size_t>(vi->channels);
                    float *dst = out + done * ch;
                    if (ch == 2 && src == 2) {
                        const float *__restrict l = pcm[0], *__restrict r = pcm[1];
                        float *__restrict out_p = dst;
                        for (long i = 0; i < n; ++i) {
                            out_p[2 * static_cast<size_t>(i)] = l[i];
                            out_p[2 * static_cast<size_t>(i) + 1] = r[i];
                        }
                    } else {
                        std::array<const float *, 8> ch_ptr{};
                        const size_t mapped = std::min(ch, ch_ptr.size());
                        for (size_t c = 0; c < mapped; ++c) {
                            ch_ptr[c] = pcm[vorbis_channel(src, std::min(c, src - 1))];
                        }
                        for (long i = 0; i < n; ++i) {
                            for (size_t c = 0; c < ch; ++c) {
                                *dst++ = (c < mapped ? ch_ptr[c] : pcm[vorbis_channel(src, std::min(c, src - 1))])[i];
                            }
                        }
                    }
                    done += static_cast<size_t>(n);
                }
                return done;
            }

            bool seek(uint64_t frame) override {
                if (frame > static_cast<uint64_t>(std::numeric_limits<ogg_int64_t>::max()) || (length > 0 && frame > length)) {
                    return false;
                }
                error.clear();
                return ov_pcm_seek(&vf_, static_cast<ogg_int64_t>(frame)) == 0;
            }

        private:
            static size_t read_cb(void *buf, size_t size, size_t n, void *ud) {
                return static_cast<Vorbis *>(ud)->cursor_.read(buf, size * n) / size;
            }
            static int seek_cb(void *ud, ogg_int64_t off, int whence) {
                return static_cast<Vorbis *>(ud)->cursor_.seek(off, whence) >= 0 ? 0 : -1;
            }
            static long tell_cb(void *ud) {
                return static_cast<long>(static_cast<Vorbis *>(ud)->cursor_.pos);
            }

            SpoolCursor cursor_;
            OggVorbis_File vf_{};
            bool open_ = false;
        };

    } // namespace

    namespace detail {
        std::unique_ptr<Decoder> open_vorbis(Spool &spool) {
            auto d = std::make_unique<Vorbis>(spool);
            return d->open() ? std::move(d) : nullptr;
        }
    } // namespace detail

} // namespace lyren::audio
