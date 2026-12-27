#include "fir_amp.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "jamzero/json.hpp"

#include "design_cache.hpp"
#include "jamzero/handoff.hpp"

namespace jamzero::guitar {

namespace {

using json = jamzero::Json;

constexpr double kPi = 3.14159265358979323846;
constexpr double kRefRate = 44100.0;  // rate at which the per-sample constants of the reference model are stated

// Levels are counted in steps of a sixth of an octave (1.0034 dB)
double steps(double n) { return std::pow(2.0, n / 6.0); }

// --- Constants of the reference model (the golden fixtures check them) ---
// Fixed filters
constexpr double kInputHighPassHz = 24.38;  // first-order high-pass in front of everything
constexpr double kInputShelfPoleHz = 1180.2, kInputShelfZeroHz = 2872.5;  // first-order shelf before the noise gate
constexpr double kLowCut[6] = {-49.047, 778.54, -7953.6, 71.911, 80.079, 1.1404};  // third-order low cut after the tube stage: (s^3 + c0 s^2 + c1 s + c2) / ((s + c3)(s^2 + c4 / c5 s + c4^2)), s in Hz
constexpr double kTiltHz = 82.4, kTiltDb = 16.0, kTiltOctaves = 64.0 / 12.0;  // Definition: corner at 0, dB each way and corner travel at 1
constexpr double kCabShelfHz = 40.0;
constexpr double kLowCutHzRange[2] = {20.0, 400.0}, kLowCutQRange[2] = {0.4, 4.0};  // our own addition to the reference model, for the resonance of a cab: the tables have one point per 86 Hz
constexpr double kEqHz[3] = {200.0, 2000.0, 10000.0};  // Bass / Middle crossover, Middle / Treble crossover, Presence shelf at neutral
constexpr double kEqSteps = 24.0, kEqOffset = 18.0, kPresenceSteps = 36.0;  // band gain = 24 (2 x - x^2) - 18 steps, Presence = 36 (x - 0.5) steps
// Gain law
constexpr double kDriveBase = 12.0, kDriveRange = 80.0;  // drive in steps = 12 + 80 x Gain
constexpr double kSenseSteps = 24.0;                     // travel of the two input sensitivities
constexpr double kPregainStart = 54.0, kPregainSlope = 0.75, kPregainMax = 24.0;  // part of the drive applied before the noise gate
constexpr double kMakeupBase = 24.0, kMakeupClean = 18.0;  // drive below which the level is made up: 24 + 18 x CleanGain steps
constexpr double kStageSteps = 30.0;   // level of the stage output inside the reference, in steps below full scale
constexpr double kOutDb = -14.34;      // level from the curve to the output, without the makeup
constexpr double kVolumeDb = 24.08;    // travel of the Volume knob
// Tube stage
constexpr double kClipUp[2] = {2.2310, 5.3080};  // clip level of positive samples in steps above nominal, at bias 0 and 1
constexpr double kClipDown[2] = {3.0, 16.0};     // clip level of negative samples in steps below nominal, at bias 0 and 1
constexpr double kBiasFadeSteps = 32.0;          // the bias fades out below this drive
constexpr double kEnvCoef = 0.112487;            // one-pole coefficient of the gain computer, per group of four samples at 44.1 kHz
constexpr float kEnvFloor = 0.25f;               // lowest drive factor
constexpr double kFullDrive[3] = {1.0, -2.0, 15.0};  // envelope level of full drive in steps = 1 - 2 TubeShape + 15 PowerSagging
constexpr double kLowPass16[3] = {0.089348, 0.53109, 1.27867};  // two low-passes after the curve at x16: tan(pi fc / rate) at 44.1 kHz (20 kHz), two Q
constexpr double kLowPass8[3] = {0.180130, 0.53397, 1.28250};   // same at x8 (Clarity)
constexpr double kClarityK = 0.100130, kClarityQ = 0.49140;     // crossover of Clarity: tan(pi fc / rate) at 44.1 kHz (1.4 kHz) and Q
constexpr double kClaritySteps[2] = {6.0, 4.0};                 // drive added to each curve of Clarity at the start and the end of the knob
// Compressor
constexpr double kCompKnee = 36.0, kCompBoost = 64.0, kCompCeiling = 18.0;  // knee argument at 0, boost over the knob, ceiling drive (steps)
constexpr double kCompHz = 20.0;                                            // rate of the two rms followers
constexpr float kMaxRatio = 256.0f;                                         // largest gain of the compressor and of the pick stage
constexpr float kRootFloor = 7.105427357601002e-15f;                        // 2^-47: lowest energy the square root sees
// Pick
constexpr double kPickHighPass[2] = {0.736605, -1.403705};  // b0 and a1 at 44.1 kHz of the two high-passes of the sidechain (3 kHz, Q 0.7)
constexpr double kPickHz = 150.0, kPickReleaseHz = 25.0;    // follower rate at noon, release rate of the peak followers
constexpr float kPickHoldDepth = 0.25f;                     // a drop smaller than this share of the level is ignored
constexpr float kPickFloor = 1.9073486328125e-06f / 0.98322f;  // added to the rectified sidechain (2^-19 over the input scale of the reference)
// Noise gate (dsp::NoiseReducerCore)
constexpr double kHumSeconds = 0.02;                        // the hum canceller subtracts the signal 20 ms earlier (50 Hz and harmonics)
constexpr double kGateLaw[2] = {32.0 / 3.0, 0.011462};      // sensitivity = 2^(1 + 32/3 (0.011462 - knob))
// Knob changes
constexpr double kRampSeconds = 0.01;  // time the input and output gains take to reach a new setting (a choice: short enough to feel direct, long enough not to click)

// A bilinear constant tan(pi fc / rate) stated at 44.1 kHz, for the same corner at another rate
double warp(double k, double rate) { return std::tan(std::atan(k) * kRefRate / rate); }

// 0 below 0, a parabola up to 12 at 24, then one for one, 24 at most (level law shared by the makeup and the compressor)
double softKnee(double a) {
    a = std::max(a, 0.0);
    return std::min(a <= 24.0 ? 12.0 * (a / 24.0) * (a / 24.0) : a - 12.0, 24.0);
}

// Second-order low-pass or high-pass from k = tan(pi fc / rate) and Q, unity in its pass band
dsp::BiquadCoeffs secondOrder(double k, double q, bool high) {
    const double n = 1.0 + k / q + k * k;
    dsp::BiquadCoeffs c;
    const double b = high ? 1.0 / n : k * k / n;
    c.b0 = static_cast<float>(b);
    c.b1 = static_cast<float>(high ? -2.0 * b : 2.0 * b);
    c.b2 = static_cast<float>(b);
    c.a1 = static_cast<float>(2.0 * (k * k - 1.0) / n);
    c.a2 = static_cast<float>((1.0 - k / q + k * k) / n);
    return c;
}

// Square root as the reference approximates it: exact at the powers of 4, linear between them (up to 6 % low)
float coarseRoot(float e) noexcept {
    e = std::max(e, kRootFloor);
    const int k = static_cast<int>(std::floor(-0.5f * std::log2(e)));
    return std::ldexp(1.0f / 3.0f + 2.0f / 3.0f * std::ldexp(e, 2 * k), -k);
}

// The transform of the FIR blocks, made by the first model (control thread)
const dsp::RealFft& blockFft() {
    static const dsp::RealFft fft(2 * FirAmp::kBlock);
    return fft;
}

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

bool numberIn(const json& j, double lo, double hi) {
    if (!j.is_number()) return false;
    const double v = j.get<double>();
    return std::isfinite(v) && v >= lo && v <= hi;
}

struct KnobKey {
    const char* key;
    float FirAmpKnobs::* field;
};

constexpr KnobKey kKnobKeys[] = {
    {"gain", &FirAmpKnobs::gain},
    {"definition", &FirAmpKnobs::definition},
    {"volume", &FirAmpKnobs::volume},
    {"clean_gain", &FirAmpKnobs::cleanGain},
    {"clean_sense", &FirAmpKnobs::cleanSense},
    {"distorted_sense", &FirAmpKnobs::distortedSense},
    {"noise_gate", &FirAmpKnobs::noiseGate},
    {"tube_shape", &FirAmpKnobs::tubeShape},
    {"tube_bias", &FirAmpKnobs::tubeBias},
    {"power_sagging", &FirAmpKnobs::powerSagging},
    {"clarity", &FirAmpKnobs::clarity},
    {"direct_mix", &FirAmpKnobs::directMix},
    {"compressor", &FirAmpKnobs::compressor},
    {"pick", &FirAmpKnobs::pick},
    {"bass", &FirAmpKnobs::bass},
    {"middle", &FirAmpKnobs::middle},
    {"treble", &FirAmpKnobs::treble},
    {"presence", &FirAmpKnobs::presence},
    {"cab_high_shift", &FirAmpKnobs::cabHighShift},
    {"cab_low_shift", &FirAmpKnobs::cabLowShift},
    {"cab_character", &FirAmpKnobs::cabCharacter},
};

constexpr double kMaxTableGain = 1024.0;  // +60 dB: far above any real table, low enough to keep the design finite
constexpr double kMaxLevelDb = 60.0;
constexpr double kMaxShelfDb = 24.0;
constexpr size_t kMaxNameLength = 128;

bool parseTable(const json& root, const char* key, firamp::Table& table, std::string* error) {
    const auto it = root.find(key);
    if (it == root.end() || !it->is_array() || it->size() != static_cast<size_t>(firamp::kBins)) {
        return fail(error, std::string("profile: ") + key + " must be an array of 256 gains");
    }
    for (size_t i = 0; i < table.size(); ++i) {
        if (!numberIn((*it)[i], 0.0, kMaxTableGain)) return fail(error, std::string("profile: ") + key + " holds a value outside 0..1024");
        table[i] = (*it)[i].get<float>();
    }
    return true;
}

// A knob of the control surface: its display range and the knob positions at the two ends of it
struct Knob {
    ModelParamInfo info;
    float FirAmpKnobs::* field;
    float lo, hi;      // position at min and at max
    bool cab = false;  // moving it means designing the output filter again
};

constexpr float kVolumeEdge = static_cast<float>(12.0 / kVolumeDb);  // share of the Volume travel that 12 dB is, counted from noon

constexpr Knob kKnobs[] = {
    {{"gain", "Gain", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::gain, 0.0f, 1.0f},
    {{"bass", "Bass", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::bass, 0.0f, 1.0f},
    {{"middle", "Middle", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::middle, 0.0f, 1.0f},
    {{"treble", "Treble", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::treble, 0.0f, 1.0f},
    {{"presence", "Presence", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::presence, 0.0f, 1.0f},
    {{"volume", "Volume", "dB", -12.0f, 12.0f, 0.5f}, &FirAmpKnobs::volume, 0.5f - kVolumeEdge, 0.5f + kVolumeEdge},
    {{"definition", "Definition", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::definition, 0.0f, 1.0f},
    {{"clarity", "Clarity", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::clarity, 0.0f, 1.0f},
    {{"power_sagging", "Power sagging", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::powerSagging, 0.0f, 1.0f},
    {{"pick", "Pick", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::pick, 0.0f, 1.0f},
    {{"compressor", "Compressor", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::compressor, 0.0f, 1.0f},
    {{"tube_shape", "Tube shape", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::tubeShape, 0.0f, 1.0f},
    {{"tube_bias", "Tube bias", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::tubeBias, 0.0f, 1.0f},
    {{"direct_mix", "Direct mix", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::directMix, 0.0f, 1.0f},
    {{"clean_sense", "Clean sense", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::cleanSense, 0.0f, 1.0f},
    {{"distorted_sense", "Distortion sense", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::distortedSense, 0.0f, 1.0f},
    {{"noise_gate", "Noise gate", "", 0.0f, 10.0f, 0.1f}, &FirAmpKnobs::noiseGate, 0.0f, 1.0f},
    {{"cab_high_shift", "Cab high shift", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::cabHighShift, 0.0f, 1.0f, true},
    {{"cab_low_shift", "Cab low shift", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::cabLowShift, 0.0f, 1.0f, true},
    {{"cab_character", "Cab character", "", -5.0f, 5.0f, 0.1f}, &FirAmpKnobs::cabCharacter, 0.0f, 1.0f, true},
};
constexpr int kKnobCount = static_cast<int>(sizeof(kKnobs) / sizeof(kKnobs[0]));

float knobPosition(const Knob& k, float value) {
    return std::clamp(k.lo + (value - k.info.min) / (k.info.max - k.info.min) * (k.hi - k.lo), 0.0f, 1.0f);
}

float knobValue(const Knob& k, float position) {
    return std::clamp(k.info.min + (position - k.lo) / (k.hi - k.lo) * (k.info.max - k.info.min), k.info.min, k.info.max);
}

// What a model (audio thread) and its controls (control thread) share
struct FirAmpLink {
    Handoff<FirAmp::Update> handoff{8};
};

// Knobs of one FIR amp model: keeps the profile, computes the coefficients of a new setting and queues them for the audio thread
class FirAmpControls final : public ModelControls {
public:
    FirAmpControls(const FirAmpProfile& profile, uint32_t sampleRate, std::shared_ptr<FirAmpLink> link, std::vector<float> postTaps)
        : profile_(profile), sampleRate_(sampleRate), link_(std::move(link)), postTaps_(std::move(postTaps)) {
        for (int i = 0; i < kKnobCount; ++i) values_[static_cast<size_t>(i)] = knobValue(kKnobs[i], profile_.knobs.*(kKnobs[i].field));
    }

    int count() const noexcept override { return kKnobCount; }
    const ModelParamInfo& info(int index) const noexcept override { return firAmpKnobInfo(index); }
    float value(int index) const noexcept override { return index >= 0 && index < kKnobCount ? values_[static_cast<size_t>(index)] : 0.0f; }

    void set(const float* values, int count) override {
        bool changed = false, cab = false;
        for (int i = 0; i < std::min(count, kKnobCount); ++i) {
            const Knob& k = kKnobs[i];
            if (!std::isfinite(values[i])) continue;
            const float v = std::clamp(values[i], k.info.min, k.info.max);
            if (v == values_[static_cast<size_t>(i)]) continue;  // compared in display units, so a value read back never counts as a change
            values_[static_cast<size_t>(i)] = v;
            profile_.knobs.*(k.field) = knobPosition(k, v);
            changed = true;
            cab = cab || k.cab;
        }
        if (cab) postTaps_ = FirAmp::designPost(profile_, sampleRate_);
        unsent_ = unsent_ || changed;
        send();
    }

    void reclaim() override {
        link_->handoff.reclaim();
        send();
    }

private:
    // Queues the current setting; it stays unsent while the queue is full (audio not running) and goes with the next call
    void send() {
        if (!unsent_) return;
        auto update = std::make_unique<FirAmp::Update>();
        update->settings = FirAmp::computeSettings(profile_, sampleRate_);
        update->postTaps = FirAmp::FirTaps(postTaps_);
        unsent_ = !link_->handoff.publish(std::move(update));
    }

    FirAmpProfile profile_;
    uint32_t sampleRate_;
    std::shared_ptr<FirAmpLink> link_;
    std::vector<float> postTaps_;  // output filter of the current setting, last tap first
    std::array<float, kKnobCount> values_{};
    bool unsent_ = false;
};

// Model interface of the FIR amp
class FirAmpModel final : public NeuralModel {
public:
    FirAmpModel(const FirAmpProfile& profile, uint32_t sampleRate, ModelLoad load)
        : amp_(profile, sampleRate, load == ModelLoad::Run),
          link_(std::make_shared<FirAmpLink>()),
          controls_(std::make_shared<FirAmpControls>(profile, sampleRate, link_, amp_.postCoefficients())) {
        info_.name = profile.name;
        info_.architecture = "fir_amp";
        info_.layers = 0;
        info_.trainedSampleRate = sampleRate;
        info_.receptiveField = static_cast<uint32_t>(amp_.preTaps() + amp_.postTaps());
        info_.parameterCount = (profile.hasCab ? 3u : 2u) * firamp::kBins + sizeof(kKnobKeys) / sizeof(kKnobKeys[0]);
        info_.engineCost = amp_.estimateCost();
    }

    const NeuralModelInfo& info() const noexcept override { return info_; }

    std::shared_ptr<ModelControls> controls() override { return controls_; }

    void reset() noexcept override { amp_.reset(); }

    void process(const float* in, float* out, uint32_t n) noexcept override {
        if (FirAmp::Update* update = link_->handoff.takeNewest()) {
            amp_.apply(*update);
            link_->handoff.retire(update);  // goes back with the replaced taps
        }
        amp_.process(in, out, n);
    }

private:
    FirAmp amp_;
    std::shared_ptr<FirAmpLink> link_;
    std::shared_ptr<FirAmpControls> controls_;
    NeuralModelInfo info_;
};

}  // namespace

int firAmpKnobCount() noexcept { return kKnobCount; }

const ModelParamInfo& firAmpKnobInfo(int index) noexcept { return kKnobs[std::clamp(index, 0, kKnobCount - 1)].info; }

bool isFirAmpSampleRate(uint32_t sampleRate) { return sampleRate == 44100 || sampleRate == 48000; }

bool parseFirAmpProfile(std::string_view text, FirAmpProfile& profile, std::string* error) {
    const json root = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) return fail(error, "profile is not a JSON object");
    if (!root.contains("format") || !root["format"].is_string() || root["format"].get<std::string>() != kFirAmpFormat) {
        return fail(error, std::string("profile: format must be ") + kFirAmpFormat);
    }
    if (!root.contains("version") || !root["version"].is_number_integer() || root["version"].get<int64_t>() != 1) {
        return fail(error, "profile: unsupported version (supported: 1)");
    }
    for (auto it = root.begin(); it != root.end(); ++it) {
        const std::string& key = it.key();
        if (key != "format" && key != "version" && key != "name" && key != "knobs" && key != "cab_shelf_db" && key != "eq_before_amp" &&
            key != "level_db" && key != "low_cut_hz" && key != "low_cut_q" && key != "amp_input" && key != "amp_output" && key != "cab") {
            return fail(error, "profile: unknown key '" + key + "'");
        }
    }

    FirAmpProfile p;
    if (root.contains("name")) {
        if (!root["name"].is_string() || root["name"].get<std::string>().size() > kMaxNameLength) return fail(error, "profile: name must be a string of at most 128 bytes");
        p.name = root["name"].get<std::string>();
    }
    if (!parseTable(root, "amp_input", p.ampInput, error) || !parseTable(root, "amp_output", p.ampOutput, error)) return false;
    p.hasCab = root.contains("cab");
    if (p.hasCab && !parseTable(root, "cab", p.cab, error)) return false;

    if (!root.contains("knobs") || !root["knobs"].is_object()) return fail(error, "profile: knobs must be an object");
    const json& knobs = root["knobs"];
    for (const KnobKey& k : kKnobKeys) {
        const auto it = knobs.find(k.key);
        if (it == knobs.end() || !numberIn(*it, 0.0, 1.0)) return fail(error, std::string("profile: knob ") + k.key + " must be a position 0..1");
        p.knobs.*(k.field) = it->get<float>();
    }
    for (auto it = knobs.begin(); it != knobs.end(); ++it) {
        bool known = false;
        for (const KnobKey& k : kKnobKeys) known = known || it.key() == k.key;
        if (!known) return fail(error, "profile: unknown knob '" + it.key() + "'");
    }

    if (root.contains("cab_shelf_db")) {
        if (!numberIn(root["cab_shelf_db"], -kMaxShelfDb, kMaxShelfDb)) return fail(error, "profile: cab_shelf_db must be within -24..24");
        p.cabShelfDb = root["cab_shelf_db"].get<float>();
    }
    if (root.contains("level_db")) {
        if (!numberIn(root["level_db"], -kMaxLevelDb, kMaxLevelDb)) return fail(error, "profile: level_db must be within -60..60");
        p.levelDb = root["level_db"].get<float>();
    }
    if (root.contains("low_cut_hz")) {
        if (!numberIn(root["low_cut_hz"], kLowCutHzRange[0], kLowCutHzRange[1])) return fail(error, "profile: low_cut_hz must be within 20..400");
        p.lowCutHz = root["low_cut_hz"].get<float>();
    }
    if (root.contains("low_cut_q")) {
        if (p.lowCutHz <= 0.0f) return fail(error, "profile: low_cut_q needs low_cut_hz");
        if (!numberIn(root["low_cut_q"], kLowCutQRange[0], kLowCutQRange[1])) return fail(error, "profile: low_cut_q must be within 0.4..4");
        p.lowCutQ = root["low_cut_q"].get<float>();
    }
    if (root.contains("eq_before_amp")) {
        if (!root["eq_before_amp"].is_boolean()) return fail(error, "profile: eq_before_amp must be a boolean");
        p.eqBeforeAmp = root["eq_before_amp"].get<bool>();
    }
    profile = std::move(p);
    return true;
}

std::unique_ptr<NeuralModel> makeFirAmpModel(std::string_view text, uint32_t sampleRate, std::string* error, ModelLoad load) {
    if (!isFirAmpSampleRate(sampleRate)) {
        fail(error, "the FIR amp runs at 44100 or 48000 Hz, not " + std::to_string(sampleRate));
        return nullptr;
    }
    FirAmpProfile profile;
    if (!parseFirAmpProfile(text, profile, error)) return nullptr;
    return std::make_unique<FirAmpModel>(profile, sampleRate, load);
}

// ---------------------------------------------------------------------------------------------------------------------

FirAmp::FirTaps::FirTaps(std::vector<float> lastFirst) : reversed(std::move(lastFirst)) {
    const dsp::RealFft& fft = blockFft();
    const size_t count = reversed.size(), parts = (count + kBlock - 1) / kBlock;
    spectra.resize(parts * fft.size());
    dsp::AlignedFloats part(fft.size()), work(fft.size());
    for (size_t p = 0; p < parts; ++p) {
        for (size_t i = 0; i < kBlock; ++i) {
            const size_t tap = p * kBlock + i;
            part[i] = tap < count ? reversed[count - 1 - tap] : 0.0f;
        }
        fft.forward(part.data(), spectra.data() + p * fft.size(), work.data());
    }
}

void FirAmp::Fir::set(FirTaps taps) {
    taps_ = std::move(taps);
    fft_ = &blockFft();
    count_ = taps_.reversed.size();
    parts_ = (count_ + kBlock - 1) / kBlock;
    keep_ = (parts_ + 1) * kBlock;
    history_.assign(keep_ + kSpan, 0.0f);
    for (dsp::AlignedFloats* a : {&frame_, &sum_, &work_}) a->resize(fft_->size());
    inputs_.resize(parts_ * fft_->size());
    clear();
}

void FirAmp::Fir::swapTaps(FirTaps& taps) noexcept {
    if (taps.reversed.size() == count_) std::swap(taps_, taps);
}

void FirAmp::Fir::clear() noexcept {
    std::fill(history_.begin(), history_.end(), 0.0f);
    std::fill(inputs_.data(), inputs_.data() + inputs_.size(), 0.0f);
    end_ = keep_;
    newest_ = 0;
    spectraValid_ = true;
}

void FirAmp::padTaps(std::vector<float>& reversed) {
    const size_t extra = (kGroup - reversed.size() % kGroup) % kGroup;
    reversed.insert(reversed.begin(), extra, 0.0f);
}

void FirAmp::Fir::run(float* x, uint32_t n) noexcept {
    static_assert(kSpan % kBlock == 0 && kBlock % kGroup == 0, "a block always fits after a move");
    if (end_ + n > history_.size()) {
        const float* last = history_.data() + end_;
        std::copy(last - keep_, last, history_.data());
        end_ = keep_;
    }
    std::copy(x, x + n, history_.data() + end_);
    end_ += n;
    if (n == kBlock) {
        runBlock(x);
    } else {
        runGroup(x);
    }
}

// Spectrum of a block and the one before it; `newest` is the end of the block in the history
void FirAmp::Fir::transform(const float* newest, size_t slot) noexcept {
    std::copy(newest - 2 * kBlock, newest, frame_.data());
    fft_->forward(frame_.data(), inputs_.data() + slot * fft_->size(), work_.data());
}

void FirAmp::Fir::runBlock(float* x) noexcept {
    const float* last = history_.data() + end_;
    newest_ = newest_ == 0 ? parts_ - 1 : newest_ - 1;
    transform(last, newest_);
    if (!spectraValid_) {
        for (size_t p = 1; p < parts_; ++p) transform(last - p * kBlock, (newest_ + p) % parts_);
        spectraValid_ = true;
    }
    const size_t size = fft_->size();
    std::fill(sum_.data(), sum_.data() + size, 0.0f);
    fft_->multiplyAccumulateRing(inputs_.data(), parts_, newest_, taps_.spectra.data(), parts_, sum_.data());
    fft_->inverse(sum_.data(), frame_.data(), work_.data());
    std::copy(frame_.data() + kBlock, frame_.data() + 2 * kBlock, x);  // the first half wraps around
}

void FirAmp::Fir::runGroup(float* x) noexcept {
    static_assert(kGroup == 4, "the kernel computes four outputs");
    spectraValid_ = false;
    const float* h = history_.data() + end_ - kGroup + 1 - count_;  // window of the first output, oldest sample first
    const float* t = taps_.reversed.data();
    // Output j is the dot product of the taps with h + j; even and odd taps go to two sums, so eight chains run side by side
    // (the P4 has a long multiply-add latency: one chain took 7 cycles per tap on silicon, this kernel 2)
    float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f, b0 = 0.0f, b1 = 0.0f, b2 = 0.0f, b3 = 0.0f;
    float h0 = h[0], h1 = h[1], h2 = h[2];
    for (size_t i = 0; i < count_; i += 4) {
        const float c0 = t[i], c1 = t[i + 1], c2 = t[i + 2], c3 = t[i + 3];
        const float h3 = h[i + 3], h4 = h[i + 4], h5 = h[i + 5], h6 = h[i + 6];
        a0 += h0 * c0; a1 += h1 * c0; a2 += h2 * c0; a3 += h3 * c0;
        b0 += h1 * c1; b1 += h2 * c1; b2 += h3 * c1; b3 += h4 * c1;
        a0 += h2 * c2; a1 += h3 * c2; a2 += h4 * c2; a3 += h5 * c2;
        b0 += h3 * c3; b1 += h4 * c3; b2 += h5 * c3; b3 += h6 * c3;
        h0 = h4; h1 = h5; h2 = h6;
    }
    x[0] = a0 + b0;
    x[1] = a1 + b1;
    x[2] = a2 + b2;
    x[3] = a3 + b3;
}

FirAmp::Settings FirAmp::computeSettings(const FirAmpProfile& profile, uint32_t sampleRate) {
    Settings s;
    const FirAmpKnobs& p = profile.knobs;
    const double rate = sampleRate;
    const double ratio = kRefRate / rate;

    // First-order section with gain `low` at DC and `high` at the top, crossing at fc
    auto crossover = [&](double fc, double low, double high) {
        const double k = std::tan(kPi * fc / rate);
        OnePoleK c;
        c.b0 = static_cast<float>((low * k + high) / (1.0 + k));
        c.b1 = static_cast<float>((low * k - high) / (1.0 + k));
        c.a1 = static_cast<float>((1.0 - k) / (1.0 + k));
        return c;
    };

    // --- Filters ---
    {
        const double kp = 1.0 / std::tan(kPi * kInputShelfPoleHz / rate), kz = 1.0 / std::tan(kPi * kInputShelfZeroHz / rate);
        s.inputShelf.b0 = static_cast<float>((1.0 + kz) / (1.0 + kp));
        s.inputShelf.b1 = static_cast<float>((1.0 - kz) / (1.0 + kp));
        s.inputShelf.a1 = static_cast<float>((kp - 1.0) / (kp + 1.0));
    }
    s.highPass = crossover(kInputHighPassHz, 0.0, 1.0);
    {
        const double d = p.definition;
        s.tilt = crossover(kTiltHz * std::pow(2.0, kTiltOctaves * d), std::pow(10.0, -kTiltDb * d / 20.0), std::pow(10.0, kTiltDb * d / 20.0));
    }
    {
        // Low cut after the tube stage: the cubic numerator has one real root, found by Newton steps, and a pair of complex ones
        const double* c = kLowCut;
        double root = -c[0];
        for (int i = 0; i < 60; ++i) {
            const double f = ((root + c[0]) * root + c[1]) * root + c[2];
            const double slope = (3.0 * root + 2.0 * c[0]) * root + c[1];
            root -= f / slope;
        }
        const double b1 = c[0] + root, b0 = c[1] + b1 * root;  // s^2 + b1 s + b0: what remains of the numerator
        const double a1 = c[4] / c[5], a0 = c[4] * c[4];        // s^2 + a1 s + a0: second-order part of the denominator
        const double w = rate / kPi;                            // bilinear transform with s in Hz: s = w (1 - z) / (1 + z)
        s.lowCut1.b0 = static_cast<float>((w - root) / (w + c[3]));
        s.lowCut1.b1 = static_cast<float>(-(w + root) / (w + c[3]));
        s.lowCut1.a1 = static_cast<float>((w - c[3]) / (w + c[3]));
        const double norm = w * w + a1 * w + a0;
        s.lowCut2.b0 = static_cast<float>((w * w + b1 * w + b0) / norm);
        s.lowCut2.b1 = static_cast<float>(2.0 * (b0 - w * w) / norm);
        s.lowCut2.b2 = static_cast<float>((w * w - b1 * w + b0) / norm);
        s.lowCut2.a1 = static_cast<float>(2.0 * (a0 - w * w) / norm);
        s.lowCut2.a2 = static_cast<float>((w * w - a1 * w + a0) / norm);
    }
    s.cabCutOn = profile.lowCutHz > 0.0f;
    if (s.cabCutOn) s.cabCut = secondOrder(std::tan(kPi * profile.lowCutHz / rate), profile.lowCutQ, true);
    {
        // A cut moves the pole up so that the zero stays at the corner
        const double gain = profile.hasCab ? profile.cabShelfDb : 0.0;
        s.cabShelf = crossover(kCabShelfHz * std::pow(2.0, -std::min(gain, 0.0) / 6.0), std::pow(10.0, gain / 20.0), 1.0);
    }
    {
        // Two crossovers share the Bass / Middle / Treble gains and slide with them, then the Presence shelf (a cut slides it down)
        auto band = [](double x) { return kEqSteps * (2.0 * x - x * x) - kEqOffset; };
        const double b = band(p.bass), m = band(p.middle) / 2.0, t = band(p.treble), pr = kPresenceSteps * (p.presence - 0.5);
        s.eq[0] = crossover(kEqHz[0] * std::pow(2.0, (m - b / 2.0) / 12.0), steps(b - m), steps(m));
        s.eq[1] = crossover(kEqHz[1] * std::pow(2.0, (t / 2.0 - m) / 12.0), steps(m), steps(t - m));
        s.eq[2] = crossover(kEqHz[2] * std::pow(2.0, 2.0 * std::min(pr, 0.0) / 12.0), 1.0, steps(pr));
        s.eqBeforeAmp = profile.eqBeforeAmp;
    }

    // --- Gain law ---
    const double total = kDriveBase + kDriveRange * p.gain + (p.distortedSense - 0.5) * kSenseSteps;  // drive in front of the curve
    const double curveSteps = total - (p.cleanSense - 0.5) * kSenseSteps;                             // drive of the curve itself
    const double makeup = softKnee(kMakeupBase + kMakeupClean * p.cleanGain - curveSteps);
    const double blend = 2.0 * p.clarity - p.clarity * p.clarity;  // separation of the two bands of Clarity
    const double claritySteps = p.clarity > 0.0f ? kClaritySteps[0] + (kClaritySteps[1] - kClaritySteps[0]) * blend : 0.0;
    s.preGain = static_cast<float>(steps(total));
    s.postGain = static_cast<float>(std::pow(10.0, (kOutDb + profile.levelDb + (p.volume - 0.5) * kVolumeDb) / 20.0) * steps(makeup));

    // --- Tube stage ---
    s.clarityOn = p.clarity > 0.0f;
    s.over = s.clarityOn ? 8 : 16;
    const double bias = std::clamp(p.tubeBias + std::min(0.0, (curveSteps + claritySteps) / kBiasFadeSteps - 1.0), 0.0, 1.0);
    const float clipUp = static_cast<float>(steps(kClipUp[0] * (1.0 - bias) + kClipUp[1] * bias));
    const float clipDown = static_cast<float>(steps(-(kClipDown[0] * (1.0 - bias) + kClipDown[1] * bias)));
    const bool hardClip = p.tubeShape > 0.999f;  // no parabola: straight up to the clip level
    const float knee = hardClip ? 1.0f : p.tubeShape, top = hardClip ? 1.0f : 2.0f - p.tubeShape;  // for a clip level of 1
    const float bend = hardClip ? 0.0f : 0.25f / (1.0f - p.tubeShape);
    s.curve.kneeUp = knee * clipUp;
    s.curve.topUp = top * clipUp;
    s.curve.bendUp = bend / clipUp;
    s.curve.kneeDown = knee * clipDown;
    s.curve.topDown = top * clipDown;
    s.curve.bendDown = bend / clipDown;
    s.boost = static_cast<float>(steps(claritySteps));
    s.invBoost = 1.0f / s.boost;
    s.envCoef = static_cast<float>(1.0 - std::pow(1.0 - kEnvCoef, ratio));
    s.invFullDrive = static_cast<float>(1.0 / steps(kFullDrive[0] + kFullDrive[1] * p.tubeShape + kFullDrive[2] * p.powerSagging));
    const double* lp = s.clarityOn ? kLowPass8 : kLowPass16;
    s.lowPass = firamp::Decimator::design(secondOrder(warp(lp[0], rate), lp[1], false), secondOrder(warp(lp[0], rate), lp[2], false), s.over);
    const double crossK = warp(kClarityK, rate);
    s.clarityLow = secondOrder(crossK, kClarityQ, false);
    s.clarityHigh = secondOrder(crossK, kClarityQ, true);
    s.clarityNear = static_cast<float>((1.0 + blend) / 2.0);
    s.clarityFar = static_cast<float>((1.0 - blend) / 2.0);
    {
        // What DirectMix adds goes through the all-pass of the crossover, so that it stays in phase with the two bands
        const double a = (1.0 - crossK) / (1.0 + crossK);
        s.clarityDry.b0 = static_cast<float>(-a);
        s.clarityDry.b1 = 1.0f;
        s.clarityDry.a1 = static_cast<float>(a);
    }
    s.direct = static_cast<float>(p.directMix * steps(kStageSteps - curveSteps - makeup));

    // --- Compressor ---
    s.compOn = p.compressor > 0.0f;
    {
        const double compKnee = softKnee(kCompKnee - kCompBoost * p.compressor);
        s.compLevel = static_cast<float>(steps(makeup - kStageSteps));
        s.compInvLevel = 1.0f / s.compLevel;
        s.compDrive = static_cast<float>(steps(kCompBoost * p.compressor));
        s.compTarget = static_cast<float>(steps(compKnee - kStageSteps));
        s.compCeiling = static_cast<float>(steps(-std::max(kCompCeiling - compKnee, 0.0)));
        s.compCoef = static_cast<float>(2.0 * kPi * kCompHz * kGroup / rate);
    }

    // --- Pick ---
    s.pickOn = std::fabs(p.pick - 0.5f) >= 1e-4f;
    {
        // Below noon the scaled envelope is the slow one, above it the reference envelope
        s.pickScale = 1.25f - 0.5f * p.pick;
        s.pickCoefA = static_cast<float>(2.0 * kPi * kPickHz * std::pow(4.0, -std::max(0.0, 1.0 - 2.0 * p.pick)) / rate);
        s.pickCoefB = static_cast<float>(2.0 * kPi * kPickHz * std::pow(4.0, -std::max(0.0, 2.0 * p.pick - 1.0)) / rate);
        s.pickRelease = static_cast<float>(2.0 * kPi * kPickReleaseHz * kGroup / rate);
        const double n = 1.0 / kPickHighPass[0];
        const double k2 = 1.0 + kPickHighPass[1] * n / 2.0;  // k^2 and k / Q behind the stated coefficients
        const double k = std::sqrt(k2);
        s.pickHigh = secondOrder(warp(k, rate), k / (n - 1.0 - k2), true);
    }

    // --- Noise gate ---
    s.gateOn = p.noiseGate > 0.0f;
    {
        // The knob scales what both detectors see; the gain already applied where the gate sits caps it
        const double boost = (p.cleanSense - 0.5) * kSenseSteps +
                             std::min(kPregainSlope * std::max(kDriveBase + kDriveRange * p.gain + (p.distortedSense - 0.5) * kSenseSteps - kPregainStart, 0.0), kPregainMax);
        const double sensitivity = std::min(std::pow(2.0, 1.0 + kGateLaw[0] * (kGateLaw[1] - p.noiseGate)), steps(boost));
        s.gate = dsp::NoiseReducerCore::settingsFor(sensitivity, sampleRate);
    }
    return s;
}

std::vector<float> FirAmp::designPost(const FirAmpProfile& profile, uint32_t sampleRate) {
    // The design depends only on these: a profile's output filter at a cab setting is designed once (design cache)
    ContentKey key;
    key.value('o').value(sampleRate).value(profile.hasCab).value(profile.ampOutput).value(profile.cab);
    key.value(profile.knobs.cabHighShift).value(profile.knobs.cabLowShift).value(profile.knobs.cabCharacter);
    return firTapsCache().get(key, [&] { return designPostUncached(profile, sampleRate); });
}

std::vector<float> FirAmp::designPostUncached(const FirAmpProfile& profile, uint32_t sampleRate) {
    // A profile without cab gets a flat one (no DC), so the cab parameters and the filter length stay the same
    firamp::Table cab = profile.cab;
    if (!profile.hasCab) {
        cab.fill(1.0f);
        cab[0] = 0.0f;
    }
    cab = firamp::shapeCab(cab, profile.knobs.cabHighShift, profile.knobs.cabLowShift, profile.knobs.cabCharacter);
    firamp::Table post = profile.ampOutput;
    for (size_t k = 0; k < post.size(); ++k) post[k] *= cab[k];
    std::vector<float> taps = firamp::convertTaps(firamp::designFir(post, firamp::kPostTaps, firamp::kPostFirstCall), firamp::kPostTaps, sampleRate);
    std::reverse(taps.begin(), taps.end());
    padTaps(taps);
    return taps;
}

FirAmp::FirAmp(const FirAmpProfile& profile, uint32_t sampleRate, bool design) : s_(computeSettings(profile, sampleRate)) {
    if (!design) {
        std::vector<float> pre = firamp::convertTaps(std::vector<float>(firamp::kPreTaps, 0.0f), firamp::kPreTaps, sampleRate);
        std::vector<float> post = firamp::convertTaps(std::vector<float>(firamp::kPostTaps, 0.0f), firamp::kPostTaps, sampleRate);
        padTaps(pre);
        padTaps(post);
        pre_.set(FirTaps(std::move(pre)));
        post_.set(FirTaps(std::move(post)));
        const size_t hum = static_cast<size_t>(std::lround(kHumSeconds * sampleRate));
        gate_.allocate(hum, hum);
        rampGroups_ = static_cast<uint32_t>(std::max(1L, std::lround(kRampSeconds * sampleRate / kGroup)));
        reset();
        return;
    }
    ContentKey key;
    key.value('i').value(sampleRate).value(profile.ampInput);
    std::vector<float> pre = firTapsCache().get(key, [&] {
        std::vector<float> taps = firamp::convertTaps(firamp::designFir(profile.ampInput, firamp::kPreTaps, firamp::kPreFirstCall), firamp::kPreTaps, sampleRate);
        std::reverse(taps.begin(), taps.end());
        padTaps(taps);
        return taps;
    });
    pre_.set(FirTaps(std::move(pre)));
    post_.set(FirTaps(designPost(profile, sampleRate)));
    const size_t hum = static_cast<size_t>(std::lround(kHumSeconds * sampleRate));
    gate_.allocate(hum, hum);
    rampGroups_ = static_cast<uint32_t>(std::max(1L, std::lround(kRampSeconds * sampleRate / kGroup)));
    reset();
}

void FirAmp::clearStage() noexcept {
    lowPass_.fill(0.0f);
    clarityLow_.clear();
    clarityHigh_.clear();
    clarityDry_.clear();
    curveIn_.fill(0.0f);
}

void FirAmp::clearGate() noexcept {
    gate_.clear();  // the gate starts closed
}

void FirAmp::clearCompressor() noexcept {
    compUp_ = compDown_ = 0.0f;
    compRatio_ = 1.0f;
}

void FirAmp::clearPick() noexcept {
    pickHigh_[0].clear();
    pickHigh_[1].clear();
    pickEnvA_ = pickEnvB_ = 0.0f;
    pickPeak_.fill(0.0f);
    pickHold_.fill(0.0f);
    pickGain_ = 1.0f;
}

void FirAmp::reset() noexcept {
    for (OnePole* f : {&inputShelf_, &highPass_, &tilt_, &lowCut1_, &cabShelf_, &eq_[0], &eq_[1], &eq_[2]}) f->clear();
    lowCut2_.clear();
    cabCut_.clear();
    pre_.clear();
    post_.clear();
    in_.fill(0.0f);
    out_.fill(0.0f);
    fill_ = 0;
    wholeBlocks_ = false;
    preGain_ = s_.preGain;
    postGain_ = s_.postGain;
    direct_ = s_.direct;
    rampLeft_ = 0;
    played_ = false;
    clearStage();
    clearGate();
    clearCompressor();
    clearPick();
    envelope_ = 0.0f;
    groupDrive_ = kEnvFloor;
    groupUndo_ = 1.0f / kEnvFloor;
}

void FirAmp::apply(Update& update) noexcept {
    const Settings& next = update.settings;
    const bool stage = next.clarityOn != s_.clarityOn;  // the curve changes rate and the number of its inputs
    const bool gateStarts = next.gateOn && !s_.gateOn, compStarts = next.compOn && !s_.compOn, pickStarts = next.pickOn && !s_.pickOn;
    s_ = next;
    post_.swapTaps(update.postTaps);
    if (stage) clearStage();
    if (gateStarts) clearGate();
    if (compStarts) clearCompressor();
    if (pickStarts) clearPick();
    if (!played_) {
        // Nothing sounds yet: the settings are simply the ones the first sample is played with
        preGain_ = s_.preGain;
        postGain_ = s_.postGain;
        direct_ = s_.direct;
        rampLeft_ = 0;
        return;
    }
    const float groups = static_cast<float>(rampGroups_);
    preStep_ = (s_.preGain - preGain_) / groups;
    postStep_ = (s_.postGain - postGain_) / groups;
    directStep_ = (s_.direct - direct_) / groups;
    rampLeft_ = rampGroups_;
}

void FirAmp::process(const float* in, float* out, uint32_t n) noexcept {
    played_ = played_ || n > 0;
    // Whole blocks go through the filters kBlock samples at once. After other sizes the first whole block still goes group by
    // group: the filters then have their past to transform again, which only pays off when more blocks follow.
    const bool whole = n > 0 && fill_ == 0 && n % kBlock == 0;
    const bool blocks = whole && (wholeBlocks_ || (pre_.blockReady() && post_.blockReady()));
    wholeBlocks_ = whole;
    if (blocks) {
        for (uint32_t i = 0; i < n; i += kBlock) {
            float y[kBlock];
            processGroups(in + i, y, kBlock);
            // The same delay as below: what a group gives is heard from its last sample on
            std::copy(out_.begin() + 1, out_.end(), out + i);
            std::copy(y, y + kBlock - kLatencySamples, out + i + kLatencySamples);
            std::copy(y + kBlock - kGroup, y + kBlock, out_.begin());
        }
        return;
    }
    for (uint32_t i = 0; i < n; ++i) {
        in_[fill_] = in[i];
        if (++fill_ == kGroup) {
            processGroups(in_.data(), out_.data(), kGroup);
            fill_ = 0;
        }
        out[i] = out_[fill_];
    }
}

// Pick: gain from the ratio of two envelopes of the treble of the amp input, one of them slower
float FirAmp::pickRatio(const float* in) noexcept {
    for (int i = 0; i < kGroup; ++i) {
        const float s = std::fabs(pickHigh_[1].run(s_.pickHigh, pickHigh_[0].run(s_.pickHigh, in[i]))) + kPickFloor;
        pickEnvA_ += s_.pickCoefA * (s_.pickScale * s - pickEnvA_);
        pickEnvB_ += s_.pickCoefB * (s - pickEnvB_);
    }
    // Two peak followers in series (instant attack), then a hold that ignores small drops
    auto follow = [&](float e, size_t which) {
        for (size_t stage = 0; stage < 2; ++stage) {
            float& peak = pickPeak_[2 * which + stage];
            peak = std::max(peak + s_.pickRelease * (e - peak), e);
            e = peak;
        }
        float& held = pickHold_[which];
        held = std::max(e, std::min(held, e + kPickHoldDepth * held));
        return held;
    };
    const float up = follow(pickEnvA_, 0), down = follow(pickEnvB_, 1);
    return std::min(up / down, kMaxRatio);
}

// Compressor: gain = rms of a boosted, soft-clipped copy over the rms of the signal, then a hard ceiling
void FirAmp::compress(float* y) noexcept {
    const float d = y[kGroup - 1] * s_.compLevel;
    const float u = std::clamp(s_.compDrive * d, -1.0f, 1.0f);
    const float shaped = s_.compTarget * (2.0f * u - u * std::fabs(u));
    compUp_ += s_.compCoef * (shaped * shaped - compUp_);
    compDown_ += s_.compCoef * (d * d - compDown_);
    const float ratio = std::min(coarseRoot(compUp_) / coarseRoot(compDown_), kMaxRatio);
    for (int i = 0; i < kGroup; ++i) {
        const float gain = compRatio_ + (ratio - compRatio_) * (static_cast<float>(i + 1) / kGroup);
        y[i] = std::clamp(y[i] * s_.compLevel * gain, -s_.compCeiling, s_.compCeiling) * s_.compInvLevel;
    }
    compRatio_ = ratio;
}

// `n` samples (a group or a block) through the whole amp, one part after the other; `in` and `out` do not overlap
void FirAmp::processGroups(const float* in, float* out, uint32_t n) noexcept {
    constexpr uint32_t kMostGroups = kBlock / kGroup;
    const uint32_t groups = n / kGroup;
    float v[kBlock], pick[kMostGroups], pre[kMostGroups], post[kMostGroups], direct[kMostGroups];
    for (uint32_t g = 0; g < groups; ++g) {
        pick[g] = s_.pickOn ? pickRatio(in + g * kGroup) : 1.0f;
        // After a knob moved the gains glide to their new values, one step per group
        if (rampLeft_ > 0) {
            if (--rampLeft_ == 0) {
                preGain_ = s_.preGain;
                postGain_ = s_.postGain;
                direct_ = s_.direct;
            } else {
                preGain_ += preStep_;
                postGain_ += postStep_;
                direct_ += directStep_;
            }
        }
        pre[g] = preGain_;
        post[g] = postGain_;
        direct[g] = direct_;
    }

    // Input filter, up to the curve input (1 = nominal clip level)
    inputShelf_.runAll(s_.inputShelf, in, v, n);
    if (s_.gateOn) gate_.process(s_.gate, v, v, n);
    runSeries<2>({&highPass_, &tilt_}, {&s_.highPass, &s_.tilt}, v, n);
    pre_.run(v, n);
    if (s_.eqBeforeAmp) runSeries<3>({&eq_[0], &eq_[1], &eq_[2]}, {&s_.eq[0], &s_.eq[1], &s_.eq[2]}, v, n);

    for (uint32_t g = 0; g < groups; ++g) {
        float* x = v + g * kGroup;
        for (int i = 0; i < kGroup; ++i) x[i] *= pre[g];
        // Gain computer: the drive of the curve follows the envelope of its input, down to a quarter for quiet signals
        envelope_ += s_.envCoef * (std::min(std::fabs(x[kGroup - 1]) * s_.invFullDrive, 1.0f) - envelope_);
        const float drive = std::max(2.0f * envelope_ - envelope_ * envelope_, kEnvFloor);
        const float undo = 1.0f / drive;
        float y[kGroup], bands[2][kGroup];
        if (s_.clarityOn) {
            // Clarity: the low band and minus the high band, each keeping a share of the other, through their own curves
            for (int i = 0; i < kGroup; ++i) {
                const float low = clarityLow_.run(s_.clarityLow, x[i]), high = clarityHigh_.run(s_.clarityHigh, x[i]);
                bands[0][i] = s_.clarityNear * low - s_.clarityFar * high;
                bands[1][i] = s_.clarityFar * low - s_.clarityNear * high;
            }
        }
        const float step = 1.0f / static_cast<float>(kGroup * s_.over);
        firamp::runStage(s_.curve, s_.lowPass, lowPass_, {groupDrive_ * s_.boost, (drive - groupDrive_) * step * s_.boost},
                         {groupUndo_ * s_.invBoost, (undo - groupUndo_) * step * s_.invBoost}, s_.clarityOn ? bands[0] : x,
                         s_.clarityOn ? bands[1] : nullptr, curveIn_, y);
        if (direct[g] != 0.0f) {
            for (int i = 0; i < kGroup; ++i) y[i] += direct[g] * (s_.clarityOn ? clarityDry_.run(s_.clarityDry, x[i]) : x[i]);
        }
        groupDrive_ = drive;
        groupUndo_ = undo;
        if (s_.compOn) compress(y);
        for (int i = 0; i < kGroup; ++i) x[i] = y[i] * (pickGain_ + (pick[g] - pickGain_) * (static_cast<float>(i + 1) / kGroup));
        pickGain_ = pick[g];
    }

    // Output filter: low cut, resonance of the cab, amp x cab, cab shelf, EQ, level
    lowCut1_.runAll(s_.lowCut1, v, v, n);
    lowCut2_.runAll(s_.lowCut2, v, v, n);
    if (s_.cabCutOn) cabCut_.runAll(s_.cabCut, v, v, n);
    post_.run(v, n);
    if (s_.eqBeforeAmp) {
        cabShelf_.runAll(s_.cabShelf, v, v, n);
    } else {
        runSeries<4>({&cabShelf_, &eq_[0], &eq_[1], &eq_[2]}, {&s_.cabShelf, &s_.eq[0], &s_.eq[1], &s_.eq[2]}, v, n);
    }
    for (uint32_t i = 0; i < n; ++i) out[i] = v[i] * post[i / kGroup];
}

CostEstimate FirAmp::estimateCost() const {
    CostEstimate c;
    c.name = "fir_amp";
    const double paths = s_.clarityOn ? 2.0 : 1.0;
    // Whole blocks: each FIR is two real transforms of 2 kBlock samples (14 multiply-adds and 6 other operations per sample
    // each) and four multiply-adds per part of kBlock taps
    const double parts = std::ceil(static_cast<double>(pre_.size()) / kBlock) + std::ceil(static_cast<double>(post_.size()) / kBlock);
    // Then four multiply-adds per oversampled value and 19 per sample for its low-passes, eight first-order sections and one
    // biquad at the input rate
    c.macsPerSample = 4.0 * 14.0 + 4.0 * parts + s_.over * 4.0 + 19.0 + 8.0 * 3.0 + 5.0 + (s_.cabCutOn ? 5.0 : 0.0) + (s_.clarityOn ? 13.0 : 0.0);
    // The curve and its ramps at the oversampled rate, then the gate, compressor and pick stages when they are on
    c.otherOpsPerSample = 4.0 * 6.0 + s_.over * (3.0 + 12.0 * paths) + (s_.gateOn ? 30.0 : 0.0) + (s_.compOn ? 12.0 : 0.0) + (s_.pickOn ? 24.0 : 0.0);
    c.modelBytes = pre_.modelBytes() + post_.modelBytes();
    c.stateBytes = pre_.stateBytes() + post_.stateBytes() + gate_.capacity() * sizeof(float);
    c.latencySamples = kLatencySamples;
    return c;
}

}  // namespace jamzero::guitar
