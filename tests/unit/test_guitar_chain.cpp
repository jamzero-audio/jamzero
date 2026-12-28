#include <doctest.h>

#include <algorithm>
#include <cmath>

#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/dsp/delay_effect.hpp"
#include "jamzero/guitar/effect_table.hpp"
#include "jamzero/guitar/guitar_chain.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/guitar/offline.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/reference_models.hpp"
#include "jamzero/testkit/signals.hpp"
#include "guitar_fixtures.hpp"

using namespace jamzero;
using namespace jamzero::guitar;
using namespace jamzero::testkit;
using jamzero::testing::loadFixtureText;
using jamzero::testing::loadFixtureWav;

namespace {

constexpr uint32_t kRate = 48000;

// The NAM A2-Lite model alone, block by block, on the engine the chain runs
Signal renderModel(const Signal& in, uint32_t block) {
    std::string err;
    auto model = loadNeuralModel(loadFixtureText("nam_a2_lite.nam"), &err);
    REQUIRE_MESSAGE(model != nullptr, err);
    Signal out(in.size());
    for (size_t pos = 0; pos < in.size(); pos += block) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(block, in.size() - pos));
        model->process(in.data() + pos, out.data() + pos, n);
    }
    return out;
}

// Chain with the NAM A2-Lite model and the long cabinet installed
std::unique_ptr<GuitarChain> makeChain(uint32_t block, const GuitarPreset& preset, bool amp = true, bool cab = true) {
    auto chain = std::make_unique<GuitarChain>();
    chain->prepare(kRate, block);
    chain->applyPreset(preset);
    std::string err;
    if (amp) {
        auto model = loadNeuralModel(loadFixtureText("nam_a2_lite.nam"), &err);
        REQUIRE_MESSAGE(model != nullptr, err);
        REQUIRE_MESSAGE(chain->installModel(std::move(model), &err), err);
    }
    if (cab) {
        const Signal ir = loadFixtureWav("cab_ir_long.wav");
        REQUIRE_MESSAGE(chain->installImpulseResponse(ir.data(), ir.size(), kRate, &err), err);
    }
    return chain;
}

}  // namespace

TEST_CASE("Chain with every stage bypassed is transparent") {
    GuitarPreset preset;
    preset.noiseEnabled = false;
    preset.ampEnabled = false;
    preset.cabEnabled = false;
    auto chain = makeChain(64, preset);
    const Signal di = loadFixtureWav("di_pluck.wav");
    const Signal out = renderOffline(*chain, kRate, di, 64);
    CHECK(maxAbsDiff(di, out) < 1e-6);
}

TEST_CASE("Chain matches the model alone and the model followed by a direct convolution with the cabinet") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    const Signal goldenAmp = renderModel(di, 64);
    const Signal goldenChain = referenceFir(goldenAmp, loadFixtureWav("cab_ir_long.wav"));

    for (const uint32_t block : {64u, 128u, 256u}) {
        CAPTURE(block);
        GuitarPreset ampOnly;
        ampOnly.noiseEnabled = false;  // the references have no noise reduction
        ampOnly.cabEnabled = false;
        auto a = makeChain(block, ampOnly);
        CHECK(snrDb(goldenAmp, renderOffline(*a, kRate, di, block)) > 75.0);

        GuitarPreset full;
        full.noiseEnabled = false;
        auto c = makeChain(block, full);
        CHECK(c->latencySamples() == 0);
        const Signal out = renderOffline(*c, kRate, di, block);
        REQUIRE(out.size() == goldenChain.size());
        CHECK(snrDb(goldenChain, out) > 70.0);
        CHECK(peak(out) <= 1.0);
    }
}

TEST_CASE("Chain output does not depend on the processing block size") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    GuitarPreset preset;
    auto a = makeChain(64, preset);
    auto b = makeChain(256, preset);
    CHECK(snrDb(renderOffline(*a, kRate, di, 64), renderOffline(*b, kRate, di, 256)) > 70.0);
}

