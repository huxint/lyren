#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lyren::bili {

    // img_url and sub_url are the nav wbi_img fields. An empty result means the keys were not usable.
    std::string mixin_key(std::string_view img_url, std::string_view sub_url);

    // Returns the signed query, including wts and w_rid. Values are filtered the same way the signature is computed.
    std::string sign_query(std::vector<std::pair<std::string, std::string>> params, std::string_view mixin, int64_t wts);

} // namespace lyren::bili
