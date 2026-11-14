// quant-study: how much accuracy does an integer A2 WaveNet lose against float, at several drive levels?
//   quant-study [--model m.nam] [--di di.wav] [--config w:a ...] [--peaks 0.03,0.1,0.3,1] [--headroom 1.1] [--wav-dir dir]
// Reference is a double-precision run of the same network; the float32 engine of the firmware is reported as the floor to beat.
// The integer model is a bit-accurate scalar simulation of per-tensor symmetric quantization with 64-bit accumulators
// (the P4 SIMD accumulators are 40 bit; the largest accumulator seen is reported). Study code, not firmware.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "audionode/guitar/neural_model.hpp"
#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/signals.hpp"
#include "audionode/testkit/wav.hpp"
#include "common.hpp"
#include "nam_model.hpp"
#include "native_wavenet.hpp"
#include "wavenet_int16.hpp"

using namespace audionode;
using namespace audionode::guitar;
using namespace audionode::testkit;
using namespace study;

namespace {

constexpr uint32_t kRate = 48000;

template <int C>
struct LayerW {
    int K = 0, D = 0;
    std::vector<double> conv;  // [tap][out][in]
    double bias[C] = {}, mixin[C] = {}, w1[C * C] = {}, b1[C] = {};
};

template <int C>
struct Net {
    std::vector<LayerW<C>> layers;
    double rech[C] = {};
    int headK = 16;
    std::vector<double> head;  // [tap][in]
    double headBias = 0.0, headScale = 1.0, slope = 0.01;
    int receptive() const {
        int rf = headK;
        for (const auto& l : layers) rf += (l.K - 1) * l.D;
        return rf;
    }
};

// Unpacks the NAM weight stream (same order as the firmware engine)
template <int C>
Net<C> buildNet(const WaveNetSpec& s) {
    Net<C> n;
    n.slope = s.leakySlope;
    n.headK = s.headKernel;
    const float* w = s.weights.data();
    for (int c = 0; c < C; ++c) n.rech[c] = *w++;
    for (size_t li = 0; li < s.kernelSizes.size(); ++li) {
        LayerW<C> L;
        L.K = s.kernelSizes[li];
        L.D = s.dilations[li];
        L.conv.assign(static_cast<size_t>(L.K) * C * C, 0.0);
        for (int i = 0; i < C; ++i) {
            for (int j = 0; j < C; ++j) {
                for (int k = 0; k < L.K; ++k) L.conv[(static_cast<size_t>(k) * C + i) * C + j] = *w++;
            }
        }
        for (int i = 0; i < C; ++i) L.bias[i] = *w++;
        for (int i = 0; i < C; ++i) L.mixin[i] = *w++;
        for (int i = 0; i < C * C; ++i) L.w1[i] = *w++;
        for (int i = 0; i < C; ++i) L.b1[i] = *w++;
        n.layers.push_back(std::move(L));
    }
    n.head.assign(static_cast<size_t>(n.headK) * C, 0.0);
    for (int j = 0; j < C; ++j) {
        for (int k = 0; k < n.headK; ++k) n.head[static_cast<size_t>(k) * C + j] = *w++;
    }
    n.headBias = *w++;
    n.headScale = *w++;
    return n;
}

// Column history: at(0) is the newest column, at(b) the one pushed b samples earlier
template <typename T, int C>
class Hist {
public:
    explicit Hist(int lookback = 0) {
        int size = 1;
        while (size < lookback + 1) size <<= 1;
        cols_.assign(static_cast<size_t>(size), std::array<T, C>{});
        mask_ = size - 1;
    }
    void push(const std::array<T, C>& c) {
        pos_ = (pos_ + 1) & mask_;
        cols_[static_cast<size_t>(pos_)] = c;
    }
    const std::array<T, C>& at(int back) const { return cols_[static_cast<size_t>((pos_ - back) & mask_)]; }

private:
    std::vector<std::array<T, C>> cols_;
    int pos_ = 0, mask_ = 0;
};

struct Stats {
    std::vector<double> maxX, maxZ;  // per layer: input of the layer, pre-activation
    double maxHead = 0.0;
};

// Double-precision network, one sample at a time; optionally records the activation ranges used to pick the scales
template <int C>
class FloatRef {
public:
    FloatRef(const Net<C>& n) : net_(n), headHist_(n.headK - 1) {
        for (const auto& l : n.layers) hist_.emplace_back((l.K - 1) * l.D);
        const int warm = n.receptive() + 64;
        for (int i = 0; i < warm; ++i) step(0.0);
    }
    void record(Stats* s) {
        stats_ = s;
        if (s) {
            s->maxX.assign(net_.layers.size(), 0.0);
            s->maxZ.assign(net_.layers.size(), 0.0);
        }
    }
    double step(double in) {
        std::array<double, C> x;
        for (int c = 0; c < C; ++c) x[c] = net_.rech[c] * in;
        std::array<double, C> head{};
        for (size_t li = 0; li < net_.layers.size(); ++li) {
            const LayerW<C>& L = net_.layers[li];
            if (stats_) {
                for (int c = 0; c < C; ++c) stats_->maxX[li] = std::max(stats_->maxX[li], std::fabs(x[c]));
            }
            hist_[li].push(x);
            std::array<double, C> z;
            for (int i = 0; i < C; ++i) z[i] = L.bias[i] + L.mixin[i] * in;
            for (int k = 0; k < L.K; ++k) {
                const auto& h = hist_[li].at((L.K - 1 - k) * L.D);
                for (int i = 0; i < C; ++i) {
                    for (int j = 0; j < C; ++j) z[i] += L.conv[(static_cast<size_t>(k) * C + i) * C + j] * h[j];
                }
            }
            std::array<double, C> a;
            for (int i = 0; i < C; ++i) {
                if (stats_) stats_->maxZ[li] = std::max(stats_->maxZ[li], std::fabs(z[i]));
                a[i] = z[i] >= 0.0 ? z[i] : net_.slope * z[i];
                head[i] += a[i];
            }
            for (int i = 0; i < C; ++i) {
                double r = L.b1[i];
                for (int j = 0; j < C; ++j) r += L.w1[i * C + j] * a[j];
                x[i] += r;
            }
        }
        if (stats_) {
            for (int c = 0; c < C; ++c) stats_->maxHead = std::max(stats_->maxHead, std::fabs(head[c]));
        }
        headHist_.push(head);
        double y = net_.headBias;
        for (int k = 0; k < net_.headK; ++k) {
            const auto& h = headHist_.at(net_.headK - 1 - k);
            for (int j = 0; j < C; ++j) y += net_.head[static_cast<size_t>(k) * C + j] * h[j];
        }
        return y * net_.headScale;
    }

private:
    const Net<C>& net_;
    std::vector<Hist<double, C>> hist_;
    Hist<double, C> headHist_;
    Stats* stats_ = nullptr;
};

struct QConfig {
    int weightBits = 16, actBits = 16;
    int resBits = 0;  // residual stream width (0 = same as actBits); the conv inputs stay actBits
    double headroom = 1.1;
};

struct QStats {
    uint64_t clipIn = 0, clipX = 0, clipZ = 0, clipHead = 0;
    int64_t maxAcc = 0;
};

// Integer network: weights and activations are symmetric integers with one scale per tensor, products accumulate in 64 bits
template <int C>
class QuantSim {
public:
    QuantSim(const Net<C>& n, const Stats& st, const QConfig& cfg) : net_(n), headHist_(n.headK - 1) {
        qw_ = (int64_t{1} << (cfg.weightBits - 1)) - 1;
        qa_ = (int64_t{1} << (cfg.actBits - 1)) - 1;
        qr_ = (int64_t{1} << ((cfg.resBits ? cfg.resBits : cfg.actBits) - 1)) - 1;
        slopeQ15_ = std::llround(n.slope * 32768.0);
        sIn_ = 1.0 / static_cast<double>(qa_);
        quantize(std::vector<double>(n.rech, n.rech + C), rechQ_, sRech_);
        sx_.resize(n.layers.size());
        sr_.resize(n.layers.size());
        sz_.resize(n.layers.size());
        for (size_t li = 0; li < n.layers.size(); ++li) {
            const LayerW<C>& L = n.layers[li];
            QLayer q;
            quantize(L.conv, q.conv, q.swc);
            quantize(std::vector<double>(L.mixin, L.mixin + C), q.mixin, q.swm);
            quantize(std::vector<double>(L.w1, L.w1 + C * C), q.w1, q.sw1);
            sx_[li] = scaleOf(st.maxX[li], cfg.headroom, qa_);
            sr_[li] = scaleOf(st.maxX[li], cfg.headroom, qr_);
            sz_[li] = scaleOf(st.maxZ[li], cfg.headroom, qa_);
            for (int i = 0; i < C; ++i) q.biasAcc[i] = std::llround(L.bias[i] / (q.swc * sx_[li]));
            for (int i = 0; i < C; ++i) q.b1Acc[i] = std::llround(L.b1[i] / (q.sw1 * sz_[li]));
            layers_.push_back(std::move(q));
            hist_.emplace_back((L.K - 1) * L.D);
        }
        sh_ = scaleOf(st.maxHead, cfg.headroom, qa_);
        quantize(n.head, headQ_, swh_);
        const int warm = n.receptive() + 64;
        for (int i = 0; i < warm; ++i) step(0.0);
        stats = QStats{};
    }

