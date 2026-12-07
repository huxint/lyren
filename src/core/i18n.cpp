#include "core/i18n.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <glaze/glaze.hpp>
#include <vector>

#include "core/string_map.hpp"

namespace lyren {

    namespace {
        Language selected = Language::zh;

        const unsigned char chinese_json[] = {
#embed "i18n/zh.json" suffix(, 0)
        };

        // Compact open-addressed table backed by one contiguous string arena (2 heap allocations total).
        struct Catalog {
            struct Slot {
                uint64_t hash = 0;
                uint32_t k_off = 0, k_len = 0, v_off = 0, v_len = 0;
            };

            std::string arena;
            std::vector<Slot> slots;
            size_t mask = 0;

            static uint64_t hash_key(std::string_view s) noexcept {
                const uint64_t h = StringHash{}(s);
                return h ? h : 1;
            }

            std::optional<std::string_view> find(std::string_view key) const noexcept {
                if (slots.empty()) {
                    return std::nullopt;
                }
                const uint64_t h = hash_key(key);
                size_t idx = static_cast<size_t>(h) & mask;
                for (;;) {
                    const Slot &s = slots[idx];
                    if (s.hash == 0) {
                        return std::nullopt;
                    }
                    if (s.hash == h && s.k_len == key.size() && std::memcmp(arena.data() + s.k_off, key.data(), key.size()) == 0) {
                        return std::string_view{arena.data() + s.v_off, s.v_len};
                    }
                    idx = (idx + 1) & mask;
                }
            }
        };

        const Catalog &chinese() {
            static const Catalog catalog = [] {
                StringHashMap<std::string> entries;
                static_cast<void>(glz::read_json(entries, std::string_view{reinterpret_cast<const char *>(chinese_json), sizeof(chinese_json) - 1}));
                Catalog out;
                if (entries.empty()) {
                    return out;
                }
                size_t total_bytes = 0;
                for (const auto &[k, v] : entries) {
                    total_bytes += k.size() + v.size();
                }
                out.arena.reserve(total_bytes);
                const size_t cap = std::bit_ceil(entries.size() * 2);
                out.slots.resize(cap);
                out.mask = cap - 1;
                for (const auto &[k, v] : entries) {
                    const uint32_t k_off = static_cast<uint32_t>(out.arena.size());
                    out.arena.append(k);
                    const uint32_t v_off = static_cast<uint32_t>(out.arena.size());
                    out.arena.append(v);
                    const uint64_t h = Catalog::hash_key(k);
                    size_t idx = static_cast<size_t>(h) & out.mask;
                    while (out.slots[idx].hash != 0) {
                        idx = (idx + 1) & out.mask;
                    }
                    out.slots[idx] = {h, k_off, static_cast<uint32_t>(k.size()), v_off, static_cast<uint32_t>(v.size())};
                }
                return out;
            }();
            return catalog;
        }
    } // namespace

    void set_language(Language value) {
        selected = value;
    }

    Language language() {
        return selected;
    }

    std::string_view tr(std::string_view english) {
        if (selected == Language::zh) {
            if (auto hit = chinese().find(english)) {
                return *hit;
            }
        }
        return english;
    }

    std::string_view tr_ctx(std::string_view context, std::string_view english) {
        if (selected == Language::zh) {
            const auto &catalog = chinese();
            const size_t len = english.size() + 1 + context.size();
            std::array<char, 256> buf;
            if (len <= buf.size()) {
                auto out = std::ranges::copy(english, buf.begin()).out;
                *out++ = '|';
                std::ranges::copy(context, out);
                if (auto hit = catalog.find(std::string_view{buf.data(), len})) {
                    return *hit;
                }
            } else if (auto hit = catalog.find(std::format("{}|{}", english, context))) {
                return *hit;
            }
            if (auto hit = catalog.find(english)) {
                return *hit;
            }
        }
        return english;
    }

} // namespace lyren
