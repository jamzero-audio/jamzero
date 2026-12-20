// Tube stage of the FIR amp for the ESP32-P4's FPU: the same arithmetic as firamp::runStage, within rounding. The FPU starts
// one operation per cycle and a result is ready 3 cycles later for a product, 4 for a sum, a minimum or a maximum, 2 for a
// load (measured on the chip): so everything goes four values at a time, without a branch, and the whole of it stays in the
// 32 registers. GCC does not keep that order by itself.
#include "fir_amp_stage_p4.hpp"

#include <cstddef>

#include "fir_amp_stage.hpp"

namespace jamzero::esp {
namespace {

using namespace guitar::firamp;

// What the assembly reads, in this order
struct Block {
    float topUp, floor, kneeUp, kneeDown, bendUp, bendDown, undoStep, four;
    float t[4];
    struct {
        float a, b, c;  // drive x input = a + b t + c t^2 over the 16 values of a sample
        float undo;
    } sample[kSamples];
};
static_assert(offsetof(Block, t) == 32 && offsetof(Block, sample) == 48);
static_assert(offsetof(Decimator, fromValue) == 64 && offsetof(Decimator, output) == 320);

#define LOAD4(r0, r1, r2, r3, at, o0, o1, o2, o3) \
    "flw " r0 "," #o0 "(" at ")\nflw " r1 "," #o1 "(" at ")\nflw " r2 "," #o2 "(" at ")\nflw " r3 "," #o3 "(" at ")\n"
// Adds value `x` times its row of the decimator (at offset o) to the four states
#define SUM(x, o0, o1, o2, o3)                              \
    LOAD4("fs5", "fs6", "fs7", "fs8", "%[k]", o0, o1, o2, o3) \
    "fmadd.s ft4,fs5," x ",ft4\nfmadd.s ft5,fs6," x ",ft5\nfmadd.s ft6,fs7," x ",ft6\nfmadd.s ft7,fs8," x ",ft7\n"

// Registers: fa0-fa5 the curve, fa6 zero, fa7 four, ft0-ft3 t, ft4-ft7 the states, ft8 undo step, ft9-ft11 a b c, fs0 undo,
// fs1-fs4 the values, fs5-fs8 work
void runStageP4(const Curve& curve, const Decimator& filter, std::array<float, 4>& state, Ramp drive, Ramp undo, const float* input,
                float& before, float* y) {
    Block block{curve.topUp, -curve.topDown, curve.kneeUp, -curve.kneeDown, curve.bendUp, curve.bendDown, undo.step, 4.0f, {1.0f, 2.0f, 3.0f, 4.0f}, {}};
    float from = before;
    for (int i = 0; i < kSamples; ++i) {
        const float step = (input[i] - from) * (1.0f / kMostOver);
        block.sample[i].a = drive.at * from;
        block.sample[i].b = drive.at * step + drive.step * from;
        block.sample[i].c = drive.step * step;
        block.sample[i].undo = undo.at;
        drive.at += drive.step * kMostOver;
        undo.at += undo.step * kMostOver;
        from = input[i];
    }
    before = from;

    const float* sample = &block.sample[0].a;
    const float* const end = sample + 4 * kSamples;
    const float* k;
    float* z = state.data();
    asm volatile(
        LOAD4("fa0", "fa1", "fa2", "fa3", "%[p]", 0, 4, 8, 12)
        LOAD4("fa4", "fa5", "ft8", "fa7", "%[p]", 16, 20, 24, 28)
        LOAD4("ft4", "ft5", "ft6", "ft7", "%[z]", 0, 4, 8, 12)
        "fmv.w.x fa6,zero\n"
        "1:\n"
        // The states 16 values later
        LOAD4("fs5", "fs6", "fs7", "fs8", "%[f]", 0, 16, 32, 48)
        "fmul.s fs1,fs5,ft4\nfmul.s fs2,fs6,ft4\nfmul.s fs3,fs7,ft4\nfmul.s fs4,fs8,ft4\n"
        LOAD4("fs5", "fs6", "fs7", "fs8", "%[f]", 4, 20, 36, 52)
        "fmadd.s fs1,fs5,ft5,fs1\nfmadd.s fs2,fs6,ft5,fs2\nfmadd.s fs3,fs7,ft5,fs3\nfmadd.s fs4,fs8,ft5,fs4\n"
        LOAD4("fs5", "fs6", "fs7", "fs8", "%[f]", 8, 24, 40, 56)
        "fmadd.s fs1,fs5,ft6,fs1\nfmadd.s fs2,fs6,ft6,fs2\nfmadd.s fs3,fs7,ft6,fs3\nfmadd.s fs4,fs8,ft6,fs4\n"
        LOAD4("fs5", "fs6", "fs7", "fs8", "%[f]", 12, 28, 44, 60)
        "fmadd.s ft4,fs5,ft7,fs1\nfmadd.s ft5,fs6,ft7,fs2\nfmadd.s ft6,fs7,ft7,fs3\nfmadd.s ft7,fs8,ft7,fs4\n"
        LOAD4("ft0", "ft1", "ft2", "ft3", "%[p]", 32, 36, 40, 44)
        LOAD4("ft9", "ft10", "ft11", "fs0", "%[s]", 0, 4, 8, 12)
        "addi %[k],%[f],64\n"
        ".rept 4\n"
        "fmadd.s fs1,ft11,ft0,ft10\nfmadd.s fs2,ft11,ft1,ft10\nfmadd.s fs3,ft11,ft2,ft10\nfmadd.s fs4,ft11,ft3,ft10\n"
        "fmadd.s fs1,fs1,ft0,ft9\nfmadd.s fs2,fs2,ft1,ft9\nfmadd.s fs3,fs3,ft2,ft9\nfmadd.s fs4,fs4,ft3,ft9\n"
        "fmin.s fs1,fs1,fa0\nfmin.s fs2,fs2,fa0\nfmin.s fs3,fs3,fa0\nfmin.s fs4,fs4,fa0\n"
        "fmax.s fs1,fs1,fa1\nfmax.s fs2,fs2,fa1\nfmax.s fs3,fs3,fa1\nfmax.s fs4,fs4,fa1\n"
        // Past the upper knee
        "fsub.s fs5,fs1,fa2\nfsub.s fs6,fs2,fa2\nfsub.s fs7,fs3,fa2\nfsub.s fs8,fs4,fa2\n"
        "fmax.s fs5,fs5,fa6\nfmax.s fs6,fs6,fa6\nfmax.s fs7,fs7,fa6\nfmax.s fs8,fs8,fa6\n"
        "fmul.s fs5,fs5,fs5\nfmul.s fs6,fs6,fs6\nfmul.s fs7,fs7,fs7\nfmul.s fs8,fs8,fs8\n"
        "fnmsub.s fs1,fs5,fa4,fs1\nfnmsub.s fs2,fs6,fa4,fs2\nfnmsub.s fs3,fs7,fa4,fs3\nfnmsub.s fs4,fs8,fa4,fs4\n"
        // Past the lower one (a value bent above is still positive: it is left alone here)
        "fsub.s fs5,fa3,fs1\nfsub.s fs6,fa3,fs2\nfsub.s fs7,fa3,fs3\nfsub.s fs8,fa3,fs4\n"
        "fmax.s fs5,fs5,fa6\nfmax.s fs6,fs6,fa6\nfmax.s fs7,fs7,fa6\nfmax.s fs8,fs8,fa6\n"
        "fmul.s fs5,fs5,fs5\nfmul.s fs6,fs6,fs6\nfmul.s fs7,fs7,fs7\nfmul.s fs8,fs8,fs8\n"
        "fmadd.s fs1,fs5,fa5,fs1\nfmadd.s fs2,fs6,fa5,fs2\nfmadd.s fs3,fs7,fa5,fs3\nfmadd.s fs4,fs8,fa5,fs4\n"
        // Times the inverse drive, then into the low-passes
        "fmadd.s fs5,ft8,ft0,fs0\nfmadd.s fs6,ft8,ft1,fs0\nfmadd.s fs7,ft8,ft2,fs0\nfmadd.s fs8,ft8,ft3,fs0\n"
        "fadd.s ft0,ft0,fa7\nfadd.s ft1,ft1,fa7\nfadd.s ft2,ft2,fa7\nfadd.s ft3,ft3,fa7\n"
        "fmul.s fs1,fs1,fs5\nfmul.s fs2,fs2,fs6\nfmul.s fs3,fs3,fs7\nfmul.s fs4,fs4,fs8\n"
        SUM("fs1", 0, 4, 8, 12)
        SUM("fs2", 16, 20, 24, 28)
        SUM("fs3", 32, 36, 40, 44)
        SUM("fs4", 48, 52, 56, 60)
        "addi %[k],%[k],64\n"
        ".endr\n"
        // The output that goes with the states and the last value
        "flw fs5,320(%[f])\nflw fs6,324(%[f])\nflw fs7,328(%[f])\n"
        "fmul.s fs5,fs5,ft5\n"
        "addi %[s],%[s],16\n"
        "fmadd.s fs5,fs6,ft7,fs5\n"
        "addi %[y],%[y],4\n"
        "fmadd.s fs5,fs7,fs4,fs5\n"
        "fsw fs5,-4(%[y])\n"
        "bne %[s],%[e],1b\n"
        "fsw ft4,0(%[z])\nfsw ft5,4(%[z])\nfsw ft6,8(%[z])\nfsw ft7,12(%[z])\n"
        : [s] "+&r"(sample), [y] "+&r"(y), [k] "=&r"(k)
        : [p] "r"(&block), [z] "r"(z), [f] "r"(&filter), [e] "r"(end)
        : "memory", "ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7", "ft8", "ft9", "ft10", "ft11", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5",
          "fa6", "fa7", "fs0", "fs1", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7", "fs8");
}

}  // namespace

void registerFirAmpStageP4() { setStageKernel(&runStageP4); }

}  // namespace jamzero::esp