    QStats stats;

    double step(double in) {
        const int64_t inq = clampTo(std::llround(in / sIn_), qa_, stats.clipIn);
        std::array<int64_t, C> x;
        for (int c = 0; c < C; ++c) x[c] = clampTo(std::llround(static_cast<double>(rechQ_[c] * inq) * sRech_ * sIn_ / sr_[0]), qr_, stats.clipX);
        std::array<int64_t, C> head{};
        for (size_t li = 0; li < layers_.size(); ++li) {
            const QLayer& q = layers_[li];
            const LayerW<C>& L = net_.layers[li];
            std::array<int64_t, C> xn;
            for (int i = 0; i < C; ++i) xn[i] = clampTo(std::llround(static_cast<double>(x[i]) * sr_[li] / sx_[li]), qa_, stats.clipX);
            hist_[li].push(xn);
            std::array<int64_t, C> a;
            for (int i = 0; i < C; ++i) {
                int64_t acc = 0;
                for (int k = 0; k < L.K; ++k) {
                    const auto& h = hist_[li].at((L.K - 1 - k) * L.D);
                    for (int j = 0; j < C; ++j) acc += q.conv[(static_cast<size_t>(k) * C + i) * C + j] * h[j];
                }
                stats.maxAcc = std::max<int64_t>(stats.maxAcc, std::llabs(acc));
                const int64_t mix = std::llround(static_cast<double>(q.mixin[i] * inq) * q.swm * sIn_ / (q.swc * sx_[li]));
                const int64_t total = acc + q.biasAcc[i] + mix;
                const int64_t zq = clampTo(std::llround(static_cast<double>(total) * q.swc * sx_[li] / sz_[li]), qa_, stats.clipZ);
                // LeakyReLU with a Q15 slope, as a 16-bit multiplier would do it
                a[i] = zq >= 0 ? zq : (zq * slopeQ15_ + 16384) >> 15;
                head[i] += std::llround(static_cast<double>(a[i]) * sz_[li] / sh_);
            }
            if (li + 1 == layers_.size()) break;  // the last residual output is not used
            const double sNext = sr_[li + 1];
            for (int i = 0; i < C; ++i) {
                int64_t acc = q.b1Acc[i];
                for (int j = 0; j < C; ++j) acc += q.w1[static_cast<size_t>(i) * C + j] * a[j];
                const double real = static_cast<double>(x[i]) * sr_[li] + static_cast<double>(acc) * q.sw1 * sz_[li];
                x[i] = clampTo(std::llround(real / sNext), qr_, stats.clipX);
            }
        }
        for (int c = 0; c < C; ++c) head[c] = clampTo(head[c], qa_, stats.clipHead);
        headHist_.push(head);
        int64_t acc = 0;
        for (int k = 0; k < net_.headK; ++k) {
            const auto& h = headHist_.at(net_.headK - 1 - k);
            for (int j = 0; j < C; ++j) acc += headQ_[static_cast<size_t>(k) * C + j] * h[j];
        }
        stats.maxAcc = std::max<int64_t>(stats.maxAcc, std::llabs(acc));
        return (static_cast<double>(acc) * swh_ * sh_ + net_.headBias) * net_.headScale;
    }

private:
    struct QLayer {
        std::vector<int64_t> conv, mixin, w1;
        double swc = 1.0, swm = 1.0, sw1 = 1.0;
        int64_t biasAcc[C] = {}, b1Acc[C] = {};
    };

