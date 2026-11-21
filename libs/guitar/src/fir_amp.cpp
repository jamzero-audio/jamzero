#include "fir_amp.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

namespace audionode::guitar {

namespace {

using json = nlohmann::json;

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
// Noise gate
constexpr double kHumSeconds = 0.02;                        // the hum canceller subtracts the signal 20 ms earlier (50 Hz and harmonics)
constexpr double kGateLaw[2] = {32.0 / 3.0, 0.011462};      // sensitivity = 2^(1 + 32/3 (0.011462 - knob))
constexpr float kGateOne = 1.0f - 1.0f / 8388608.0f;        // largest value of the detectors
constexpr float kGateFloor = 1.0f / 2048.0f;                // lowest coefficient of the sliding low-pass (3.4 Hz)
constexpr float kGateDead = 1.0f / 1024.0f;                 // level under which the hum detector sees nothing
constexpr uint32_t kGateBlock = 64;                         // the hum detector is limited once per block of 64 samples at 44.1 kHz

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

// Model interface of the FIR amp
class FirAmpModel final : public NeuralModel {
public:
    FirAmpModel(const FirAmpProfile& profile, uint32_t sampleRate) : amp_(profile, sampleRate) {
        info_.name = profile.name;
        info_.architecture = "fir_amp";
        info_.hiddenUnits = 0;
        info_.layers = 0;
        info_.trainedSampleRate = sampleRate;
        info_.receptiveField = static_cast<uint32_t>(amp_.preTaps() + amp_.postTaps());
        info_.parameterCount = (profile.hasCab ? 3u : 2u) * firamp::kBins + sizeof(kKnobKeys) / sizeof(kKnobKeys[0]);
        info_.engineCost = amp_.estimateCost();
    }

    const NeuralModelInfo& info() const noexcept override { return info_; }

    void reset() noexcept override { amp_.reset(); }

    void process(const float* in, float* out, uint32_t n) noexcept override { amp_.process(in, out, n); }

private:
    FirAmp amp_;
    NeuralModelInfo info_;
};

}  // namespace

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
            key != "level_db" && key != "amp_input" && key != "amp_output" && key != "cab") {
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
    if (root.contains("eq_before_amp")) {
        if (!root["eq_before_amp"].is_boolean()) return fail(error, "profile: eq_before_amp must be a boolean");
        p.eqBeforeAmp = root["eq_before_amp"].get<bool>();
    }
    profile = std::move(p);
    return true;
}

std::unique_ptr<NeuralModel> makeFirAmpModel(std::string_view text, uint32_t sampleRate, std::string* error) {
    if (!isFirAmpSampleRate(sampleRate)) {
        fail(error, "the FIR amp runs at 44100 or 48000 Hz, not " + std::to_string(sampleRate));
        return nullptr;
    }
    FirAmpProfile profile;
    if (!parseFirAmpProfile(text, profile, error)) return nullptr;
    return std::make_unique<FirAmpModel>(profile, sampleRate);
}

// ---------------------------------------------------------------------------------------------------------------------

void FirAmp::Fir::set(const std::vector<float>& taps) {
    count_ = taps.size();
    reversed_.assign(taps.rbegin(), taps.rend());
    history_.assign(2 * count_, 0.0f);
    pos_ = 0;
}

void FirAmp::Fir::clear() noexcept {
    std::fill(history_.begin(), history_.end(), 0.0f);
    pos_ = 0;
}

float FirAmp::Fir::run(float x) noexcept {
    history_[pos_] = x;
    history_[pos_ + count_] = x;
    pos_ = pos_ + 1 == count_ ? 0 : pos_ + 1;
    const float* h = history_.data() + pos_;  // oldest sample first
    const float* t = reversed_.data();
    float acc = 0.0f;
    for (size_t i = 0; i < count_; ++i) acc += h[i] * t[i];
    return acc;
}

