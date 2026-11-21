#include "audionode/config/paths.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace audionode::config {

bool validatePackagePath(std::string_view path, size_t maxLength, std::string* reason) {
    auto fail = [&](const char* why) {
        if (reason) *reason = why;
        return false;
    };
    if (path.empty()) return fail("empty path");
    if (path.size() > maxLength) return fail("path too long");
    if (path.front() == '/') return fail("absolute path");
    if (path.back() == '/') return fail("path names a directory");

    for (const char raw : path) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (c == '\\') return fail("backslash in path");
        if (c == ':') return fail("drive or stream separator in path");
        if (c < 0x20 || c == 0x7F) return fail("control character in path");
        const bool ok = std::isalnum(c) != 0 || std::strchr("._-/ ()[]+,'&#!~@=", static_cast<char>(c)) != nullptr;
        if (!ok) return fail("unsupported character in path");
    }

    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find('/', start);
        if (end == std::string_view::npos) end = path.size();
        const std::string_view segment = path.substr(start, end - start);
        if (segment.empty()) return fail("empty path segment");
        if (segment == "." || segment == "..") return fail("path traversal");
        if (segment.front() == ' ' || segment.back() == ' ' || segment.back() == '.') return fail("ambiguous path segment");
        start = end + 1;
    }
    return true;
}

bool hasExtension(std::string_view path, std::string_view extension) {
    if (path.size() < extension.size()) return false;
    const std::string_view tail = path.substr(path.size() - extension.size());
    return std::equal(tail.begin(), tail.end(), extension.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
}

bool validateIdentifier(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (alnum) continue;
        if (i > 0 && (c == '_' || c == '-')) continue;
        return false;
    }
    return true;
}

size_t jsonNestingDepth(std::string_view text) {
    size_t depth = 0, deepest = 0;
    bool inString = false, escaped = false;
    for (const char c : text) {
        if (inString) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') inString = false;
            continue;
        }
        if (c == '"') inString = true;
        else if (c == '{' || c == '[') deepest = std::max(deepest, ++depth);
        else if ((c == '}' || c == ']') && depth > 0) --depth;
    }
    return deepest;
}

}  // namespace audionode::config
