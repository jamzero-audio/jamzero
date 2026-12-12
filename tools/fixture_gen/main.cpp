// Generates the deterministic guitar fixtures: the synthetic DI signal and the cabinet IRs.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>

#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "jamzero/testkit/wav.hpp"

using namespace jamzero::testkit;

namespace {

constexpr uint32_t kRate = 48000;

// splitmix64-based generator with a Box-Muller normal distribution
class Rng {
public:
    explicit Rng(uint64_t seed) : state_(seed) {}
    double uniform() {
        uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z ^= z >> 31;
        return (static_cast<double>(z >> 11) + 0.5) / 9007199254740992.0;
    }
    double normal() { return std::sqrt(-2.0 * std::log(uniform())) * std::cos(2.0 * std::acos(-1.0) * uniform()); }

private:
    uint64_t state_;
};

// Karplus-Strong plucks of an open E, A and D string mixed into one second of mono audio
Signal makeDi() {
    struct Note {
        double freq;
        double startS;
        double velocity;
    };
    const Note notes[] = {{82.41, 0.0, 1.0}, {110.0, 0.35, 0.7}, {146.83, 0.65, 0.9}};
    Signal out(kRate, 0.0f);
    Rng rng(7);
    for (const Note& n : notes) {
        const size_t delay = static_cast<size_t>(std::lround(kRate / n.freq));
        std::vector<double> line(delay);
        for (auto& v : line) v = (rng.uniform() * 2.0 - 1.0) * n.velocity;
        size_t pos = 0;
        for (size_t i = static_cast<size_t>(n.startS * kRate); i < out.size(); ++i) {
            const size_t next = (pos + 1) % delay;
            const double y = line[pos];
            line[pos] = 0.996 * 0.5 * (line[pos] + line[next]);
            pos = next;
            out[i] += static_cast<float>(y);
        }
    }
    const double pk = peak(out);
    for (auto& v : out) v = static_cast<float>(v * 0.5 / pk);
    return out;
}

// Decaying, band-limited noise: a stand-in for a guitar cabinet; scaled so the L1 norm is 1.2
Signal makeCabinetIr(size_t taps, double tauSamples, uint64_t seed) {
    Rng rng(seed);
    Signal ir(taps);
    double lp1 = 0.0, lp2 = 0.0, hp = 0.0;
    for (size_t n = 0; n < taps; ++n) {
        const double noise = rng.normal() * std::exp(-static_cast<double>(n) / tauSamples);
        lp1 += 0.35 * (noise - lp1);
        lp2 += 0.35 * (lp1 - lp2);
        hp += 0.01 * (lp2 - hp);
        ir[n] = static_cast<float>(lp2 - hp);
    }
    ir[0] += 0.5f;
    double l1 = 0.0;
    for (float v : ir) l1 += std::fabs(v);
    for (auto& v : ir) v = static_cast<float>(v * 1.2 / l1);
    return ir;
}

bool writeMono(const std::filesystem::path& path, const Signal& s, WavFormat format) {
    WavData d;
    d.sampleRate = kRate;
    d.channels = {s};
    std::string err;
    if (!writeWav(path.string(), d, format, &err)) {
        std::cerr << err << "\n";
        return false;
    }
    return true;
}

// Rounds a signal to the precision of the stored format so references match what the files hold
Signal quantized(const Signal& s, WavFormat format) {
    WavData d;
    d.sampleRate = kRate;
    d.channels = {s};
    WavData back;
    parseWav(serializeWav(d, format), back);
    return back.channels[0];
}

}  // namespace

int main(int argc, char** argv) {
    const std::filesystem::path dir = argc > 1 ? argv[1] : "tests/fixtures/guitar";
    std::filesystem::create_directories(dir);

    const Signal di = quantized(makeDi(), WavFormat::Pcm16);
    bool ok = writeMono(dir / "di_pluck.wav", di, WavFormat::Pcm16);

    const Signal shortIr = quantized(makeCabinetIr(96, 30.0, 11), WavFormat::Pcm24);
    const Signal longIr = quantized(makeCabinetIr(3000, 450.0, 12), WavFormat::Pcm24);
    ok = writeMono(dir / "cab_ir_short.wav", shortIr, WavFormat::Pcm24) && ok;
    ok = writeMono(dir / "cab_ir_long.wav", longIr, WavFormat::Pcm24) && ok;

    return ok ? 0 : 1;
}
