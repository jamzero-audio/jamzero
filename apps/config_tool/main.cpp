// Developer tool for configuration packages: validates a package directory.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

#include "audionode/config/package.hpp"
#include "audionode/config/paths.hpp"
#include "audionode/desktop/directory_file_source.hpp"

namespace fs = std::filesystem;
using audionode::config::PackageLimits;

namespace {

void usage() {
    std::fprintf(stderr,
                 "usage:\n"
                 "  config-tool validate <package-dir>\n"
                 "      runs the full import validation (schemas, models, impulse responses, memory)\n");
}

int validate(const std::string& dir) {
    audionode::desktop::DirectoryFileSource source(dir);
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
    usage();
    return 2;
}
