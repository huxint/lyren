#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "audio/decoder.hpp"
#include "audio/spool.hpp"

namespace lyren::audio {

    namespace {

        uint16_t u16_le(const uint8_t *p) {
            return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
        }

        uint32_t u32_le(const uint8_t *p) {
            return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
        }

        uint64_t u64_le(const uint8_t *p) {
            return static_cast<uint64_t>(u32_le(p)) | (static_cast<uint64_t>(u32_le(p + 4)) << 32);
        }

        constexpr std::array<uint8_t, 16> guid_pcm{0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};
        constexpr std::array<uint8_t, 16> guid_float{0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};

        struct Ds64Entry {
            std::array<char, 4> id{};
            uint64_t size = 0;
            bool consumed = false;
        };

        class Wav final : public Decoder {
        public:
            explicit Wav(Spool &s)
            : spool_(s) {}

            bool open() {
                std::array<uint8_t, 12> riff{};
                if (!spool_.read_exact(0, riff.data(), riff.size())) {
                    return false;
                }
                const std::string_view tag(reinterpret_cast<const char *>(riff.data()), 4);
                const std::string_view form(reinterpret_cast<const char *>(riff.data() + 8), 4);
                const bool rf64 = tag == "RF64";
                if ((tag != "RIFF" && !rf64) || form != "WAVE") {
                    return false;
                }

                const uint64_t file_size = spool_.size();
                uint64_t pos = 12;
                bool has_ds64 = false;
                uint64_t rf64_data_size = 0;
                std::vector<Ds64Entry> ds64_table;
                bool has_fmt = false, has_data = false;

                auto resolve_chunk_size = [&](std::string_view id, uint32_t sz32) -> std::optional<uint64_t> {
                    if (!rf64 || sz32 != 0xffffffffu) {
                        return uint64_t{sz32};
                    }
                    if (id == "data") {
                        return has_ds64 ? std::optional<uint64_t>{rf64_data_size} : std::nullopt;
                    }
                    for (auto &e : ds64_table) {
                        if (!e.consumed && std::string_view(e.id.data(), 4) == id) {
                            e.consumed = true;
                            return e.size;
                        }
                    }
                    return std::nullopt;
                };

                while (pos + 8 <= file_size) {
                    std::array<uint8_t, 8> ch{};
                    if (!spool_.read_exact(pos, ch.data(), ch.size())) {
                        break;
                    }
                    const std::string_view id(reinterpret_cast<const char *>(ch.data()), 4);
                    const uint32_t sz32 = u32_le(ch.data() + 4);
                    pos += 8;

                    const auto chunk_size = resolve_chunk_size(id, sz32);
                    if (!chunk_size) {
                        return false;
                    }

                    if (id == "ds64" && rf64 && sz32 >= 28 && sz32 <= file_size - pos) {
                        std::array<uint8_t, 28> ds64{};
                        if (!spool_.read_exact(pos, ds64.data(), ds64.size())) {
                            return false;
                        }
                        rf64_data_size = u64_le(ds64.data() + 8);
                        has_ds64 = true;
                        const uint32_t table_len = u32_le(ds64.data() + 24);
                        const uint64_t max_entries = std::min<uint64_t>(table_len, (sz32 - 28) / 12);
                        ds64_table.clear();
                        ds64_table.reserve(static_cast<size_t>(std::min<uint64_t>(max_entries, 4096)));
                        for (uint64_t i = 0; i < max_entries && i < 4096; ++i) {
                            std::array<uint8_t, 12> entry{};
                            if (!spool_.read_exact(pos + 28 + i * 12, entry.data(), entry.size())) {
                                return false;
                            }
                            Ds64Entry e{};
                            std::memcpy(e.id.data(), entry.data(), 4);
                            e.size = u64_le(entry.data() + 4);
                            ds64_table.push_back(e);
                        }
                    } else if (id == "fmt " && sz32 >= 16) {
                        const size_t read_sz = std::min<size_t>(sz32, 64);
                        if (read_sz > file_size - pos) {
                            return false;
                        }
                        std::array<uint8_t, 64> fmt{};
                        if (!spool_.read_exact(pos, fmt.data(), read_sz)) {
                            return false;
                        }
                        uint16_t audio_fmt = u16_le(fmt.data());
                        const uint16_t channels = u16_le(fmt.data() + 2);
                        const uint32_t rate = u32_le(fmt.data() + 4);
                        const uint16_t block_align = u16_le(fmt.data() + 12);
                        const uint16_t bits = u16_le(fmt.data() + 14);
                        uint32_t channel_mask = 0;

                        if (audio_fmt == 0xfffe) {
                            if (read_sz < 40) {
                                return false;
                            }
                            const uint16_t valid_bits = u16_le(fmt.data() + 18);
                            if (valid_bits > bits) {
                                return false;
                            }
                            channel_mask = u32_le(fmt.data() + 20);
                            if (std::equal(guid_pcm.begin(), guid_pcm.end(), fmt.data() + 24)) {
                                audio_fmt = 1;
                            } else if (std::equal(guid_float.begin(), guid_float.end(), fmt.data() + 24)) {
                                audio_fmt = 3;
                            } else {
                                return false;
                            }
                        }

                        if (channels == 0 || channels > 64 || rate == 0 || rate > 768000) {
                            return false;
                        }
                        if (audio_fmt == 1) {
                            if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
                                return false;
                            }
                            is_float_ = false;
                        } else if (audio_fmt == 3) {
                            if (bits != 32 && bits != 64) {
                                return false;
                            }
                            is_float_ = true;
                        } else {
                            return false;
                        }

                        const uint32_t bytes_per_sample = bits / 8;
                        const uint32_t min_align = static_cast<uint32_t>(channels) * bytes_per_sample;
                        if (block_align < min_align) {
                            return false;
                        }
                        if (channel_mask == canonical_channel_mask(channels)) {
                            channel_mask = 0;
                        }
                        format = {rate, channels, channel_mask};
                        bits_ = bits;
                        block_align_ = block_align;
                        has_fmt = true;
                    } else if (id == "data") {
                        data_offset_ = pos;
                        data_size_ = !rf64 && sz32 == UINT32_MAX ? file_size - pos : *chunk_size;
                        if (data_size_ > UINT64_MAX - pos) {
                            return false;
                        }
                        has_data = true;
                        if (has_fmt) {
                            break;
                        }
                    }

                    const uint64_t advance = *chunk_size;
                    if (advance > file_size - pos) {
                        break;
                    }
                    pos += advance;
                    if ((advance & 1u) != 0 && pos < file_size) {
                        ++pos;
                    }
                }

