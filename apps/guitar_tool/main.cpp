// guitar-tool: runs a guitar WAV through the RTNeural amp and cabinet IR, and reports cost estimates.
//   guitar-tool process --in di.wav --model amp.json [--ir cab.wav] --out out.wav [options]
//   guitar-tool report  --model amp.json [--ir cab.wav] --out <dir> [options]
//   guitar-tool pitch   --in di.wav [--channel n] [--ref 440] [--csv trace.csv]   (tuner trace, no model needed)
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "audionode/dsp/reverb_effect.hpp"
#include "audionode/guitar/effect_table.hpp"
#include "audionode/guitar/guitar_chain.hpp"
#include "audionode/guitar/offline.hpp"
#include "audionode/metrics/json_writer.hpp"
#include "audionode/metrics/report.hpp"
#include "audionode/metrics/stats.hpp"
#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/signals.hpp"
#include "audionode/testkit/wav.hpp"
#include "audionode/tuner/pitch_detector.hpp"
#include "audionode/tuner/tuner_engine.hpp"

using namespace audionode;

namespace {

void usage() {
    std::fprintf(stderr,
                 "usage:\n"
                 "  guitar-tool process --in <di.wav> --model <amp.json> --out <out.wav> [options]\n"
                 "  guitar-tool report  --model <amp.json> --out <dir> [options]\n"
                 "  guitar-tool pitch   --in <di.wav> [--channel <n>] [--ref <Hz>] [--csv <trace.csv>]\n"
                 "options:\n"
                 "  --ir <cab.wav>       cabinet impulse response (same sample rate as the input)\n"
                 "  --ir-normalize       scale the IR to unit energy\n"
                 "  --ir-max <samples>   longest accepted IR (default 8192)\n"
                 "  --trim-db <dB>       input trim (default 0)\n"
                 "  --out-gain-db <dB>   output gain (default 0)\n"
                 "  --gate-db <dB>       enable the noise gate with this threshold\n"
                 "  --whammy <semitones> pitch stage before the amp: one voice (-24..24)\n"
                 "  --whammy-mix <0..1>  share of the shifted voice, the rest is dry (default 1)\n"
                 "  --harmony <semitones> second pitch voice at the same level as the first (-24..24)\n"
                 "  --fuzz <v,g,c,d,s>   Fuzz Factory before the amp: volume, gate, comp, drive, stab (0..10 each; \"default\" for the pedal defaults)\n"
                 "  --delay <ms>         echo after the EQ (a single delay unless --delay-type says otherwise)\n"
                 "  --delay-type <name>  single (default), dual, twotap, serial or rhythm\n"
                 "  --delay-repeats <percent>  feedback of the echo (default of the type)\n"
                 "  --delay-level <percent>    mix of the echo (default of the type)\n"
                 "  --reverb <seconds>   reverb after the delay (decay time; the Ambience ignores it)\n"
                 "  --reverb-type <name> reverb (default), ambience or spring\n"
                 "  --reverb-mix <percent>     mix of the reverb (default of the type)\n"
                 "  --block <frames>     processing block size (default 64)\n"
                 "  --cpu-mhz <MHz>      core clock for the cycle budget estimate (default 360)\n"
                 "  --accurate           use libm activations instead of the fast approximation\n"
                 "  --engine <name>      native (default) or rtneural (host reference)\n"
                 "  --knob <key>=<value> knob of a model that has knobs (FIR amp profile), repeatable: gain=6.5, bass=-2, volume=3\n"
                 "  --allow-clip         do not fail when the output exceeds full scale\n");
}

bool readFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

struct Options {
    std::string command, in, model, ir, out;
    bool irNormalize = false, allowClip = false, accurate = false;
    guitar::NeuralEngine engine = guitar::NeuralEngine::Native;
    uint32_t irMax = 8192, block = 64;
    float trimDb = 0.0f, outGainDb = 0.0f;
    std::vector<std::pair<std::string, float>> knobs;  // --knob key=value
    bool gate = false;
    float gateDb = -60.0f;
    bool whammy = false;
    float whammySemitones = 0.0f, whammyMix = 1.0f;
    bool harmony = false;
    float harmonySemitones = 0.0f;
    bool fuzz = false;
    float fuzzKnobs[5] = {6.0f, 0.0f, 5.0f, 5.0f, 3.7f};
    bool delay = false;
    float delayMs = 380.0f, delayRepeats = -1.0f, delayLevel = -1.0f;  // negative = the type's default
    dsp::StageType delayType = dsp::StageType::DelaySingle;
    bool reverb = false;
    float reverbDecay = 2.2f, reverbMix = -1.0f;  // negative = the type's default
    dsp::StageType reverbType = dsp::StageType::Reverb;
    double cpuMhz = 360.0;
};

bool parseArgs(int argc, char** argv, Options& o) {
    if (argc < 2) return false;
    o.command = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (a == "--ir-normalize") o.irNormalize = true;
        else if (a == "--allow-clip") o.allowClip = true;
        else if (a == "--accurate") o.accurate = true;
        else if (!(v = next())) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); return false; }
        else if (a == "--engine") {
            if (std::string(v) == "native") o.engine = guitar::NeuralEngine::Native;
            else if (std::string(v) == "rtneural") o.engine = guitar::NeuralEngine::RTNeural;
            else { std::fprintf(stderr, "unknown engine %s\n", v); return false; }
        }
        else if (a == "--in") o.in = v;
        else if (a == "--model") o.model = v;
        else if (a == "--ir") o.ir = v;
        else if (a == "--out") o.out = v;
        else if (a == "--ir-max") o.irMax = static_cast<uint32_t>(std::strtoul(v, nullptr, 10));
        else if (a == "--block") o.block = static_cast<uint32_t>(std::strtoul(v, nullptr, 10));
        else if (a == "--trim-db") o.trimDb = std::strtof(v, nullptr);
        else if (a == "--out-gain-db") o.outGainDb = std::strtof(v, nullptr);
        else if (a == "--gate-db") { o.gate = true; o.gateDb = std::strtof(v, nullptr); }
        else if (a == "--whammy") { o.whammy = true; o.whammySemitones = std::strtof(v, nullptr); }
        else if (a == "--whammy-mix") o.whammyMix = std::strtof(v, nullptr);
        else if (a == "--harmony") { o.harmony = true; o.harmonySemitones = std::strtof(v, nullptr); }
        else if (a == "--fuzz") {
            o.fuzz = true;
            if (std::string(v) != "default" &&
                std::sscanf(v, "%f,%f,%f,%f,%f", &o.fuzzKnobs[0], &o.fuzzKnobs[1], &o.fuzzKnobs[2], &o.fuzzKnobs[3], &o.fuzzKnobs[4]) != 5) {
                std::fprintf(stderr, "--fuzz wants volume,gate,comp,drive,stab or default\n");
                return false;
            }
        }
        else if (a == "--delay") { o.delay = true; o.delayMs = std::strtof(v, nullptr); }
        else if (a == "--delay-repeats") o.delayRepeats = std::strtof(v, nullptr);
        else if (a == "--delay-level") o.delayLevel = std::strtof(v, nullptr);
        else if (a == "--reverb") { o.reverb = true; o.reverbDecay = std::strtof(v, nullptr); }
        else if (a == "--reverb-mix") o.reverbMix = std::strtof(v, nullptr);
        else if (a == "--reverb-type") {
            const std::string t = v;
            if (t == "reverb") o.reverbType = dsp::StageType::Reverb;
            else if (t == "ambience") o.reverbType = dsp::StageType::Ambience;
            else if (t == "spring") o.reverbType = dsp::StageType::Spring;
            else { std::fprintf(stderr, "unknown reverb type %s\n", v); return false; }
            o.reverb = true;
        }
        else if (a == "--delay-type") {
            const std::string t = v;
            if (t == "single") o.delayType = dsp::StageType::DelaySingle;
            else if (t == "dual") o.delayType = dsp::StageType::DelayDual;
            else if (t == "twotap") o.delayType = dsp::StageType::DelayTwoTap;
            else if (t == "serial") o.delayType = dsp::StageType::DelaySerial;
            else if (t == "rhythm") o.delayType = dsp::StageType::DelayRhythm;
            else { std::fprintf(stderr, "unknown delay type %s\n", v); return false; }
        }
        else if (a == "--cpu-mhz") o.cpuMhz = std::strtod(v, nullptr);
        else if (a == "--knob") {
            const std::string kv = v;
            const size_t eq = kv.find('=');
            if (eq == std::string::npos || eq == 0) { std::fprintf(stderr, "--knob expects key=value, got %s\n", v); return false; }
            o.knobs.emplace_back(kv.substr(0, eq), std::strtof(kv.c_str() + eq + 1, nullptr));
        }
        else { std::fprintf(stderr, "unknown argument %s\n", a.c_str()); return false; }
    }
    return o.block > 0 && !o.model.empty() && !o.out.empty();
}