FirAmp::FirAmp(const FirAmpProfile& profile, uint32_t sampleRate) {
    const FirAmpKnobs& p = profile.knobs;
    const double rate = sampleRate;
    const double ratio = kRefRate / rate;

    // First-order section with gain `low` at DC and `high` at the top, crossing at fc
    auto crossover = [&](double fc, double low, double high) {
        const double k = std::tan(kPi * fc / rate);
        OnePole s;
        s.b0 = static_cast<float>((low * k + high) / (1.0 + k));
        s.b1 = static_cast<float>((low * k - high) / (1.0 + k));
        s.a1 = static_cast<float>((1.0 - k) / (1.0 + k));
        return s;
    };

    // --- Filters ---
    {
        const double kp = 1.0 / std::tan(kPi * kInputShelfPoleHz / rate), kz = 1.0 / std::tan(kPi * kInputShelfZeroHz / rate);
        inputShelf_.b0 = static_cast<float>((1.0 + kz) / (1.0 + kp));
        inputShelf_.b1 = static_cast<float>((1.0 - kz) / (1.0 + kp));
        inputShelf_.a1 = static_cast<float>((kp - 1.0) / (kp + 1.0));
    }
    highPass_ = crossover(kInputHighPassHz, 0.0, 1.0);
    {
        const double d = p.definition;
        tilt_ = crossover(kTiltHz * std::pow(2.0, kTiltOctaves * d), std::pow(10.0, -kTiltDb * d / 20.0), std::pow(10.0, kTiltDb * d / 20.0));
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
        lowCut1_.b0 = static_cast<float>((w - root) / (w + c[3]));
        lowCut1_.b1 = static_cast<float>(-(w + root) / (w + c[3]));
        lowCut1_.a1 = static_cast<float>((w - c[3]) / (w + c[3]));
        const double norm = w * w + a1 * w + a0;
        lowCut2_.k.b0 = static_cast<float>((w * w + b1 * w + b0) / norm);
        lowCut2_.k.b1 = static_cast<float>(2.0 * (b0 - w * w) / norm);
        lowCut2_.k.b2 = static_cast<float>((w * w - b1 * w + b0) / norm);
        lowCut2_.k.a1 = static_cast<float>(2.0 * (a0 - w * w) / norm);
        lowCut2_.k.a2 = static_cast<float>((w * w - a1 * w + a0) / norm);
    }
    {
        // A cut moves the pole up so that the zero stays at the corner
        const double gain = profile.hasCab ? profile.cabShelfDb : 0.0;
        cabShelf_ = crossover(kCabShelfHz * std::pow(2.0, -std::min(gain, 0.0) / 6.0), std::pow(10.0, gain / 20.0), 1.0);
    }
    {
        // Two crossovers share the Bass / Middle / Treble gains and slide with them, then the Presence shelf (a cut slides it down)
        auto band = [](double x) { return kEqSteps * (2.0 * x - x * x) - kEqOffset; };
        const double b = band(p.bass), m = band(p.middle) / 2.0, t = band(p.treble), pr = kPresenceSteps * (p.presence - 0.5);
        eq_[0] = crossover(kEqHz[0] * std::pow(2.0, (m - b / 2.0) / 12.0), steps(b - m), steps(m));
        eq_[1] = crossover(kEqHz[1] * std::pow(2.0, (t / 2.0 - m) / 12.0), steps(m), steps(t - m));
        eq_[2] = crossover(kEqHz[2] * std::pow(2.0, 2.0 * std::min(pr, 0.0) / 12.0), 1.0, steps(pr));
        eqBeforeAmp_ = profile.eqBeforeAmp;
    }
    {
        // A profile without cab gets a flat one (no DC), so the cab parameters and the filter length stay the same
        firamp::Table cab = profile.cab;
        if (!profile.hasCab) {
            cab.fill(1.0f);
            cab[0] = 0.0f;
        }
        cab = firamp::shapeCab(cab, p.cabHighShift, p.cabLowShift, p.cabCharacter);
        firamp::Table post = profile.ampOutput;
        for (size_t k = 0; k < post.size(); ++k) post[k] *= cab[k];
        pre_.set(firamp::convertTaps(firamp::designFir(profile.ampInput, firamp::kPreTaps, firamp::kPreFirstCall), firamp::kPreTaps, sampleRate));
        post_.set(firamp::convertTaps(firamp::designFir(post, firamp::kPostTaps, firamp::kPostFirstCall), firamp::kPostTaps, sampleRate));
    }

    // --- Gain law ---
    const double total = kDriveBase + kDriveRange * p.gain + (p.distortedSense - 0.5) * kSenseSteps;  // drive in front of the curve
    const double curveSteps = total - (p.cleanSense - 0.5) * kSenseSteps;                             // drive of the curve itself
    const double makeup = softKnee(kMakeupBase + kMakeupClean * p.cleanGain - curveSteps);
    const double blend = 2.0 * p.clarity - p.clarity * p.clarity;  // separation of the two bands of Clarity
    const double claritySteps = p.clarity > 0.0f ? kClaritySteps[0] + (kClaritySteps[1] - kClaritySteps[0]) * blend : 0.0;
    preGain_ = static_cast<float>(steps(total));
    postGain_ = static_cast<float>(std::pow(10.0, (kOutDb + profile.levelDb + (p.volume - 0.5) * kVolumeDb) / 20.0) * steps(makeup));

    // --- Tube stage ---
    clarityOn_ = p.clarity > 0.0f;
    over_ = clarityOn_ ? 8 : 16;
    knee_ = p.tubeShape;
    hardClip_ = knee_ > 0.999f;
    kneeSpan_ = 2.0f - 2.0f * knee_;
    kneeCurve_ = hardClip_ ? 0.0f : 0.25f / (1.0f - knee_);
    const double bias = std::clamp(p.tubeBias + std::min(0.0, (curveSteps + claritySteps) / kBiasFadeSteps - 1.0), 0.0, 1.0);
    clipUp_ = static_cast<float>(steps(kClipUp[0] * (1.0 - bias) + kClipUp[1] * bias));
    clipDown_ = static_cast<float>(steps(-(kClipDown[0] * (1.0 - bias) + kClipDown[1] * bias)));
    invClipUp_ = 1.0f / clipUp_;
    invClipDown_ = 1.0f / clipDown_;
    boost_ = static_cast<float>(steps(claritySteps));
    invBoost_ = 1.0f / boost_;
    envCoef_ = static_cast<float>(1.0 - std::pow(1.0 - kEnvCoef, ratio));
    invFullDrive_ = static_cast<float>(1.0 / steps(kFullDrive[0] + kFullDrive[1] * p.tubeShape + kFullDrive[2] * p.powerSagging));
    const double* lp = clarityOn_ ? kLowPass8 : kLowPass16;
    lowPass_[0].k = secondOrder(warp(lp[0], rate), lp[1], false);
    lowPass_[1].k = secondOrder(warp(lp[0], rate), lp[2], false);
    const double crossK = warp(kClarityK, rate);
    clarityLow_.k = secondOrder(crossK, kClarityQ, false);
    clarityHigh_.k = secondOrder(crossK, kClarityQ, true);
    clarityNear_ = static_cast<float>((1.0 + blend) / 2.0);
    clarityFar_ = static_cast<float>((1.0 - blend) / 2.0);
    {
        // What DirectMix adds goes through the all-pass of the crossover, so that it stays in phase with the two bands
        const double a = (1.0 - crossK) / (1.0 + crossK);
        clarityDry_.b0 = static_cast<float>(-a);
        clarityDry_.b1 = 1.0f;
        clarityDry_.a1 = static_cast<float>(a);
    }
    direct_ = static_cast<float>(p.directMix * steps(kStageSteps - curveSteps - makeup));

    // --- Compressor ---
    compOn_ = p.compressor > 0.0f;
    {
        const double knee = softKnee(kCompKnee - kCompBoost * p.compressor);
        compLevel_ = static_cast<float>(steps(makeup - kStageSteps));
        compInvLevel_ = 1.0f / compLevel_;
        compDrive_ = static_cast<float>(steps(kCompBoost * p.compressor));
        compTarget_ = static_cast<float>(steps(knee - kStageSteps));
        compCeiling_ = static_cast<float>(steps(-std::max(kCompCeiling - knee, 0.0)));
        compCoef_ = static_cast<float>(2.0 * kPi * kCompHz * kGroup / rate);
    }

    // --- Pick ---
    pickOn_ = std::fabs(p.pick - 0.5f) >= 1e-4f;
    {
        // Below noon the scaled envelope is the slow one, above it the reference envelope
        pickScale_ = 1.25f - 0.5f * p.pick;
        pickCoefA_ = static_cast<float>(2.0 * kPi * kPickHz * std::pow(4.0, -std::max(0.0, 1.0 - 2.0 * p.pick)) / rate);
        pickCoefB_ = static_cast<float>(2.0 * kPi * kPickHz * std::pow(4.0, -std::max(0.0, 2.0 * p.pick - 1.0)) / rate);
        pickRelease_ = static_cast<float>(2.0 * kPi * kPickReleaseHz * kGroup / rate);
        const double n = 1.0 / kPickHighPass[0];
        const double k2 = 1.0 + kPickHighPass[1] * n / 2.0;  // k^2 and k / Q behind the stated coefficients
        const double k = std::sqrt(k2);
        const dsp::BiquadCoeffs high = secondOrder(warp(k, rate), k / (n - 1.0 - k2), true);
        pickHigh_[0].k = high;
        pickHigh_[1].k = high;
    }

    // --- Noise gate ---
    gateOn_ = p.noiseGate > 0.0f;
    {
        // The knob scales what both detectors see; the gain already applied where the gate sits caps it
        const double boost = (p.cleanSense - 0.5) * kSenseSteps +
                             std::min(kPregainSlope * std::max(kDriveBase + kDriveRange * p.gain + (p.distortedSense - 0.5) * kSenseSteps - kPregainStart, 0.0), kPregainMax);
        const double sensitivity = std::min(std::pow(2.0, 1.0 + kGateLaw[0] * (kGateLaw[1] - p.noiseGate)), steps(boost));
        gateLevel_ = static_cast<float>(512.0 * sensitivity);
        gateDiff_ = static_cast<float>(256.0 * sensitivity);
        gateRate_ = static_cast<float>(ratio);
        gateBlock_ = static_cast<uint32_t>(std::lround(kGateBlock / ratio));
        hum_.assign(static_cast<size_t>(std::lround(kHumSeconds * rate)), 0.0f);
    }
    reset();
}

