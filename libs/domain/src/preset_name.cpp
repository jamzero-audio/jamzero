#include "jamzero/domain/preset_name.hpp"

#include <utility>

namespace jamzero::domain {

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

bool normalizePresetCode(std::string_view in, std::string& out) {
    std::string code;
    for (const char c : in) {
        if (c == ' ' || c == '-') continue;
        if (c < '0' || c > '9' || code.size() == kPresetCodeLength) return false;
        code += c;
    }
    if (code.size() != kPresetCodeLength) return false;
    out = std::move(code);
    return true;
}

}  // namespace jamzero::domain
