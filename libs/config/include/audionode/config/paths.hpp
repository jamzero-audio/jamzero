#pragma once

#include <string>
#include <string_view>

namespace audionode::config {

// Accepts only plain package-relative paths: no leading '/', no "." or ".." segments, no backslashes,
// drive letters or control characters, bounded length; ASCII letters, digits, "._-/ " and the punctuation common in model and
// preset file names ("()[]+,'&#!~@=") only (no ';', ':', '*', '?', '"', '<', '>', '|' or '%', nothing beyond ASCII).
// On failure `reason` explains why.
bool validatePackagePath(std::string_view path, size_t maxLength, std::string* reason = nullptr);

// True when the path ends with the given extension (case-insensitive, extension includes the dot)
bool hasExtension(std::string_view path, std::string_view extension);

// Safe identifier used for presets and rooms: [a-z0-9][a-z0-9_-]{0,63}
bool validateIdentifier(std::string_view id);

// Nesting depth of a JSON text counted without parsing it; strings are skipped. Lets callers bound complexity
// before the parser sees untrusted input.
size_t jsonNestingDepth(std::string_view text);

}  // namespace audionode::config