void FirAmp::reset() noexcept {
    for (OnePole* s : {&inputShelf_, &highPass_, &tilt_, &lowCut1_, &cabShelf_, &eq_[0], &eq_[1], &eq_[2], &clarityDry_}) s->clear();
    for (Biquad* b : {&lowCut2_, &lowPass_[0], &lowPass_[1], &clarityLow_, &clarityHigh_, &pickHigh_[0], &pickHigh_[1]}) b->clear();
    pre_.clear();
    post_.clear();
    in_.fill(0.0f);
    out_.fill(0.0f);
    fill_ = 0;
    std::fill(hum_.begin(), hum_.end(), 0.0f);
    humPos_ = 0;
    gateCount_ = 0;
    gateDetector_ = gateHeld_ = gatePrev_ = gateLow1_ = gateLow2_ = 0.0f;
    gateCoef_ = kGateFloor;  // the gate starts closed
    envelope_ = 0.0f;
    groupDrive_ = sampleDrive_ = kEnvFloor;
    groupUndo_ = sampleUndo_ = 1.0f / kEnvFloor;
    curveIn_.fill(0.0f);
    compUp_ = compDown_ = 0.0f;
    compRatio_ = 1.0f;
    pickEnvA_ = pickEnvB_ = 0.0f;
    pickPeak_.fill(0.0f);
    pickHold_.fill(0.0f);
    pickGain_ = 1.0f;
}