TEST_CASE("Preset gains scale the output") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    GuitarPreset base;
    auto ref = makeChain(64, base);
    const Signal baseline = renderOffline(*ref, kRate, di, 64);

    GuitarPreset quieter = base;
    quieter.outputGainDb = -6.0206f;
    auto q = makeChain(64, quieter);
    const Signal half = renderOffline(*q, kRate, di, 64);
    Signal expected = baseline;
    for (auto& v : expected) v *= 0.5f;
    CHECK(snrDb(expected, half) > 60.0);
}

TEST_CASE("A pitch stage before the amp shifts a tone ahead of the amp and is transparent when off") {
    const Signal tone = makeSine(220.0, 0.3, kRate, kRate);
    GuitarPreset off;
    off.noiseEnabled = false;
    off.ampEnabled = false;
    off.cabEnabled = false;
    auto plain = makeChain(64, off, false, false);
    const Signal dry = renderOffline(*plain, kRate, tone, 64);
    CHECK(snrDb(tone, dry) > 90.0);

    GuitarPreset on = off;
    StageSettings pitch = defaultStage(dsp::StageType::Pitch);
    pitch.params[0] = 12.0f;
    pitch.params[1] = 100.0f;
    pitch.params[3] = 0.0f;
    pitch.params[4] = 0.0f;
    REQUIRE(appendStage(on.pre, pitch));
    auto shifted = makeChain(64, on, false, false);
    const Signal out = renderOffline(*shifted, kRate, tone, 64);
    // An octave up crosses zero twice as often as the input in the settled second half
    auto crossings = [](const Signal& x) {
        int n = 0;
        for (size_t i = x.size() / 2 + 1; i < x.size(); ++i) n += (x[i - 1] < 0.0f) != (x[i] < 0.0f);
        return n;
    };
    CHECK(crossings(out) == doctest::Approx(2.0 * crossings(tone)).epsilon(0.05));
}

TEST_CASE("Preset changes at runtime keep the audio finite and continuous") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    GuitarPreset preset;
    auto chain = makeChain(64, preset);
    Signal out(di.size());
    float* ptr = nullptr;
    std::vector<float> block(64);
    ptr = block.data();
    AudioBlock io{&ptr, 1, 64, 0};
    for (size_t pos = 0, n = 0; pos + 64 <= di.size(); pos += 64, ++n) {
        std::copy(di.begin() + pos, di.begin() + pos + 64, block.begin());
        if (n % 100 == 50) {
            preset.ampEnabled = !preset.ampEnabled;
            preset.cabEnabled = !preset.cabEnabled;
            chain->applyPreset(preset);
        }
        chain->process(ConstAudioBlock(io), io);
        std::copy(block.begin(), block.end(), out.begin() + pos);
    }
    for (float v : out) REQUIRE(std::isfinite(v));
    CHECK(peak(out) <= 1.5);
    // Toggling bypass must not click: no sample step bigger than the loudest stage output allows
    double maxStep = 0.0;
    for (size_t i = 1; i < out.size(); ++i) maxStep = std::max(maxStep, static_cast<double>(std::fabs(out[i] - out[i - 1])));
    CHECK(maxStep < 1.5);
}

TEST_CASE("Chain cost estimate counts only the enabled stages") {
    GuitarPreset both;
    auto full = makeChain(64, both);
    GuitarPreset ampOnly;
    ampOnly.cabEnabled = false;
    auto amp = makeChain(64, ampOnly);
    GuitarPreset none;
    none.ampEnabled = false;
    none.cabEnabled = false;
    auto idle = makeChain(64, none);

    const CostEstimate f = full->estimateCost(), a = amp->estimateCost(), n = idle->estimateCost();
    CHECK(f.macsPerSample > a.macsPerSample);
    CHECK(a.macsPerSample > n.macsPerSample);
    CHECK(f.totalBytes() > a.totalBytes());
}

