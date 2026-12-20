#include "jamzero/update/release.hpp"

#include <utility>
#include <vector>

#include "jamzero/json.hpp"

namespace jamzero::update {
namespace {

bool fail(std::string* error, const char* reason) {
    if (error) *error = reason;
    return false;
}

// A decimal number without sign, spaces or leading zeros, at most 9 digits
bool parseNumber(const std::string& text, uint32_t& out) {
    if (text.empty() || text.size() > 9 || (text.size() > 1 && text[0] == '0')) return false;
    out = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + static_cast<uint32_t>(c - '0');
    }
    return true;
}

std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (;;) {
        const size_t end = text.find(separator, start);
        parts.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) return parts;
        start = end + 1;
    }
}

bool parseVersion(const std::string& text, std::array<uint32_t, 3>& out) {
    const std::vector<std::string> parts = split(text, '.');
    if (parts.size() != 3) return false;
    for (size_t i = 0; i < 3; ++i) {
        if (!parseNumber(parts[i], out[i])) return false;
    }
    return true;
}

bool fromHex(const std::string& text, uint8_t* out, size_t size) {
    if (text.size() != size * 2) return false;
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    for (size_t i = 0; i < size; ++i) {
        const int high = digit(text[i * 2]), low = digit(text[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<uint8_t>(high * 16 + low);
    }
    return true;
}

bool validUrl(const std::string& url) {
    if (url.compare(0, 8, "https://") != 0 || url.size() <= 8 || url.size() > 512) return false;
    for (const char c : url) {
        if (c <= ' ' || c > '~') return false;
    }
    return true;
}

// A text member of an object; empty when it is missing or something else
std::string textOf(const Json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// maxBytes: what the pedal can hold (64 MiB), or a computer's app (1 GiB, never downloaded here)
bool readFile(const Json& asset, File& out, uint64_t maxBytes = 64u * 1024 * 1024) {
    const auto size = asset.find("size");
    if (size == asset.end() || !size->is_number_unsigned()) return false;
    const uint64_t bytes = size->get<uint64_t>();
    const std::string digest = textOf(asset, "digest"), prefix = "sha256:";
    if (bytes == 0 || bytes > maxBytes || digest.compare(0, prefix.size(), prefix) != 0) return false;
    out.size = static_cast<uint32_t>(bytes);
    out.url = textOf(asset, "browser_download_url");
    return validUrl(out.url) && fromHex(digest.substr(prefix.size()), out.hash.data(), out.hash.size());
}

}  // namespace

bool isNewer(const std::string& candidate, const std::string& current) {
    std::array<uint32_t, 3> a{}, b{};
    return parseVersion(candidate, a) && parseVersion(current, b) && a > b;
}

namespace {

// The root object of the description and the version of its tag (v0.2.0)
bool readHeader(const std::string& json, Json& root, std::string& version, std::string* error) {
    if (json.size() > kMaxReleaseBytes) return fail(error, "the release's description is too long");
    root = Json::parse(json, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object()) return fail(error, "the release's description cannot be read");
    const std::string tag = textOf(root, "tag_name");
    std::array<uint32_t, 3> numbers{};
    if (tag.empty() || tag[0] != 'v' || !parseVersion(tag.substr(1), numbers)) return fail(error, "the release has no version");
    version = tag.substr(1);
    const auto assets = root.find("assets");
    if (assets == root.end() || !assets->is_array()) return fail(error, "the release's description cannot be read");
    return true;
}

}  // namespace

bool readRelease(const std::string& json, Release& out, std::string* error) {
    Json root;
    Release r;
    if (!readHeader(json, root, r.version, error)) return false;
    bool firmware = false, package = false;
    for (const Json& asset : root["assets"]) {
        if (!asset.is_object()) continue;
        const std::string name = textOf(asset, "name");
        const bool isFirmware = name == kFirmwareName;
        if (!isFirmware && name != kPackageName) continue;
        if (!readFile(asset, isFirmware ? r.firmware : r.package)) return fail(error, "the release's files have no checksum");
        (isFirmware ? firmware : package) = true;
    }
    if (!firmware || !package) return fail(error, "the release holds no pedal firmware");
    out = std::move(r);
    return true;
}

bool readReleaseFile(const std::string& json, const std::string& name, std::string& version, File& out, std::string* error) {
    Json root;
    std::string v;
    if (!readHeader(json, root, v, error)) return false;
    for (const Json& asset : root["assets"]) {
        if (!asset.is_object() || textOf(asset, "name") != name) continue;
        File file;
        if (!readFile(asset, file, 1024u * 1024 * 1024)) return fail(error, "the release's file has no checksum");
        version = std::move(v);
        out = std::move(file);
        return true;
    }
    return fail(error, "the release holds no file for this computer");
}

}  // namespace jamzero::update