    void quantize(const std::vector<double>& v, std::vector<int64_t>& out, double& scale) const {
        double m = 0.0;
        for (const double d : v) m = std::max(m, std::fabs(d));
        scale = m > 0.0 ? m / static_cast<double>(qw_) : 1.0;
        out.resize(v.size());
        for (size_t i = 0; i < v.size(); ++i) out[i] = std::llround(v[i] / scale);
    }
    static double scaleOf(double maxAbs, double headroom, int64_t qmax) {
        return std::max(maxAbs * headroom, 1e-9) / static_cast<double>(qmax);
    }
    static int64_t clampTo(int64_t v, int64_t qmax, uint64_t& clips) {
        if (v > qmax) { ++clips; return qmax; }
        if (v < -qmax) { ++clips; return -qmax; }
        return v;
    }

    const Net<C>& net_;
    int64_t qw_ = 0, qa_ = 0, qr_ = 0, slopeQ15_ = 0;
    double sIn_ = 1.0, sRech_ = 1.0, sh_ = 1.0, swh_ = 1.0;
    std::vector<int64_t> rechQ_, headQ_;
    std::vector<QLayer> layers_;
    std::vector<double> sx_, sz_, sr_;
    std::vector<Hist<int64_t, C>> hist_;
    Hist<int64_t, C> headHist_;
};

struct Args {
    std::string modelPath, diPath, wavDir, text;
    std::vector<QConfig> configs;
    std::vector<double> peaks;
};

// The whole study for one channel count
template <int C>
int runStudy(const Args& args, const NeuralModelInfo& info) {
    const std::string& modelPath = args.modelPath;
    const std::string& diPath = args.diPath;
    const std::string& wavDir = args.wavDir;
    const std::string& text = args.text;
    const std::vector<QConfig>& configs = args.configs;
    const std::vector<double>& peaks = args.peaks;
    std::string err;
    WaveNetSpec spec;
    NeuralModelInfo specInfo;
    if (!parseNamModel(text, spec, specInfo, &err)) {
        std::fprintf(stderr, "%s: %s\n", modelPath.c_str(), err.c_str());
        return 1;
    }
    WavData di;
    if (!readWav(diPath, di, &err) || di.channelCount() < 1) {
        std::fprintf(stderr, "%s: %s\n", diPath.c_str(), err.c_str());
        return 1;
    }
    const Net<C> net = buildNet<C>(spec);

    // Test signals: a plucked DI and a sweep, each followed by half a second of silence
    const size_t tail = kRate / 2;
    struct Case {
        std::string name;
        Signal in;
        size_t idleFrom;
    };
    std::vector<Case> cases;
    for (const double p : peaks) {
        for (const char* kind : {"pluck", "sweep"}) {
            Signal s = std::string(kind) == "pluck" ? withPeak(di.channels[0], p) : makeSweep(80.0, 8000.0, p, kRate, kRate);
            const size_t idle = s.size();
            s.resize(s.size() + tail, 0.0f);
            char name[64];
            std::snprintf(name, sizeof(name), "%s peak %.2f", kind, p);
            cases.push_back({name, std::move(s), idle});
        }
    }

    // Calibration on the loudest material: scales must cover the hardest drive, as they would on the device
    Signal calib = withPeak(di.channels[0], 1.0);
    const Signal sweep = makeSweep(80.0, 8000.0, 1.0, kRate, kRate);
    const Signal noise = makeNoise(0.5, kRate / 2, 7);
    calib.insert(calib.end(), sweep.begin(), sweep.end());
    calib.insert(calib.end(), noise.begin(), noise.end());
    Stats stats;
    {
        FloatRef<C> ref(net);
        ref.record(&stats);
        for (const float v : calib) ref.step(v);
    }
    double maxX = 0.0, maxZ = 0.0;
    for (size_t l = 0; l < stats.maxX.size(); ++l) {
        maxX = std::max(maxX, stats.maxX[l]);
        maxZ = std::max(maxZ, stats.maxZ[l]);
    }
    std::printf("model %s: %u channels, %u layers, %llu weights; calibration ranges: |x| <= %.3f, |z| <= %.3f, |head| <= %.3f\n",
                modelPath.c_str(), info.hiddenUnits, info.layers, static_cast<unsigned long long>(info.parameterCount), maxX, maxZ,
                stats.maxHead);

    // References and the float32 firmware engine
    std::vector<Signal> refs, f32s;
    std::string engineErr;
    for (const Case& c : cases) {
        FloatRef<C> ref(net);
        Signal r(c.in.size());
        for (size_t i = 0; i < c.in.size(); ++i) r[i] = static_cast<float>(ref.step(c.in[i]));
        refs.push_back(std::move(r));
        auto engine = loadNeuralModel(text, &engineErr, ActivationMode::Fast, NeuralEngine::Native, WaveNetPrecision::Float32);
        if (!engine) {
            std::fprintf(stderr, "engine: %s\n", engineErr.c_str());
            return 1;
        }
        Signal f(c.in.size());
        for (size_t pos = 0; pos < c.in.size(); pos += 64) {
            engine->process(c.in.data() + pos, f.data() + pos, static_cast<uint32_t>(std::min<size_t>(64, c.in.size() - pos)));
        }
        f32s.push_back(std::move(f));
    }

    for (const QConfig& cfg : configs) {
        std::printf("\n== weights %d bit, activations %d bit, residual %d bit, headroom %.2f\n", cfg.weightBits, cfg.actBits, cfg.resBits ? cfg.resBits : cfg.actBits, cfg.headroom);
        std::printf("  %-18s %8s | %9s | %9s %12s %10s | %8s %8s %8s | %s\n", "case", "ref dBFS", "f32 SNR", "int SNR", "worst 100ms", "@level",
                    "f32 hiss", "int hiss", "int DC", "clips in/x/z/head, max acc bits");
        for (size_t ci = 0; ci < cases.size(); ++ci) {
            const Case& c = cases[ci];
            QuantSim<C> sim(net, stats, cfg);
            Signal q(c.in.size());
            for (size_t i = 0; i < c.in.size(); ++i) q[i] = static_cast<float>(sim.step(c.in[i]));
            const Quality qf = measure(refs[ci], f32s[ci], c.idleFrom);
            const Quality qi = measure(refs[ci], q, c.idleFrom);
            const double accBits = std::log2(static_cast<double>(std::max<int64_t>(sim.stats.maxAcc, 1))) + 1.0;
            std::printf("  %-18s %8.1f | %7.1f dB | %7.1f dB %9.1f dB %7.1f dB | %5.0f dB %5.0f dB %5.0f dB | %llu/%llu/%llu/%llu, %.0f\n", c.name.c_str(),
                        db(rms(refs[ci], 0, c.idleFrom)), qf.snr, qi.snr, qi.worstWindowSnr, qi.worstWindowLevelDb, qf.idleDb, qi.idleDb, qi.dcDb,
                        static_cast<unsigned long long>(sim.stats.clipIn), static_cast<unsigned long long>(sim.stats.clipX),
                        static_cast<unsigned long long>(sim.stats.clipZ), static_cast<unsigned long long>(sim.stats.clipHead), accBits);
            if (!wavDir.empty() && c.name.rfind("pluck", 0) == 0) {
                WavData w;
                w.sampleRate = kRate;
                char file[256];
                w.channels = {refs[ci]};
                std::snprintf(file, sizeof(file), "%s/%s_ref.wav", wavDir.c_str(), c.name.c_str());
                for (char* p = file; *p; ++p) if (*p == ' ') *p = '_';
                writeWav(file, w, WavFormat::Float32);
                w.channels = {q};
                std::snprintf(file, sizeof(file), "%s/%s_w%da%dr%d.wav", wavDir.c_str(), c.name.c_str(), cfg.weightBits, cfg.actBits, cfg.resBits ? cfg.resBits : cfg.actBits);
                for (char* p = file; *p; ++p) if (*p == ' ') *p = '_';
                writeWav(file, w, WavFormat::Float32);
            }
        }
    }

    // The firmware integer engine (power-of-two scales, calibration signal built in)
    std::printf("\n== firmware int16 engine (NativeWaveNetInt16)\n");
    std::printf("  %-18s %8s | %9s | %9s %12s %10s | %8s %8s %8s | %s\n", "case", "ref dBFS", "f32 SNR", "int SNR", "worst 100ms", "@level", "f32 hiss",
                "int hiss", "int DC", "saturations");
    for (size_t ci = 0; ci < cases.size(); ++ci) {
        const Case& c = cases[ci];
        NativeWaveNetInt16<C> engine(spec, calibrateWaveNet<C>(spec, kRate));
        Signal q(c.in.size());
        for (size_t pos = 0; pos < c.in.size(); pos += 64) {
            engine.process(c.in.data() + pos, q.data() + pos, static_cast<uint32_t>(std::min<size_t>(64, c.in.size() - pos)));
        }
        if (!wavDir.empty() && c.name.rfind("pluck", 0) == 0) {
            WavData w;
            w.sampleRate = kRate;
            w.channels = {q};
            std::string file = wavDir + "/" + c.name + "_firmware.wav";
            for (char& ch : file) if (ch == ' ') ch = '_';
            writeWav(file, w, WavFormat::Float32);
        }
        const Quality qf = measure(refs[ci], f32s[ci], c.idleFrom);
        const Quality qi = measure(refs[ci], q, c.idleFrom);
        std::printf("  %-18s %8.1f | %7.1f dB | %7.1f dB %9.1f dB %7.1f dB | %5.0f dB %5.0f dB %5.0f dB | %llu\n", c.name.c_str(), db(rms(refs[ci], 0, c.idleFrom)),
                    qf.snr, qi.snr, qi.worstWindowSnr, qi.worstWindowLevelDb, qf.idleDb, qi.idleDb, qi.dcDb,
                    static_cast<unsigned long long>(engine.saturations()));
    }
    return 0;
}

// Runs the firmware engine on a NAMCore reference file (float32 input then output) and prints the worst difference
int checkGolden(const std::string& text, const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::vector<char> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const size_t n = raw.size() / 8;
    if (n == 0) {
        std::fprintf(stderr, "cannot read %s\n", path.c_str());
        return 1;
    }
    std::vector<float> in(n), ref(n), out(n);
    std::memcpy(in.data(), raw.data(), n * 4);
    std::memcpy(ref.data(), raw.data() + n * 4, n * 4);
    std::string err;
    auto engine = loadNeuralModel(text, &err);
    if (!engine) {
        std::fprintf(stderr, "engine: %s\n", err.c_str());
        return 1;
    }
    for (size_t pos = 0; pos < n; pos += 64) engine->process(in.data() + pos, out.data() + pos, static_cast<uint32_t>(std::min<size_t>(64, n - pos)));
    double worst = 0.0, peakRef = 0.0;
    for (size_t i = 0; i < n; ++i) {
        worst = std::max(worst, static_cast<double>(std::fabs(out[i] - ref[i])));
        peakRef = std::max(peakRef, static_cast<double>(std::fabs(ref[i])));
    }
    std::printf("golden %s: %zu samples, reference peak %.4f, max |engine - NAMCore| = %.3g\n", path.c_str(), n, peakRef, worst);
    return worst < 1e-4 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string modelPath = "tests/fixtures/guitar/nam_a2_lite.nam", diPath = "tests/fixtures/guitar/di_pluck.wav", wavDir, goldenPath;
    std::vector<QConfig> configs;
    std::vector<double> peaks = {0.03, 0.1, 0.3, 1.0};
    double headroom = 1.1;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--model") modelPath = next();
        else if (a == "--di") diPath = next();
        else if (a == "--wav-dir") wavDir = next();
        else if (a == "--golden") goldenPath = next();
        else if (a == "--headroom") headroom = std::atof(next().c_str());
        else if (a == "--peaks") {
            peaks.clear();
            std::stringstream ss(next());
            for (std::string t; std::getline(ss, t, ',');) peaks.push_back(std::atof(t.c_str()));
        } else if (a == "--config") {
            const std::string v = next();
            QConfig c;
            if (std::sscanf(v.c_str(), "%d:%d:%d", &c.weightBits, &c.actBits, &c.resBits) < 2) {
                std::fprintf(stderr, "--config expects weightBits:actBits[:residualBits], e.g. 16:16:24\n");
                return 2;
            }
            configs.push_back(c);
        } else {
            std::fprintf(stderr, "usage: quant-study [--model m.nam] [--di di.wav] [--config w:a ...] [--peaks a,b,c] [--headroom h] [--wav-dir dir]\n");
            return 2;
        }
    }
    if (configs.empty()) configs = {{16, 16}, {16, 12}, {12, 12}, {8, 8}};
    for (auto& c : configs) c.headroom = headroom;

    std::string text, err;
    if (!readText(modelPath, text)) {
        std::fprintf(stderr, "cannot read %s\n", modelPath.c_str());
        return 1;
    }
    WaveNetSpec spec;
    NeuralModelInfo info;
    if (!parseNamModel(text, spec, info, &err)) {
        std::fprintf(stderr, "%s: %s\n", modelPath.c_str(), err.c_str());
        return 1;
    }
    if (!goldenPath.empty()) return checkGolden(text, goldenPath);
    Args args{modelPath, diPath, wavDir, text, configs, peaks};
    if (spec.channels == 3) return runStudy<3>(args, info);
    if (spec.channels == 8) return runStudy<8>(args, info);
    std::fprintf(stderr, "unsupported channel count %u\n", spec.channels);
    return 1;
}