TEST_CASE("Cycle model turns operation counts into a budget share") {
    CostEstimate c;
    c.macsPerSample = 900.0;
    c.otherOpsPerSample = 120.0;
    CycleModel m;
    const double frac = m.budgetFraction(c, 64, kRate);
    CHECK(frac > 0.0);
    CHECK(frac == doctest::Approx(m.cyclesPerSample(c) * kRate / m.cpuHz));
    m.memoryStallFactor = 2.0;
    CHECK(m.budgetFraction(c, 64, kRate) == doctest::Approx(2.0 * frac));
}

TEST_CASE("the effect table reads and writes the preset") {
    GuitarPreset p;
    // An empty preset lists the core effects and one "add" row per zone
    auto layout = effectLayout(p);
    REQUIRE(layout.size() == 8);
    CHECK(layout[2].kind == EntryKind::AddPre);
    CHECK(layout[6].kind == EntryKind::AddPost);
    CHECK(effectIsSlot(p, 2));
    CHECK_FALSE(effectIsSlot(p, 1));

    // Every stage type can be placed on the add rows and keeps what is written at both ends of its range
    for (int t = 1; t < static_cast<int>(dsp::StageType::Count); ++t) {
        const auto type = static_cast<dsp::StageType>(t);
        if (!dsp::stageTypeBuilt(type)) continue;  // left out of this build (the ESP32-P4 configuration)
        GuitarPreset q;
        REQUIRE(setEffectType(q, 2, type));
        CHECK(effectType(q, 2) == type);
        const EffectInfo& info = effectInfo(q, 2);
        CHECK(info.paramCount > 0);
        CHECK(stageTypeFromId(info.id) == type);
        for (int i = 0; i < info.paramCount; ++i) {
            const EffectParamInfo& pi = info.params[i];
            CHECK(pi.min < pi.max);
            CHECK(pi.step > 0.0f);
            CHECK(pi.def >= pi.min);
            CHECK(pi.def <= pi.max);
            setEffectParam(q, 2, i, pi.min);
            CHECK(effectParam(q, 2, i) == pi.min);
            setEffectParam(q, 2, i, pi.max);
            CHECK(effectParam(q, 2, i) == pi.max);
        }
    }

    // Core effects behave as before
    for (int e = 0; e < static_cast<int>(CoreEffect::Count); ++e) {
        const EffectInfo& info = coreInfo(static_cast<CoreEffect>(e));
        for (int i = 0; i < info.paramCount; ++i) {
            setCoreParam(p, static_cast<CoreEffect>(e), i, info.params[i].min);
            CHECK(coreParam(p, static_cast<CoreEffect>(e), i) == info.params[i].min);
        }
    }
    setEffectEnabled(p, 1, false);  // the noise block
    CHECK_FALSE(p.noiseEnabled);
    setEffectParam(p, 1, 1, 1.0f);  // its hard gate
    CHECK(p.gateEnabled);
    setEffectParam(p, 1, 4, 1.0f);
    CHECK(p.noise.mainsHz == 60.0f);
    setEffectEnabled(p, 0, false);  // trim cannot be switched
    CHECK(effectEnabled(p, 0));
    CHECK(effectParam(p, 99, 0) == 0.0f);
    CHECK(effectParam(p, 1, 9) == 0.0f);
}

