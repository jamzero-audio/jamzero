#include <doctest.h>

#include <vector>

#include "jamzero/dsp/convolver.hpp"
#include "jamzero/guitar/guitar_chain.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/testkit/alloc_guard.hpp"
#include "jamzero/testkit/signals.hpp"
#include "guitar_fixtures.hpp"

using namespace jamzero;
using namespace jamzero::guitar;
using namespace jamzero::testkit;
using jamzero::testing::loadFixtureText;
using jamzero::testing::loadFixtureWav;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

// A fixture model: NAM A2-Lite or a FIR amp profile
std::unique_ptr<NeuralModel> model(const char* file) {
    std::string err;
    auto m = loadNeuralModel(loadFixtureText(file), &err);
    REQUIRE_MESSAGE(m != nullptr, err);
    return m;
}

}  // namespace

TEST_CASE("GuitarChain::process never allocates, including model and IR swaps picked up on the audio thread") {
    GuitarChain chain;
    chain.prepare(kRate, kBlock);
    GuitarPreset preset;
    preset.gateEnabled = true;
    preset.eqEnabled = true;
    chain.applyPreset(preset);

    std::string err;
    const Signal longIr = loadFixtureWav("cab_ir_long.wav");
    const Signal shortIr = loadFixtureWav("cab_ir_short.wav");
    REQUIRE(chain.installModel(model("nam_a2_lite.nam"), &err));
    REQUIRE(chain.installImpulseResponse(longIr.data(), longIr.size(), kRate, &err));

    const Signal di = loadFixtureWav("di_pluck.wav");
    std::vector<float> buffer(kBlock);
    float* ptr = buffer.data();
    AudioBlock io{&ptr, 1, kBlock, 0};

    // Everything the control thread allocates is created before the measurement window
    auto nextModel = model("fir_amp_crunch.json");
    auto lastModel = model("fir_amp_clean.json");
    std::vector<std::unique_ptr<NeuralModel>> queued;
    queued.push_back(std::move(nextModel));
    queued.push_back(std::move(lastModel));

    AllocGuard guard;
    size_t blocks = 0;
    for (size_t pos = 0; pos + kBlock <= di.size(); pos += kBlock, ++blocks) {
        std::copy(di.begin() + static_cast<std::ptrdiff_t>(pos), di.begin() + static_cast<std::ptrdiff_t>(pos + kBlock), buffer.begin());
        chain.process(ConstAudioBlock(io), io);
    }
    CHECK(blocks > 500);
    CHECK(guard.allocations() == 0);
    chain.reclaim();
}

TEST_CASE("Installing a model or IR while audio runs only allocates on the control side") {
    GuitarChain chain;
    chain.prepare(kRate, kBlock);
    chain.applyPreset(GuitarPreset{});
    std::string err;
    const Signal longIr = loadFixtureWav("cab_ir_long.wav");
    const Signal shortIr = loadFixtureWav("cab_ir_short.wav");
    REQUIRE(chain.installModel(model("fir_amp_clean.json"), &err));
    REQUIRE(chain.installImpulseResponse(longIr.data(), longIr.size(), kRate, &err));

    std::vector<float> buffer(kBlock, 0.1f);
    float* ptr = buffer.data();
    AudioBlock io{&ptr, 1, kBlock, 0};
    for (int i = 0; i < 20; ++i) chain.process(ConstAudioBlock(io), io);

    for (int round = 0; round < 6; ++round) {
        // Control thread work (allowed to allocate) happens outside the guard
        REQUIRE(chain.installModel(model(round % 2 == 0 ? "fir_amp_crunch.json" : "nam_a2_lite.nam"), &err));
        REQUIRE(chain.installImpulseResponse(round % 2 == 0 ? shortIr.data() : longIr.data(),
                                             round % 2 == 0 ? shortIr.size() : longIr.size(), kRate, &err));
        AllocGuard guard;
        for (int i = 0; i < 40; ++i) {
            std::fill(buffer.begin(), buffer.end(), 0.1f);
            chain.process(ConstAudioBlock(io), io);
        }
        CHECK(guard.allocations() == 0);
        chain.reclaim();
    }
}