// Builds a prepared chain with the requested model and IR installed; returns false with a message on failure
bool buildChain(const Options& o, uint32_t sampleRate, guitar::GuitarChain& chain, size_t& irLength, std::string& error) {
    irLength = 0;
    chain.prepare(sampleRate, o.block);

    guitar::GuitarPreset preset;
    preset.inputTrimDb = o.trimDb;
    preset.outputGainDb = o.outGainDb;
    preset.gateEnabled = o.gate;
    preset.gate.thresholdDb = o.gateDb;
    if (o.whammy || o.harmony) {
        guitar::StageSettings pitch = guitar::defaultStage(dsp::StageType::Pitch);
        pitch.params[0] = o.whammy ? o.whammySemitones : 0.0f;
        pitch.params[1] = (o.whammy ? o.whammyMix : 0.0f) * 100.0f;
        pitch.params[2] = o.harmonySemitones;
        pitch.params[3] = o.harmony ? 100.0f * (o.whammy ? o.whammyMix : 1.0f) : 0.0f;
        pitch.params[4] = (1.0f - (o.whammy ? o.whammyMix : 0.0f)) * 100.0f;
        guitar::appendStage(preset.pre, pitch);
    }
    if (o.fuzz) {
        guitar::StageSettings fuzz = guitar::defaultStage(dsp::StageType::FuzzFactory);
        for (size_t i = 0; i < 5; ++i) fuzz.params[i] = o.fuzzKnobs[i];
        guitar::appendStage(preset.pre, fuzz);
    }
    if (o.delay) {
        guitar::StageSettings echo = guitar::defaultStage(o.delayType);
        const guitar::EffectInfo& info = guitar::stageTypeInfo(o.delayType);
        auto setKey = [&](const std::string& prefix, float value) {
            for (int i = 0; i < info.paramCount; ++i) {
                if (std::string(info.params[i].key).compare(0, prefix.size(), prefix) == 0) {
                    echo.params[static_cast<size_t>(i)] = value;
                    return;
                }
            }
        };
        setKey("time", o.delayMs);
        if (o.delayRepeats >= 0.0f) setKey("feedback", o.delayRepeats);
        if (o.delayLevel >= 0.0f) setKey("mix", o.delayLevel);
        guitar::appendStage(preset.post, echo);
    }
    if (o.reverb) {
        guitar::StageSettings room = guitar::defaultStage(o.reverbType);
        if (o.reverbType != dsp::StageType::Ambience) room.params[1] = o.reverbDecay;  // Decay is the second parameter of Reverb and Spring
        if (o.reverbMix >= 0.0f) room.params[0] = o.reverbMix;  // Mix is the first parameter of both models
        guitar::appendStage(preset.post, room);
    }
    preset.cabEnabled = !o.ir.empty();
    chain.applyPreset(preset);

    std::string json;
    if (!readFile(o.model, json)) { error = "cannot read model " + o.model; return false; }
    std::string modelError;
    auto model = guitar::loadNeuralModel(json, &modelError,
                                         o.accurate ? guitar::ActivationMode::Accurate : guitar::ActivationMode::Fast, o.engine,
                                         guitar::WaveNetPrecision::BuildDefault, sampleRate);
    if (!model) { error = "model rejected: " + modelError; return false; }
    if (!o.knobs.empty()) {
        // The knobs are set before the first block, so the whole file is rendered with them
        const std::shared_ptr<guitar::ModelControls> controls = model->controls();
        if (!controls) { error = "this model has no knobs"; return false; }
        std::vector<float> values(static_cast<size_t>(controls->count()));
        for (int i = 0; i < controls->count(); ++i) values[static_cast<size_t>(i)] = controls->value(i);
        for (const auto& [key, value] : o.knobs) {
            int index = -1;
            for (int i = 0; i < controls->count(); ++i) {
                if (key == controls->info(i).key) index = i;
            }
            if (index < 0) {
                error = "unknown knob " + key + " (known:";
                for (int i = 0; i < controls->count(); ++i) error += std::string(" ") + controls->info(i).key;
                error += ")";
                return false;
            }
            const guitar::ModelParamInfo& info = controls->info(index);
            if (!(value >= info.min && value <= info.max)) {
                char range[64];
                std::snprintf(range, sizeof(range), " (%g to %g)", static_cast<double>(info.min), static_cast<double>(info.max));
                error = "knob " + key + " out of range" + range;
                return false;
            }
            values[static_cast<size_t>(index)] = value;
        }
        controls->set(values.data(), controls->count());
    }
    if (!chain.installModel(std::move(model), &modelError)) { error = "model rejected: " + modelError; return false; }

    if (!o.ir.empty()) {
        testkit::WavData ir;
        std::string irError;
        if (!testkit::readWav(o.ir, ir, &irError)) { error = "cannot read IR: " + irError; return false; }
        if (ir.channelCount() < 1) { error = "IR has no channels"; return false; }
        irLength = ir.channels[0].size();
        if (!chain.installImpulseResponse(ir.channels[0].data(), ir.channels[0].size(), ir.sampleRate, &irError,
                                          o.irNormalize)) {
            error = "IR rejected: " + irError;
            return false;
        }
    }
    return true;
}