TEST_CASE("stage zones grow to four, shrink, and keep the layout in signal order") {
    GuitarPreset p;
    for (int i = 0; i < kMaxStagesPerZone; ++i) CHECK(appendStage(p.pre, defaultStage(dsp::StageType::DelaySingle)));
    CHECK_FALSE(appendStage(p.pre, defaultStage(dsp::StageType::Pitch)));
    CHECK_FALSE(appendStage(p.post, defaultStage(dsp::StageType::None)));
    CHECK(appendStage(p.post, defaultStage(dsp::StageType::Pitch)));
    auto layout = effectLayout(p);
    // trim, gate, 4 pre (full: no add row), amp, cab, eq, 1 post, add, output
    REQUIRE(layout.size() == 2 + 4 + 3 + 1 + 1 + 1);
    CHECK(layout[2].kind == EntryKind::PreStage);
    CHECK(layout[5].kind == EntryKind::PreStage);
    CHECK(layout[6].kind == EntryKind::Core);
    CHECK(layout[9].kind == EntryKind::PostStage);
    CHECK(layout[10].kind == EntryKind::AddPost);
    CHECK(layout[11].kind == EntryKind::Core);

    // Replacing a stage keeps its slot, None removes it
    CHECK(setEffectType(p, 3, dsp::StageType::DelayRhythm));
    CHECK(effectType(p, 3) == dsp::StageType::DelayRhythm);
    CHECK(setEffectType(p, 2, dsp::StageType::None));
    CHECK(p.pre.count == 3);
    CHECK(effectType(p, 2) == dsp::StageType::DelayRhythm);
    CHECK_FALSE(setEffectType(p, 0, dsp::StageType::Pitch));  // trim is not a slot
}

TEST_CASE("stages are part of the chain cost estimate") {
    GuitarPreset p;
    p.ampEnabled = false;
    p.cabEnabled = false;
    auto none = makeChain(64, p, false, false);
    StageSettings echo = defaultStage(dsp::StageType::DelayRhythm);
    REQUIRE(appendStage(p.post, echo));
    auto with = makeChain(64, p, false, false);
    const CostEstimate a = none->estimateCost(), b = with->estimateCost();
    CHECK(b.macsPerSample + b.otherOpsPerSample > a.macsPerSample + a.otherOpsPerSample);
    CHECK(b.stateBytes > a.stateBytes);
}

TEST_CASE("moveStage moves a stage within its zone and across the amp when the other zone has room") {
    using namespace jamzero::guitar;
    GuitarPreset p;
    appendStage(p.pre, defaultStage(dsp::StageType::DelaySingle));
    appendStage(p.pre, defaultStage(dsp::StageType::Pitch));
    // Rows: trim, gate, delay, pitch, add, amp, cab, eq, add, output
    CHECK(moveStage(p, 2, -1) == -1);           // the first stage cannot go before the gate
    CHECK(moveStage(p, 0, 1) == -1);            // the trim is not a stage
    CHECK(moveStage(p, 2, 2) == -1);            // one place at a time
    CHECK(moveStage(p, 2, 1) == 3);
    CHECK(p.pre.items[0].type == dsp::StageType::Pitch);
    const int row = moveStage(p, 3, 1);         // the delay crosses the amp
    CHECK(p.pre.count == 1);
    REQUIRE(p.post.count == 1);
    CHECK(p.post.items[0].type == dsp::StageType::DelaySingle);
    CHECK(effectType(p, row) == dsp::StageType::DelaySingle);
    CHECK(moveStage(p, row, 1) == -1);          // the last stage of the chain
    // A full zone refuses a stage from the other one
    for (int i = 0; i < 3; ++i) appendStage(p.pre, defaultStage(dsp::StageType::FuzzMaker));
    CHECK(moveStage(p, row, -1) == -1);
    CHECK(stageCategory(dsp::StageType::DelayDual).id == std::string("delay"));
    CHECK(std::string(stageModelName(dsp::StageType::DelayDual)) == "Dual");
    CHECK(stageMainParams(dsp::StageType::DelaySingle) == 6);
    CHECK(stageMainParams(dsp::StageType::FuzzMaker) == 5);
    CHECK(stageMainParams(dsp::StageType::Pitch) == 0);
    CHECK(stageTypeFromId("compressor") == dsp::StageType::Compressor);
    CHECK(stageCategory(dsp::StageType::Compressor).id == std::string("dynamics"));
    CHECK(stageMainParams(dsp::StageType::Compressor) == 3);
    CHECK(stageTypeFromId("phaser_90") == dsp::StageType::Phaser90);
    CHECK(stageCategory(dsp::StageType::Phaser90).id == std::string("modulation"));
    CHECK(stageMainParams(dsp::StageType::Phaser90) == 1);
    CHECK(stageCategory(stageTypeFromId("centaur")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("screamer")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("super_drive")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("big_fuzz")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("round_fuzz")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("remy_drive")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("metal_2")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("morning_drive")).id == std::string("drive"));
    CHECK(stageCategory(stageTypeFromId("synth_sequencer")).id == std::string("pitch"));
    for (const char* id : {"pitch_sequencer", "synth_sequencer"}) {
        int count = 0, first = 0;
        REQUIRE(stageSteps(stageTypeFromId(id), count, first));
        const EffectInfo& info = stageTypeInfo(stageTypeFromId(id));
        CHECK(info.params[count].key == std::string("steps"));
        CHECK(info.params[first].key == std::string("step_1"));
        CHECK(info.paramCount == first + 16);
    }
    CHECK(stageCategory(stageTypeFromId("delay_crystal")).id == std::string("delay"));
    for (const char* id : {"chorus", "tremolo"}) {
        CHECK(stageCategory(stageTypeFromId(id)).id == std::string("modulation"));
        CHECK(stageMainParams(stageTypeFromId(id)) == 2);
    }
    CHECK(stageCategory(stageTypeFromId("spread")).id == std::string("modulation"));
    CHECK(stageCategory(stageTypeFromId("equalizer")).id == std::string("eq"));
    CHECK(stageMainParams(dsp::StageType::Equalizer) == 4);
    CHECK(stageTypeFromId("treble_booster") == dsp::StageType::TrebleBooster);
    CHECK(stageCategory(dsp::StageType::TrebleBooster).id == std::string("drive"));
}

