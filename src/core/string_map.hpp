#pragma once
#include <algorithm>
#include <charconv>
#include <concepts>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace lyren {

    template <class T>
    using StringMap = std::map<std::string, T, std::less<>>;

    inline const std::string &get(const StringMap<std::string> &map, std::string_view key) {
        static const std::string empty;
        auto it = map.find(key);
        return it == map.end() ? empty : it->second;
    }

    inline std::string_view trim(std::string_view text) {
        constexpr std::string_view blank = " \t\r\n";
        const auto first = text.find_first_not_of(blank);
        if (first == text.npos) {
            return {};
        }
        return text.substr(first, text.find_last_not_of(blank) - first + 1);
    }

    constexpr unsigned char ascii_fold(unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c - 'A' + 'a') : c;
    }

    inline std::string ascii_lower(std::string_view text) {
        std::string out(text);
        std::ranges::transform(out, out.begin(), ascii_fold);
        return out;
    }

    inline std::string ascii_upper(std::string_view text) {
        std::string out(text);
        std::ranges::transform(out, out.begin(), [](unsigned char c) {
            return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
        });
        return out;
    }

    // Prepare once per query. CJK, punctuation and numbers can use the library's byte search directly.
    inline auto matches_query(std::string_view query) {
        const bool fold = std::ranges::any_of(
            query,
            [](unsigned char c) {
                return c >= 'a' && c <= 'z';
            },
            ascii_fold);
        return [query, fold](std::string_view text) {
            return text.size() >= query.size() && (fold ? std::ranges::contains_subrange(text, query, {}, ascii_fold, ascii_fold) : text.contains(query));
        };
    }

    inline bool contains_ci(std::string_view text, std::string_view query) {
        return matches_query(query)(text);
    }

    inline std::string trimmed(std::string_view text) {
        return std::string(trim(text));
    }

    inline std::string trimmed(const std::same_as<std::optional<std::string>> auto &text) {
        return text ? std::string(trim(*text)) : std::string{};
    }

    template <class T>
        requires std::integral<T> || std::floating_point<T>
    std::optional<T> parse_number(std::string_view text) {
        text = trim(text);
        if (text.empty()) {
            return std::nullopt;
        }
        T value{};
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            return std::nullopt;
        }
        return value;
    }

    inline std::string https_url(std::string url) {
        if (url.starts_with("//")) {
            url.insert(0, "https:");
        } else if (url.starts_with("http://")) {
            url.insert(4, 1, 's');
        }
        return url;
    }

    struct StringHash {
        using is_transparent = void;
        // Let libstdc++ cache string hashes in its nodes, as it does for std::hash<std::string>.
        size_t operator()(std::string_view text) const {
            return std::hash<std::string_view>{}(text);
        }
    };

    template <class T>
    using StringHashMap = std::unordered_map<std::string, T, StringHash, std::equal_to<>>;

    using StringHashSet = std::unordered_set<std::string, StringHash, std::equal_to<>>;

    // Lookups borrow the text; only stored keys own a copy. GCC 16.2's unordered try_emplace still converts probes
    // to key_type, so these caches use find + emplace and keep the owning conversion explicit.
    struct CacheKey {
        struct View {
            std::string_view text;
            uint32_t variant;
            bool operator==(const View &) const = default;
        };

        std::string text;
        uint32_t variant;

        explicit CacheKey(View key)
        : text(key.text),
          variant(key.variant) {}

        operator View() const noexcept {
            return {text, variant};
        }

        struct Hash {
            using is_transparent = void;
            size_t operator()(View key) const {
                return StringHash{}(key.text) ^ (static_cast<size_t>(key.variant) * 0x9e3779b97f4a7c15ull);
            }
        };
        struct Equal {
            using is_transparent = void;
            bool operator()(View a, View b) const noexcept {
                return a == b;
            }
        };
    };

    template <class T>
    using CacheMap = std::unordered_map<CacheKey, T, CacheKey::Hash, CacheKey::Equal>;

} // namespace lyren