int runProcess(const Options& o) {
    if (o.in.empty()) { usage(); return 2; }
    testkit::WavData input;
    std::string error;
    if (!testkit::readWav(o.in, input, &error)) { std::fprintf(stderr, "cannot read input: %s\n", error.c_str()); return 1; }
    if (input.channelCount() < 1 || input.frames() == 0) { std::fprintf(stderr, "input is empty\n"); return 1; }

    dsp::ConvolverConfig conv = guitar::GuitarChain::defaultCabinetConfig();
    conv.maxImpulseLength = o.irMax;
    guitar::GuitarChain chain(conv);
    size_t irLength = 0;
    if (!buildChain(o, input.sampleRate, chain, irLength, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }

    // The cabinet tail rings out after the last input sample
    const uint32_t tail = static_cast<uint32_t>(irLength);
    const std::vector<float> rendered = guitar::renderOffline(chain, input.sampleRate, input.channels[0], o.block, tail);

    // Output validation
    uint64_t nonFinite = 0;
    for (float v : rendered) nonFinite += std::isfinite(v) ? 0 : 1;
    const double pk = testkit::peak(rendered);
    const double rmsValue = testkit::rms(rendered);
    double dc = 0.0;
    for (float v : rendered) dc += v;
    dc /= static_cast<double>(rendered.size());

    std::fprintf(stdout,
                 "{\"frames\":%zu,\"sample_rate\":%u,\"peak\":%.6f,\"rms\":%.6f,\"dc\":%.6f,\"non_finite\":%llu,"
                 "\"amp_active\":%s,\"ir_length\":%u,\"latency_samples\":%u}\n",
                 rendered.size(), input.sampleRate, pk, rmsValue, dc, static_cast<unsigned long long>(nonFinite),
                 chain.amp().hasModel() ? "true" : "false", static_cast<uint32_t>(irLength), chain.latencySamples());

    if (nonFinite > 0) { std::fprintf(stderr, "invalid output: %llu non-finite samples\n", static_cast<unsigned long long>(nonFinite)); return 1; }
    if (pk > 1.0 && !o.allowClip) { std::fprintf(stderr, "invalid output: peak %.3f exceeds full scale (use --allow-clip or lower the gain)\n", pk); return 1; }

    testkit::WavData out;
    out.sampleRate = input.sampleRate;
    out.channels = {rendered};
    if (!testkit::writeWav(o.out, out, testkit::WavFormat::Pcm24, &error)) { std::fprintf(stderr, "cannot write output: %s\n", error.c_str()); return 1; }
    return 0;
}

int runReport(const Options& o) {
    constexpr uint32_t kRate = 48000;
    dsp::ConvolverConfig conv = guitar::GuitarChain::defaultCabinetConfig();
    conv.maxImpulseLength = o.irMax;
    guitar::GuitarChain chain(conv);
    std::string error;
    size_t irLength = 0;
    if (!buildChain(o, kRate, chain, irLength, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }

    // Settle crossfades before measuring
    const std::vector<float> signal = testkit::makeNoise(0.3, kRate * 2, 1);
    guitar::renderOffline(chain, kRate, std::vector<float>(0), o.block);

    // Host timing of the whole chain, block by block
    std::vector<float> buffer(o.block);
    float* ptr = buffer.data();
    AudioBlock io{&ptr, 1, o.block, 0};
    std::vector<double> nsPerBlock;
    for (size_t pos = 0; pos + o.block <= signal.size(); pos += o.block) {
        std::copy(signal.begin() + static_cast<std::ptrdiff_t>(pos), signal.begin() + static_cast<std::ptrdiff_t>(pos + o.block), buffer.begin());
        const auto t0 = std::chrono::steady_clock::now();
        chain.process(ConstAudioBlock(io), io);
        const auto t1 = std::chrono::steady_clock::now();
        nsPerBlock.push_back(static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()));
    }

    const double blockPeriodNs = o.block * 1e9 / kRate;
    metrics::Report host;
    host.title = "guitar_chain_host";
    host.origin = metrics::DataOrigin::HostMeasured;
    host.metadata = {{"block_frames", std::to_string(o.block)}, {"sample_rate", std::to_string(kRate)},
                     {"note", "timing taken on the development machine, not on the ESP32-P4"}};
    host.distributions.push_back({"chain_process_time", "ns", metrics::summarize(nsPerBlock), std::nullopt});
    const metrics::Summary s = metrics::summarize(nsPerBlock);
    host.gauges.push_back({"block_period", "ns", blockPeriodNs});
    host.gauges.push_back({"host_cpu_fraction_p99", "ratio", s.p99 / blockPeriodNs});

    const CostEstimate cost = chain.estimateCost();
    CycleModel cycles;
    cycles.cpuHz = o.cpuMhz * 1e6;
    metrics::Report est;
    est.title = "guitar_chain_estimate";
    est.origin = metrics::DataOrigin::Estimated;
    est.metadata = {{"block_frames", std::to_string(o.block)}, {"sample_rate", std::to_string(kRate)},
                    {"cycles_per_mac", std::to_string(cycles.cyclesPerMac)},
                    {"cycles_per_transcendental", std::to_string(cycles.cyclesPerTranscendental)},
                    {"cycles_per_fast_activation", std::to_string(cycles.cyclesPerFastActivation)},
                    {"cpu_mhz", std::to_string(o.cpuMhz)},
                    {"note", "operation counts are exact; cycles use the stated assumptions and are not measurements"}};
    auto addStage = [&](const CostEstimate& c) {
        const std::string p = c.name + ".";
        est.gauges.push_back({p + "macs_per_sample", "ops", c.macsPerSample});
        est.gauges.push_back({p + "transcendentals_per_sample", "ops", c.transcendentalsPerSample});
        est.gauges.push_back({p + "fast_activations_per_sample", "ops", c.fastActivationsPerSample});
        est.gauges.push_back({p + "other_ops_per_sample", "ops", c.otherOpsPerSample});
        est.gauges.push_back({p + "state_bytes", "bytes", static_cast<double>(c.stateBytes)});
        est.gauges.push_back({p + "model_bytes", "bytes", static_cast<double>(c.modelBytes)});
        est.gauges.push_back({p + "scratch_bytes", "bytes", static_cast<double>(c.scratchBytes)});
        est.gauges.push_back({p + "latency", "samples", static_cast<double>(c.latencySamples)});
        est.gauges.push_back({p + "estimated_cycles_per_block", "cycles", cycles.cyclesPerBlock(c, o.block)});
        est.gauges.push_back({p + "estimated_budget_fraction", "ratio", cycles.budgetFraction(c, o.block, kRate)});
    };
    addStage(chain.amp().estimateCost());
    if (!o.ir.empty()) addStage(chain.cabinet().estimateCost());
    addStage(cost);

    std::filesystem::create_directories(o.out);
    for (const auto* r : {&est, &host}) {
        std::ofstream(o.out + "/" + r->title + ".json") << r->toJson();
        std::ofstream(o.out + "/" + r->title + ".csv") << r->toCsv();
    }
    std::printf("amp: %.0f MAC/sample, %.0f libm + %.0f fast activations/sample, est. %.0f%% of one %.0f MHz core per block (assumptions in report)\n",
                chain.amp().estimateCost().macsPerSample, chain.amp().estimateCost().transcendentalsPerSample,
                chain.amp().estimateCost().fastActivationsPerSample,
                100.0 * cycles.budgetFraction(chain.amp().estimateCost(), o.block, kRate), o.cpuMhz);
    std::printf("host: p50 %.0f ns, p99 %.0f ns per %u-sample block (%.1f%% of the %.0f ns period at p99)\n", s.p50, s.p99,
                o.block, 100.0 * s.p99 / blockPeriodNs, blockPeriodNs);
    std::printf("reports written to %s\n", o.out.c_str());
    return 0;
}

// Tuner trace: what the pitch detector and the note logic say about a recording, one line per analysis
int runPitch(int argc, char** argv) {
    std::string in, csvPath;
    uint32_t channel = 0;
    float reference = 440.0f;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--in") in = argv[i + 1];
        else if (a == "--csv") csvPath = argv[i + 1];
        else if (a == "--channel") channel = static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
        else if (a == "--ref") reference = std::strtof(argv[i + 1], nullptr);
        else { std::fprintf(stderr, "unknown argument %s\n", a.c_str()); return 2; }
    }
    if (in.empty()) { usage(); return 2; }
    testkit::WavData wav;
    std::string error;
    if (!testkit::readWav(in, wav, &error)) { std::fprintf(stderr, "cannot read input: %s\n", error.c_str()); return 1; }
    if (channel >= wav.channelCount() || wav.frames() == 0) { std::fprintf(stderr, "no such channel or empty input\n"); return 1; }
    const std::vector<float>& x = wav.channels[channel];

    tuner::PitchDetector detector;
    tuner::TunerEngine engine;
    if (!detector.prepare(tuner::PitchConfig{wav.sampleRate}) || !engine.prepare(wav.sampleRate, reference)) {
        std::fprintf(stderr, "unsupported sample rate %u\n", wav.sampleRate);
        return 1;
    }
    engine.setActive(true);

    static const char* const kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    std::ostringstream csv;
    csv << "time_s,level_dbfs,voiced,hz,clarity,note,cents\n";
    tuner::TunerReading shown;
    size_t analyses = 0, voiced = 0;
    size_t offset = 0, engineOffset = 0;
    while (offset < x.size()) {
        bool ready = false;
        offset += detector.push(x.data() + offset, std::min<size_t>(x.size() - offset, 64), ready);
        // The engine hears the same audio in 64-frame blocks, serviced like the firmware does
        while (engineOffset + 64 <= offset) {
            engine.push(x.data() + engineOffset, 64);
            engineOffset += 64;
            if ((engineOffset / 64) % 4 == 0) engine.service(shown);
        }
        if (!ready) continue;
        const tuner::PitchResult& r = detector.result();
        ++analyses;
        if (r.voiced) ++voiced;
        char line[160];
        std::snprintf(line, sizeof(line), "%.3f,%.1f,%d,%.2f,%.3f,%s,%+.1f\n", static_cast<double>(offset) / wav.sampleRate,
                      20.0 * std::log10(std::max(r.level, 1e-6f)), r.voiced ? 1 : 0, static_cast<double>(r.frequencyHz),
                      static_cast<double>(r.clarity), shown.voiced ? (std::string(kNames[shown.note]) + std::to_string(shown.octave)).c_str() : "-",
                      static_cast<double>(shown.cents));
        csv << line;
    }
    if (csvPath.empty()) std::fputs(csv.str().c_str(), stdout);
    else {
        std::ofstream f(csvPath);
        f << csv.str();
        std::printf("trace written to %s\n", csvPath.c_str());
    }
    std::fprintf(stderr, "%zu analyses, %zu voiced (%.0f%%), hop %.1f ms\n", analyses, voiced,
                 analyses ? 100.0 * static_cast<double>(voiced) / static_cast<double>(analyses) : 0.0,
                 static_cast<double>(detector.hopSeconds()) * 1000.0);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "pitch") return runPitch(argc, argv);
    Options o;
    if (!parseArgs(argc, argv, o)) { usage(); return 2; }
    if (o.command == "process") return runProcess(o);
    if (o.command == "report") return runReport(o);
    usage();
    return 2;
}