namespace {

// Runs the chain on two channels carrying the same guitar; returns both outputs
std::pair<Signal, Signal> runStereo(GuitarChain& chain, const Signal& in, uint32_t block) {
    Signal l(in), r(in);
    for (size_t offset = 0; offset + block <= in.size(); offset += block) {
        float* chans[2] = {l.data() + offset, r.data() + offset};
        AudioBlock io{chans, 2, block, offset};
        chain.process(ConstAudioBlock(io), io);
    }
    return {l, r};
}

}  // namespace

TEST_CASE("the chain turns stereo after a reverb and a mono stage after it hears the mean of the two sides") {
    const Signal in = makeSine(220.0, 0.3, kRate, kRate);
    GuitarPreset base;
    base.cabEnabled = false;
    base.ampEnabled = false;

    // Without a stereo stage both channels carry the same signal
    {
        auto chain = makeChain(64, base, false, false);
        const auto [l, r] = runStereo(*chain, in, 64);
        CHECK(l == r);
    }
    // A reverb last: two different sides
    GuitarPreset wide = base;
    REQUIRE(appendStage(wide.post, defaultStage(dsp::StageType::Reverb)));
    {
        auto chain = makeChain(64, wide, false, false);
        const auto [l, r] = runStereo(*chain, in, 64);
        CHECK(l != r);
    }
    // A delay after the reverb keeps its two sides
    GuitarPreset kept = wide;
    StageSettings echo = defaultStage(dsp::StageType::DelaySingle);
    echo.params[dsp::DelayEffect::kSingleMix] = 0.0f;  // the delay passes what it hears
    REQUIRE(appendStage(kept.post, echo));
    {
        auto chain = makeChain(64, kept, false, false);
        auto reference = makeChain(64, wide, false, false);
        CHECK(runStereo(*chain, in, 64) == runStereo(*reference, in, 64));
    }
    // A spread after the reverb keeps the two sides, and their sum
    GuitarPreset spread = wide;
    REQUIRE(appendStage(spread.post, defaultStage(dsp::StageType::Spread)));
    {
        auto chain = makeChain(64, spread, false, false);
        auto reference = makeChain(64, wide, false, false);
        const auto [l, r] = runStereo(*chain, in, 64);
        const auto [refL, refR] = runStereo(*reference, in, 64);
        CHECK(l != refL);
        double worst = 0.0;
        for (size_t i = 0; i < in.size(); ++i) worst = std::max(worst, std::fabs((static_cast<double>(l[i]) + r[i]) - (static_cast<double>(refL[i]) + refR[i])));
        CHECK(worst < 1.0e-6);
    }
    // Before a mono stage or the amp it does nothing: its two sides sum to what it was given
    GuitarPreset before = base;
    REQUIRE(appendStage(before.pre, defaultStage(dsp::StageType::Spread)));
    {
        auto chain = makeChain(64, before, false, false);
        auto reference = makeChain(64, base, false, false);
        const auto l = runStereo(*chain, in, 64).first, ref = runStereo(*reference, in, 64).first;
        double worst = 0.0;
        for (size_t i = 0; i < in.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(l[i]) - ref[i]));
        CHECK(worst < 1.0e-6);
    }
    // A tremolo after the reverb: one signal on both sides again, the mean of the room
    GuitarPreset folded = wide;
    StageSettings still = defaultStage(dsp::StageType::Tremolo);
    still.params[1] = 0.0f;  // no depth
    REQUIRE(appendStage(folded.post, still));
    {
        auto chain = makeChain(64, folded, false, false);
        auto reference = makeChain(64, wide, false, false);
        const auto [l, r] = runStereo(*chain, in, 64);
        const auto [refL, refR] = runStereo(*reference, in, 64);
        CHECK(l == r);
        double worst = 0.0;
        for (size_t i = 0; i < in.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(l[i]) - 0.5 * (refL[i] + refR[i])));
        CHECK(worst < 1.0e-6);
    }
    // One channel: the reverb gives the mono room
    {
        auto chain = makeChain(64, wide, false, false);
        Signal mono(in);
        for (size_t offset = 0; offset + 64 <= mono.size(); offset += 64) {
            float* p = mono.data() + offset;
            AudioBlock io{&p, 1, 64, offset};
            chain->process(ConstAudioBlock(io), io);
        }
        for (float v : mono) REQUIRE(std::isfinite(v));
    }
}

