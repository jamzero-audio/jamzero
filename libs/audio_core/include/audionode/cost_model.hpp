#pragma once

#include <cstdint>
#include <string>

namespace audionode {

// Analytical operation and memory estimate of one processor; counts operations, not cycles
struct CostEstimate {
    std::string name;
    double macsPerSample = 0.0;             // multiply-accumulate operations
    double transcendentalsPerSample = 0.0;  // libm exp/tanh evaluations
    double fastActivationsPerSample = 0.0;  // rational-approximation tanh/sigmoid evaluations
    double otherOpsPerSample = 0.0;         // additions, multiplications and moves outside MACs
    uint64_t stateBytes = 0;                // recurrent / delay-line state per instance
    uint64_t modelBytes = 0;                // weights or impulse-response spectra
    uint64_t scratchBytes = 0;              // working buffers
    uint32_t latencySamples = 0;            // worst-case algorithmic latency

    uint64_t totalBytes() const { return stateBytes + modelBytes + scratchBytes; }

    CostEstimate& operator+=(const CostEstimate& o) {
        macsPerSample += o.macsPerSample;
        transcendentalsPerSample += o.transcendentalsPerSample;
        fastActivationsPerSample += o.fastActivationsPerSample;
        otherOpsPerSample += o.otherOpsPerSample;
        stateBytes += o.stateBytes;
        modelBytes += o.modelBytes;
        scratchBytes += o.scratchBytes;
        latencySamples += o.latencySamples;
        return *this;
    }
};

// Documented assumptions turning operation counts into cycles; these are NOT measurements
struct CycleModel {
    double cyclesPerMac = 2.0;              // scalar single-precision FPU with loads and loop overhead
    double cyclesPerTranscendental = 120.0; // libm expf/tanhf class routine on an in-order RISC-V core
    double cyclesPerFastActivation = 50.0;  // 13-term rational tanh: ~11 MACs, one division and a clamp
    double cyclesPerOtherOp = 1.0;
    double cpuHz = 360e6;                   // core clock the budget is computed against
    double memoryStallFactor = 1.0;         // >1 inflates the estimate for cache/PSRAM effects

    double cyclesPerSample(const CostEstimate& c) const {
        return (c.macsPerSample * cyclesPerMac + c.transcendentalsPerSample * cyclesPerTranscendental +
                c.fastActivationsPerSample * cyclesPerFastActivation +
                c.otherOpsPerSample * cyclesPerOtherOp) *
               memoryStallFactor;
    }
    double cyclesPerBlock(const CostEstimate& c, uint32_t frames) const { return cyclesPerSample(c) * frames; }

    // Share of the real-time budget one block would use (1.0 = deadline)
    double budgetFraction(const CostEstimate& c, uint32_t frames, uint32_t sampleRate) const {
        const double budgetCycles = cpuHz * static_cast<double>(frames) / static_cast<double>(sampleRate);
        return budgetCycles > 0.0 ? cyclesPerBlock(c, frames) / budgetCycles : 0.0;
    }
};

}  // namespace audionode
