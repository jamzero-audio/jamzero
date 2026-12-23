#pragma once

#include <string>
#include <string_view>

namespace jamzero::domain {

// Longest preset name, in characters
constexpr size_t kMaxPresetNameLength = 64;

// Trims a user supplied preset name and checks it: printable ASCII, 1 to kMaxPresetNameLength characters
bool normalizePresetName(std::string_view in, std::string& out);

// Digits of the code jamzero.audio gives for a preset
constexpr size_t kPresetCodeLength = 6;

// Reads such a code; spaces and dashes are ignored
bool normalizePresetCode(std::string_view in, std::string& out);

// "Crunch" -> "Crunch 2", "Crunch 2" -> "Crunch 3": the first numbered name that `taken` does not report
template <typename Taken>
std::string nextNumberedName(const std::string& name, Taken&& taken) {
    std::string base = name;
    const size_t space = base.find_last_of(' ');
    if (space != std::string::npos && space + 1 < base.size() && base.find_first_not_of("0123456789", space + 1) == std::string::npos) {
        base.resize(space);
    }
    if (base.size() > kMaxPresetNameLength - 8) base.resize(kMaxPresetNameLength - 8);
    for (int n = 2;; ++n) {
        std::string candidate = base + " " + std::to_string(n);
        if (!taken(candidate)) return candidate;
    }
}

}  // namespace jamzero::domain