TEST_CASE("the noise reduction follows the gain of what comes after it, and stands aside for an amp that reduces noise") {
    // Quiet noise (-70 dBFS) for a second: without an amp the stages after the noise block add no gain
    const Signal quiet = makeNoise(0.0003, kRate, 7);
    GuitarPreset plain;
    plain.ampEnabled = false;
    plain.cabEnabled = false;
    auto bare = makeChain(64, plain, false, false);
    renderOffline(*bare, kRate, quiet, 64);
    CHECK(std::fabs(bare->followingGainDb()) < 1.0f);

    // With the NAM model the measured gain is the model's on quiet signals
    GuitarPreset withAmp;
    withAmp.cabEnabled = false;
    auto amped = makeChain(64, withAmp, true, false);
    renderOffline(*amped, kRate, quiet, 64);
    CHECK(std::fabs(amped->followingGainDb()) > 1.0f);
    CHECK(std::isfinite(amped->followingGainDb()));

    // A FIR profile whose own noise gate is up: the chain's reduction stands aside (its hum memory is not counted)
    const EffectInfo& knobs = ampKnobsInfo();
    int gateKnob = -1;
    for (int i = 0; i < knobs.paramCount; ++i) {
        if (std::string(knobs.params[i].key) == "noise_gate") gateKnob = i;
    }
    REQUIRE(gateKnob >= 0);
    GuitarPreset fir;
    fir.amp.count = knobs.paramCount;
    GuitarChain a, b;
    a.prepare(kRate, 64);
    b.prepare(kRate, 64);
    a.applyPreset(fir);
    fir.amp.values[static_cast<size_t>(gateKnob)] = 0.12f;  // a gate that hardly acts does not count
    b.applyPreset(fir);
    CHECK(a.estimateCost().stateBytes == b.estimateCost().stateBytes);
    fir.amp.values[static_cast<size_t>(gateKnob)] = 5.0f;
    b.applyPreset(fir);
    CHECK(a.estimateCost().stateBytes == b.estimateCost().stateBytes + kRate / 50 * sizeof(float));
}