                if (!has_fmt || !has_data) {
                    return false;
                }
                length = data_size_ / block_align_;
                codec = "wav";
                return true;
            }

            size_t read(float *out, size_t frames) override {
                if (!error.empty() || frame_pos_ >= length || frames == 0) {
                    return 0;
                }
                const size_t want = static_cast<size_t>(std::min<uint64_t>(frames, length - frame_pos_));
                const size_t want_bytes = want * block_align_;
                if (raw_.size() < want_bytes) {
                    raw_.resize(want_bytes);
                }

                size_t got_bytes = 0;
                while (got_bytes < want_bytes) {
                    const size_t n = spool_.read(data_offset_ + frame_pos_ * block_align_ + got_bytes, raw_.data() + got_bytes, want_bytes - got_bytes);
                    if (n == 0) {
                        break;
                    }
                    got_bytes += n;
                }
                const size_t got_frames = got_bytes / block_align_;
                const size_t ch = format.channels;
                auto convert = [&](size_t width, auto sample) {
                    const uint8_t *__restrict data = raw_.data();
                    float *__restrict dst = out;
                    if (block_align_ == ch * width) {
                        const size_t samples = got_frames * ch;
                        for (size_t i = 0; i < samples; ++i) {
                            dst[i] = sample(data + i * width);
                        }
                        out += samples;
                    } else {
                        const size_t stride = block_align_;
                        for (size_t i = 0; i < got_frames; ++i, data += stride) {
                            for (size_t c = 0; c < ch; ++c) {
                                *dst++ = sample(data + c * width);
                            }
                        }
                        out = dst;
                    }
                };
                if (is_float_ && bits_ == 64) {
                    convert(8, [](const auto *p) {
                        const double v = std::bit_cast<double>(u64_le(p));
                        return std::abs(v) <= std::numeric_limits<float>::max() ? static_cast<float>(v) : 0.f;
                    });
                } else if (is_float_) {
                    convert(4, [](const auto *p) {
                        const float v = std::bit_cast<float>(u32_le(p));
                        return std::isfinite(v) ? v : 0.f;
                    });
                } else if (bits_ == 32) {
                    convert(4, [](const auto *p) {
                        return static_cast<int32_t>(u32_le(p)) * 0x1p-31f;
                    });
                } else if (bits_ == 24) {
                    convert(3, [](const uint8_t *p) {
                        const uint32_t v = (static_cast<uint32_t>(u16_le(p)) << 8) | (static_cast<uint32_t>(p[2]) << 24);
                        return static_cast<int32_t>(v) * 0x1p-31f;
                    });
                } else if (bits_ == 16) {
                    convert(2, [](const auto *p) {
                        return static_cast<int16_t>(u16_le(p)) * 0x1p-15f;
                    });
                } else {
                    convert(1, [](const auto *p) {
                        return (p[0] - 128) * 0x1p-7f;
                    });
                }
                frame_pos_ += got_frames;
                if (got_frames < want) {
                    error = "corrupt or truncated wav stream";
                }
                return got_frames;
            }

            bool seek(uint64_t frame) override {
                if (frame > length) {
                    return false;
                }
                error.clear();
                frame_pos_ = frame;
                return true;
            }

        private:
            Spool &spool_;
            uint64_t data_offset_ = 0;
            uint64_t data_size_ = 0;
            uint64_t frame_pos_ = 0;
            uint16_t bits_ = 0;
            uint16_t block_align_ = 0;
            bool is_float_ = false;
            std::vector<uint8_t> raw_;
        };

    } // namespace

    namespace detail {
        std::unique_ptr<Decoder> open_wav(Spool &spool) {
            auto d = std::make_unique<Wav>(spool);
            return d->open() ? std::move(d) : nullptr;
        }
    } // namespace detail

} // namespace lyren::audio
