#include "jamzero/config/sequence.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <stdexcept>

#include "jamzero/config/paths.hpp"

namespace jamzero::config {

namespace {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

using Steps = std::vector<float>;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }
bool isLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

// The next word of a line, up to a space or one of `stops`
std::string_view word(std::string_view& s, std::string_view stops = {}) {
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    size_t n = 0;
    while (n < s.size() && !isSpace(s[n]) && stops.find(s[n]) == std::string_view::npos) ++n;
    const std::string_view w = s.substr(0, n);
    s.remove_prefix(n);
    return w;
}

void skipSpaces(std::string_view& s) {
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
}

double number(std::string_view w, double min, double max, const char* what) {
    const std::string t(w);
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    const bool plain = !t.empty() && t.find_first_not_of("+-.0123456789") == std::string::npos;
    if (!plain || end != t.c_str() + t.size()) throw Error(std::string(what) + ": expected a number, not '" + t.substr(0, 32) + "'");
    if (!std::isfinite(v) || v < min || v > max) {
        char range[80];
        std::snprintf(range, sizeof(range), "%s: must be between %g and %g", what, min, max);
        throw Error(range);
    }
    return v;
}

// Steps, patterns and (groups), each repeated by *N
Steps expression(std::string_view& s, const std::map<std::string, Steps, std::less<>>& patterns, int depth) {
    Steps out;
    for (;;) {
        skipSpaces(s);
        if (s.empty() || s.front() == ')') return out;
        Steps item;
        if (s.front() == '(') {
            if (depth >= 8) throw Error("too many ( inside each other");
            s.remove_prefix(1);
            item = expression(s, patterns, depth + 1);
            if (s.empty()) throw Error("a ( is not closed");
            s.remove_prefix(1);
        } else {
            const std::string_view w = word(s, "()*");
            if (w == "-") item = {dsp::SongMap::kOwnStep};
            else if (w == "down") item = {-12.0f};
            else if (w == "dry") item = {0.0f};
            else if (w == "up") item = {12.0f};
            else if (!w.empty() && isLetter(w.front())) {
                const auto it = patterns.find(w);
                if (it == patterns.end()) throw Error("no pattern '" + std::string(w.substr(0, 32)) + "' above this line");
                item = it->second;
            } else {
                item = {static_cast<float>(number(w, -24.0, 24.0, "step"))};
            }
        }
        skipSpaces(s);
        size_t times = 1;
        if (!s.empty() && s.front() == '*') {
            s.remove_prefix(1);
            const double n = number(word(s, "()*"), 1, static_cast<double>(kMaxSequenceSteps), "repeat");
            if (n != std::floor(n)) throw Error("repeat: expected a whole number");
            times = static_cast<size_t>(n);
        }
        if (out.size() + item.size() * times > kMaxSequenceSteps) throw Error("more than " + std::to_string(kMaxSequenceSteps) + " steps");
        for (size_t i = 0; i < times; ++i) out.insert(out.end(), item.begin(), item.end());
    }
}

Steps wholeExpression(std::string_view s, const std::map<std::string, Steps, std::less<>>& patterns) {
    Steps out = expression(s, patterns, 0);
    if (!s.empty()) throw Error("a ) without its (");
    if (out.empty()) throw Error("nothing to play");
    return out;
}

void nothingLeft(std::string_view rest) {
    skipSpaces(rest);
    if (!rest.empty()) throw Error("unexpected '" + std::string(rest.substr(0, 32)) + "'");
}

void parseLine(std::string_view line, Sequence& q, std::map<std::string, Steps, std::less<>>& patterns) {
    skipSpaces(line);
    while (!line.empty() && isSpace(line.back())) line.remove_suffix(1);
    if (line.empty()) return;
    std::string_view rest = line;
    const std::string_view first = word(rest, "=");
    skipSpaces(rest);
    if (!rest.empty() && rest.front() == '=') {
        rest.remove_prefix(1);
        const std::string name(first);
        const bool valid = !name.empty() && name.size() <= 32 && isLetter(name[0]) && std::all_of(name.begin(), name.end(), [](char c) { return isLetter(c) || isDigit(c); });
        if (!valid) throw Error("a pattern's name is letters, digits and _");
        if (name == "down" || name == "dry" || name == "up") throw Error("'" + name + "' is a step, not a name");
        patterns[name] = wholeExpression(rest, patterns);
    } else if (first == "file") {
        std::string why;
        const std::string path(rest);
        if (!validatePackagePath(path, 128, &why)) throw Error("file: " + why);
        if (!hasExtension(path, ".mp3") && !hasExtension(path, ".wav")) throw Error("file: expected a .mp3 or .wav file");
        q.file = path;
    } else if (first == "tempo") {
        q.tempo = number(word(rest), 20.0, 400.0, "tempo");
        nothingLeft(rest);
    } else if (first == "offset") {
        q.offsetMs = number(word(rest), -5000.0, 5000.0, "offset");
        nothingLeft(rest);
    } else if (first == "level") {
        q.levelDb = number(word(rest), -60.0, 12.0, "level");
        nothingLeft(rest);
    } else if (first == "steps") {
        const double n = number(word(rest), 1, 64, "steps");
        if (n != std::floor(n)) throw Error("steps: expected a whole number");
        q.stepsPerBar = static_cast<uint32_t>(n);
        nothingLeft(rest);
    } else if (first == "bar") {
        const double bar = number(word(rest), 1, static_cast<double>(kMaxSequenceSteps), "bar");
        if (bar != std::floor(bar)) throw Error("bar: expected a whole number");
        if (word(rest) != "at") throw Error("expected: bar N at SECONDS");
        const double at = number(word(rest), 0.0, 36000.0, "at");
        nothingLeft(rest);
        if (!q.times.empty() && (bar <= q.times.back().bar || at <= q.times.back().atS)) throw Error("the bars and their times must increase");
        q.times.push_back({static_cast<uint32_t>(bar), at});
    } else if (first == "play") {
        const Steps more = wholeExpression(rest, patterns);
        if (q.steps.size() + more.size() > kMaxSequenceSteps) throw Error("more than " + std::to_string(kMaxSequenceSteps) + " steps");
        q.steps.insert(q.steps.end(), more.begin(), more.end());
    } else {
        throw Error("unknown word '" + std::string(first.substr(0, 32)) + "' (file, tempo, bar, offset, level, steps, play, or NAME = ...)");
    }
}

}  // namespace

