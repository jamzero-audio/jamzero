// Host runner of the room bench: room_bench [members 2-4] [seconds] [bit depth 16, 24, 32]
#include <cstdlib>

#include "room_bench.hpp"
#include "jamzero/network/aoo_runtime.hpp"

int main(int argc, char** argv) {
    jamzero::network::initAooRuntime(64u << 20);
    const int members = argc > 1 ? std::atoi(argv[1]) : 4;
    const double seconds = argc > 2 ? std::atof(argv[2]) : 10.0;
    const int bits = argc > 3 ? std::atoi(argv[3]) : 24;
    return jamzero::bench::runRoomBench(members, seconds, bits) ? 0 : 1;
}
