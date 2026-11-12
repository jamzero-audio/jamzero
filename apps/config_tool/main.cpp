// Developer tool for configuration packages: writes manifests with hashes and validates a package directory.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

#include "audionode/config/package.hpp"
#include "audionode/config/paths.hpp"
#include "audionode/config/sha256.hpp"
#include "audionode/host/directory_file_source.hpp"

namespace fs = std::filesystem;
using audionode::config::PackageLimits;

namespace {

void usage() {
    std::fprintf(stderr,
                 "usage:\n"
                 "  config-tool manifest <package-dir> [--name <text>] [--version <text>]\n"
                 "      lists every .json/.nam/.wav file of the directory in manifest.json with size and SHA-256\n"
                 "  config-tool validate <package-dir>\n"
                 "      runs the full import validation (schemas, hashes, models, impulse responses, memory)\n");
}

int writeManifest(const std::string& dir, const std::string& name, const std::string& version) {
    std::vector<std::string> paths;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const std::string rel = fs::relative(it->path(), dir).generic_string();
        if (rel == "manifest.json") continue;
        if (!audionode::config::hasExtension(rel, ".json") && !audionode::config::hasExtension(rel, ".nam") &&
            !audionode::config::hasExtension(rel, ".wav")) {
            continue;
        }
        paths.push_back(rel);
    }
    if (ec) {
        std::fprintf(stderr, "cannot read %s: %s\n", dir.c_str(), ec.message().c_str());
        return 1;
    }
    std::sort(paths.begin(), paths.end());

    nlohmann::json files = nlohmann::json::array();
    for (const std::string& rel : paths) {
        std::string why;
        if (!audionode::config::validatePackagePath(rel, 128, &why)) {
            std::fprintf(stderr, "%s: %s\n", rel.c_str(), why.c_str());
            return 1;
        }
        std::ifstream f(fs::path(dir) / rel, std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        files.push_back({{"path", rel}, {"size", bytes.size()}, {"sha256", audionode::config::sha256Hex(bytes.data(), bytes.size())}});
    }
    const nlohmann::json manifest = {{"schema_version", 1}, {"name", name}, {"version", version}, {"files", files}};
    std::ofstream out(fs::path(dir) / "manifest.json", std::ios::trunc);
    out << manifest.dump(2) << "\n";
    std::printf("wrote %s/manifest.json (%zu files)\n", dir.c_str(), paths.size());
    return out ? 0 : 1;
}

int validate(const std::string& dir) {
    audionode::host::DirectoryFileSource source(dir);
    audionode::config::LoadedPackage package;
    audionode::config::PackageReport report;
    const bool ok = audionode::config::loadPackage(source, PackageLimits{}, package, report);

    for (const auto& w : report.warnings) std::printf("warning: %s\n", w.c_str());
    for (const auto& e : report.errors) std::printf("error: %s\n", e.c_str());
    if (!ok) {
        std::printf("INVALID\n");
        return 1;
    }
    std::printf("OK: %s (%s mode, %zu preset(s), %zu room(s))\n", package.config.name.c_str(),
                audionode::domain::deviceModeName(package.config.mode), package.presets.size(), package.config.rooms.size());
    // Estimates come from the documented operation-count model, not from measurements
    for (const auto& p : report.presets) {
        std::printf("  preset %-16s estimated %.0f%% of a block deadline, %llu bytes (Estimated)\n", p.id.c_str(),
                    p.budgetFraction * 100.0, static_cast<unsigned long long>(p.cost.totalBytes()));
    }
    if (!report.presets.empty()) {
        std::printf("  peak memory while switching presets: %llu bytes (Estimated)\n",
                    static_cast<unsigned long long>(report.peakBytes));
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        usage();
        return 2;
    }
    const std::string command = argv[1];
    const std::string dir = argv[2];
    if (command == "validate") return validate(dir);
    if (command == "manifest") {
        std::string name = fs::path(dir).filename().string(), version = "1.0";
        for (int i = 3; i + 1 < argc; i += 2) {
            const std::string arg = argv[i];
            if (arg == "--name") name = argv[i + 1];
            else if (arg == "--version") version = argv[i + 1];
            else {
                usage();
                return 2;
            }
        }
        return writeManifest(dir, name, version);
    }
    usage();
    return 2;
}