void FirAmp::process(const float* in, float* out, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i) {
        in_[fill_] = in[i];
        if (++fill_ == kGroup) {
            processGroup();
            fill_ = 0;
        }
        out[i] = out_[fill_];
    }
}

// Noise gate: it does not turn the level down, it removes hum and treble while the signal is quiet
float FirAmp::gate(float x) noexcept {
    if (gateCount_ == 0) gateDetector_ = gateHeld_;
    gateCount_ = gateCount_ + 1 == gateBlock_ ? 0 : gateCount_ + 1;
    gateHeld_ = std::min(gateDetector_, kGateOne);

    // Hum canceller: while the level is low the signal is replaced by (signal - signal 20 ms earlier) / 2
    const float level = std::clamp(std::fabs(gateLevel_ * x) - kGateDead, 0.0f, kGateOne);
    gateDetector_ += gateRate_ * (level * 0.25f - gateHeld_ * (1.0f / 512.0f));
    const float open = std::min(2.0f * gateDetector_, kGateOne);
    const float earlier = hum_[humPos_];
    hum_[humPos_] = x;
    humPos_ = humPos_ + 1 == hum_.size() ? 0 : humPos_ + 1;
    const float m = 0.5f * (x * (1.0f + open) - earlier * (1.0f - open));

    // Sliding low-pass: two one-poles whose coefficient rises with the sample-to-sample difference and falls as 1 / time
    const float diff = std::min(std::fabs(gateDiff_ * (m - gatePrev_)), kGateOne);
    gatePrev_ = m;
    gateCoef_ *= 1.0f - gateRate_ * gateCoef_ * (1.0f / 64.0f) + 64.0f * diff;
    gateCoef_ = std::clamp(gateCoef_, kGateFloor, kGateOne);
    const float coef = gateRate_ * gateCoef_ / (1.0f - (1.0f - gateRate_) * gateCoef_);  // the same corner at this sample rate
    gateLow1_ += coef * (m - gateLow1_);
    gateLow2_ += coef * (gateLow1_ - gateLow2_);
    return gateLow2_;
}

