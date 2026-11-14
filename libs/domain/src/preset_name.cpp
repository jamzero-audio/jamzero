#include "audionode/domain/preset_name.hpp"

namespace audionode::domain {

bool normalizePresetName(std::string_view in, std::string& out) {
    size_t b = 0;
    size_t e = in.size();
    while (b < e && in[b] == ' ') ++b;
    while (e > b && in[e - 1] == ' ') --e;
    const std::string_view name = in.substr(b, e - b);
    if (name.empty() || name.size() > kMaxPresetNameLength) return false;
    for (const char c : name) {
        if (c < 0x20 || c > 0x7e) return false;
    }
    out = std::string(name);
    return true;
}

}  // namespace audionode::domain
