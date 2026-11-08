#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "audionode/network/aoo_runtime.hpp"
#include "audionode/sim/scenario.hpp"
#include "audionode/sim/simulator.hpp"

namespace {

void printUsage() {
    std::fprintf(stderr,
                 "usage: audio-node-sim --scenario <file.json> --out <dir> [options]\n"
                 "  --seed <n>        override the scenario seed\n"
                 "  --duration <s>    override the scenario duration in seconds\n"
                 "  --no-trace        do not write the Perfetto trace\n"
                 "  --quiet           suppress the console summary\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string scenarioPath, outDir;
    bool hasSeed = false, hasDuration = false, trace = true, quiet = false;
    uint64_t seed = 0;
    double duration = 0.0;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--scenario") scenarioPath = next("--scenario");
        else if (arg == "--out") outDir = next("--out");
        else if (arg == "--seed") { seed = std::strtoull(next("--seed"), nullptr, 10); hasSeed = true; }
        else if (arg == "--duration") { duration = std::strtod(next("--duration"), nullptr); hasDuration = true; }
        else if (arg == "--no-trace") trace = false;
        else if (arg == "--quiet") quiet = true;
        else if (arg == "--help" || arg == "-h") { printUsage(); return 0; }
        else { std::fprintf(stderr, "unknown argument: %s\n", arg.c_str()); printUsage(); return 2; }
    }
    if (scenarioPath.empty() || outDir.empty()) {
        printUsage();
        return 2;
    }

    // Many virtual nodes share one process: give AoO's real-time pool enough room
    audionode::network::initAooRuntime(64u << 20);

    audionode::sim::ScenarioSpec spec;
    std::string error;
    if (!audionode::sim::loadScenarioFile(scenarioPath, spec, &error)) {
        std::fprintf(stderr, "scenario error: %s\n", error.c_str());
        return 1;
    }
    if (hasSeed) spec.seed = seed;
    if (hasDuration) spec.durationSeconds = duration;

    audionode::sim::Simulator sim(spec);
    if (!sim.build(&error)) {
        std::fprintf(stderr, "build error: %s\n", error.c_str());
        return 1;
    }
    sim.run();
    if (!sim.writeOutputs(outDir, trace, &error)) {
        std::fprintf(stderr, "output error: %s\n", error.c_str());
        return 1;
    }

    if (!quiet) {
        std::printf("scenario '%s' (seed %llu, %.2f s simulated)\n", spec.name.c_str(),
                    static_cast<unsigned long long>(spec.seed), spec.durationSeconds);
        for (const auto& n : spec.nodes) {
            const auto stats = sim.node(n.name).session().stats();
            std::printf("  %-12s tx=%llu rx=%llu lost_blocks=%llu rx_underruns=%llu active_streams=%u\n", n.name.c_str(),
                        static_cast<unsigned long long>(stats.packetsSent),
                        static_cast<unsigned long long>(stats.packetsReceived),
                        static_cast<unsigned long long>(stats.blocksDropped),
                        static_cast<unsigned long long>(stats.rxQueueUnderruns), stats.activeStreams);
        }
        std::printf("results written to %s\n", outDir.c_str());
    }
    return 0;
}