// Saturation curve with its own clip level per polarity: linear below the knee, a parabola up to the clip level, then flat
float FirAmp::curve(float x) const noexcept {
    const float clip = x >= 0.0f ? clipUp_ : clipDown_;
    const float a = std::fabs(x) * (x >= 0.0f ? invClipUp_ : invClipDown_);
    float r;
    if (hardClip_) {
        r = std::min(a, 1.0f);
    } else {
        const float u = std::clamp(a - knee_, 0.0f, kneeSpan_);
        r = std::min(a, knee_) + u - u * u * kneeCurve_;
    }
    return std::copysign(clip * r, x);
}

// One sample through the oversampled curve: the input, the drive factor and its inverse ramp from their previous values
float FirAmp::stageSample(float v, float drive, float undo) noexcept {
    const float step = 1.0f / static_cast<float>(over_);
    const float driveStep = (drive - sampleDrive_) * step, undoStep = (undo - sampleUndo_) * step;
    float d = sampleDrive_ * boost_, u = sampleUndo_ * invBoost_;
    const float dStep = driveStep * boost_, uStep = undoStep * invBoost_;
    float y = 0.0f;
    if (!clarityOn_) {
        float x = curveIn_[0];
        const float xStep = (v - x) * step;
        for (int m = 0; m < over_; ++m) {
            d += dStep;
            u += uStep;
            x += xStep;
            y = lowPass_[1].run(lowPass_[0].run(curve(d * x) * u));
        }
        curveIn_[0] = v;
    } else {
        // Clarity: the low band and minus the high band, each keeping a share of the other, through their own curves
        const float low = clarityLow_.run(v), high = clarityHigh_.run(v);
        const float in0 = clarityNear_ * low - clarityFar_ * high, in1 = clarityFar_ * low - clarityNear_ * high;
        float x0 = curveIn_[0], x1 = curveIn_[1];
        const float step0 = (in0 - x0) * step, step1 = (in1 - x1) * step;
        for (int m = 0; m < over_; ++m) {
            d += dStep;
            u += uStep;
            x0 += step0;
            x1 += step1;
            y = lowPass_[1].run(lowPass_[0].run((curve(d * x0) + curve(d * x1)) * u));
        }
        curveIn_[0] = in0;
        curveIn_[1] = in1;
    }
    sampleDrive_ = drive;
    sampleUndo_ = undo;
    return y;
}