bool parseSequence(std::string_view text, Sequence& out, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (text.size() > kMaxSequenceBytes) return fail("larger than " + std::to_string(kMaxSequenceBytes) + " bytes");
    Sequence q;
    std::map<std::string, Steps, std::less<>> patterns;
    for (int number = 1; !text.empty(); ++number) {
        const size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        line = line.substr(0, std::min(line.find('#'), line.size()));
        try {
            parseLine(line, q, patterns);
        } catch (const Error& e) {
            return fail("line " + std::to_string(number) + ": " + e.what());
        }
        // A pattern kept but never played costs memory too
        size_t held = 0;
        for (const auto& [name, steps] : patterns) held += steps.size();
        if (held > 4 * kMaxSequenceSteps) return fail("line " + std::to_string(number) + ": too many steps in the patterns");
    }
    if (q.file.empty()) return fail("no 'file' line");
    if (q.times.empty()) return fail("no 'bar 1 at SECONDS' line");
    if (q.steps.empty()) return fail("no 'play' line");
    out = std::move(q);
    return true;
}

std::unique_ptr<dsp::SongMap> makeSongMap(const Sequence& q, uint32_t sampleRate) {
    auto map = std::make_unique<dsp::SongMap>();
    map->stepsPerFrame = q.tempo * 4.0 / 60.0 / sampleRate;
    for (const Sequence::Time& t : q.times) map->anchors.push_back({(t.atS + q.offsetMs * 1e-3) * sampleRate, static_cast<double>(t.bar - 1) * q.stepsPerBar});
    map->steps = q.steps;
    for (const float s : q.steps) {
        if (s != dsp::SongMap::kOwnStep) map->highest = std::max(map->highest, s);
    }
    return map;
}

}  // namespace jamzero::config