// Pick: gain from the ratio of two envelopes of the treble of the amp input, one of them slower
float FirAmp::pickRatio() noexcept {
    for (int i = 0; i < kGroup; ++i) {
        const float s = std::fabs(pickHigh_[1].run(pickHigh_[0].run(in_[static_cast<size_t>(i)]))) + kPickFloor;
        pickEnvA_ += pickCoefA_ * (pickScale_ * s - pickEnvA_);
        pickEnvB_ += pickCoefB_ * (s - pickEnvB_);
    }
    // Two peak followers in series (instant attack), then a hold that ignores small drops
    auto follow = [&](float e, size_t which) {
        for (size_t stage = 0; stage < 2; ++stage) {
            float& peak = pickPeak_[2 * which + stage];
            peak = std::max(peak + pickRelease_ * (e - peak), e);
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
    const float d = y[kGroup - 1] * compLevel_;
    const float u = std::clamp(compDrive_ * d, -1.0f, 1.0f);
    const float shaped = compTarget_ * (2.0f * u - u * std::fabs(u));
    compUp_ += compCoef_ * (shaped * shaped - compUp_);
    compDown_ += compCoef_ * (d * d - compDown_);
    const float ratio = std::min(coarseRoot(compUp_) / coarseRoot(compDown_), kMaxRatio);
    for (int i = 0; i < kGroup; ++i) {
        const float gain = compRatio_ + (ratio - compRatio_) * (static_cast<float>(i + 1) / kGroup);
        y[i] = std::clamp(y[i] * compLevel_ * gain, -compCeiling_, compCeiling_) * compInvLevel_;
    }
    compRatio_ = ratio;
}

void FirAmp::processGroup() noexcept {
    float v[kGroup], y[kGroup];
    const float pick = pickOn_ ? pickRatio() : 1.0f;

    // Input filter, up to the curve input (1 = nominal clip level)
    for (int i = 0; i < kGroup; ++i) {
        float s = inputShelf_.run(in_[static_cast<size_t>(i)]);
        if (gateOn_) s = gate(s);
        s = pre_.run(tilt_.run(highPass_.run(s)));
        if (eqBeforeAmp_) s = eq_[2].run(eq_[1].run(eq_[0].run(s)));
        v[i] = s * preGain_;
    }

    // Gain computer: the drive of the curve follows the envelope of its input, down to a quarter for quiet signals
    envelope_ += envCoef_ * (std::min(std::fabs(v[kGroup - 1]) * invFullDrive_, 1.0f) - envelope_);
    const float drive = std::max(2.0f * envelope_ - envelope_ * envelope_, kEnvFloor);
    const float undo = 1.0f / drive;
    for (int i = 0; i < kGroup; ++i) {
        const float t = static_cast<float>(i + 1) / kGroup;
        y[i] = stageSample(v[i], groupDrive_ + (drive - groupDrive_) * t, groupUndo_ + (undo - groupUndo_) * t);
        if (direct_ != 0.0f) y[i] += direct_ * (clarityOn_ ? clarityDry_.run(v[i]) : v[i]);
    }
    groupDrive_ = drive;
    groupUndo_ = undo;

    if (compOn_) compress(y);

    // Output filter: low cut, amp x cab, cab shelf, EQ, level
    for (int i = 0; i < kGroup; ++i) {
        const float gain = pickGain_ + (pick - pickGain_) * (static_cast<float>(i + 1) / kGroup);
        float s = post_.run(lowCut2_.run(lowCut1_.run(y[i] * gain)));
        s = cabShelf_.run(s);
        if (!eqBeforeAmp_) s = eq_[2].run(eq_[1].run(eq_[0].run(s)));
        out_[static_cast<size_t>(i)] = s * postGain_;
    }
    pickGain_ = pick;
}

CostEstimate FirAmp::estimateCost() const {
    CostEstimate c;
    c.name = "fir_amp";
    const double paths = clarityOn_ ? 2.0 : 1.0;
    // Two FIR, two biquads per oversampled sample, eight first-order sections and one biquad at the input rate
    c.macsPerSample = static_cast<double>(pre_.size() + post_.size()) + over_ * 10.0 + 8.0 * 3.0 + 5.0 + (clarityOn_ ? 13.0 : 0.0);
    // Ramps and the curve at the oversampled rate, then the gate, compressor and pick stages when they are on
    c.otherOpsPerSample = over_ * (4.0 + 10.0 * paths) + (gateOn_ ? 30.0 : 0.0) + (compOn_ ? 12.0 : 0.0) + (pickOn_ ? 24.0 : 0.0);
    c.modelBytes = (pre_.size() + post_.size()) * sizeof(float);
    c.stateBytes = (2 * (pre_.size() + post_.size()) + hum_.size()) * sizeof(float);
    c.latencySamples = kLatencySamples;
    return c;
}

}  // namespace audionode::guitar
