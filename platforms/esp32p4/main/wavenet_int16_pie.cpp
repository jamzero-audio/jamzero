// WaveNet int16 layer kernels on the ESP32-P4 PIE vector unit; bit-exact with waveNetInt16LayerPortable
#include "wavenet_int16_pie.hpp"

#include "wavenet_int16_kernel.hpp"

#include <cstddef>

namespace jamzero::guitar {
namespace {

static_assert(sizeof(void*) == 4, "the kernel parameter block assumes 32-bit pointers");

// Parameter block read by the assembly (16-byte aligned: the first 16 bytes hold the activation of the current sample)
struct alignas(16) Block {
    int16_t activation[8];
    const int16_t* conv;                // +16
    const int16_t* const* tapsBegin;    // +20
    const int16_t* vectors;             // +24
    const int16_t* const* tapsEnd;      // +28
    int shConv;                         // +32
    int shW1;                           // +36
    uint32_t endOffset;                 // +40  samples * 16 bytes
    int sarHead;                        // +44
    int sarRes;                         // +48
    alignas(16) int16_t limit[8];       // +64  0x7fff in every lane
};
static_assert(offsetof(Block, limit) == 64, "the assembly reads the limit vector at +64");

// One layer in a single assembly block, looping over the samples. PIE address operands only accept a0-a5, s1, s8-s11 and
// t3-t6, so the registers are pinned. Per sample: taps (broadcast input x weight vector into the QACC), mixin and offset,
// truncating shift, leaky ReLU, head sum, 1x1 convolution, residual update. The constant vectors are read in memory order
// through `vp`; q5 stays zero.
#define PIE_PROLOGUE                                                                 \
    "esp.zero.q q5\n"                                                                \
    "li %[fo], 0\n"                                                                  \
    "10:\n"                                                                          \
    "lw %[w], 16(%[scr])\n"                                                          \
    "lw %[tab], 20(%[scr])\n"                                                        \
    "lw %[vp], 24(%[scr])\n"                                                         \
    "lw %[end], 28(%[scr])\n"                                                        \
    "esp.zero.qacc\n"                                                                \
    "esp.vld.128.ip q0, %[w], 16\n"

// Taps with an even channel count: one register pair is enough because every tap uses an even number of weight vectors
#define PIE_TAPS_EVEN                                                                \
    "1:\n"                                                                           \
    "lw %[ph], 0(%[tab])\n"                                                          \
    "addi %[tab], %[tab], 4\n"                                                       \
    "add %[ph], %[ph], %[fo]\n"                                                      \
    ".rept %[half]\n"                                                                \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q2, %[w], 16, q0, q1\n"                               \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q0, %[w], 16, q2, q1\n"                               \
    ".endr\n"                                                                        \
    "bne %[tab], %[end], 1b\n"

// Taps with an odd channel count: the register holding the prefetched weights alternates from one tap to the next
#define PIE_TAP_A(n)                                                                 \
    "lw %[ph], 0(%[tab])\n"                                                          \
    "addi %[tab], %[tab], 4\n"                                                       \
    "add %[ph], %[ph], %[fo]\n"                                                      \
    ".rept %[half]\n"                                                                \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q2, %[w], 16, q0, q1\n"                               \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q0, %[w], 16, q2, q1\n"                               \
    ".endr\n"                                                                        \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q2, %[w], 16, q0, q1\n"
#define PIE_TAP_B                                                                    \
    "lw %[ph], 0(%[tab])\n"                                                          \
    "addi %[tab], %[tab], 4\n"                                                       \
    "add %[ph], %[ph], %[fo]\n"                                                      \
    ".rept %[half]\n"                                                                \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q0, %[w], 16, q2, q1\n"                               \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q2, %[w], 16, q0, q1\n"                               \
    ".endr\n"                                                                        \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q0, %[w], 16, q2, q1\n"
#define PIE_TAPS_ODD                                                                 \
    "1:\n" PIE_TAP_A(0)                                                              \
    "beq %[tab], %[end], 2f\n" PIE_TAP_B                                             \
    "bne %[tab], %[end], 1b\n"                                                       \
    "2:\n"

// Three channels: the three broadcasts of a tap are loaded before its three multiplies, so no multiply waits on its load
#define PIE_TAP3(W0, W1)                                                             \
    "lw %[ph], 0(%[tab])\n"                                                          \
    "addi %[tab], %[tab], 4\n"                                                       \
    "add %[ph], %[ph], %[fo]\n"                                                      \
    "esp.vldbc.16.ip q1, %[ph], 2\n"                                                 \
    "esp.vldbc.16.ip q6, %[ph], 2\n"                                                 \
    "esp.vldbc.16.ip q7, %[ph], 2\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip " W1 ", %[w], 16, " W0 ", q1\n"                       \
    "esp.vmulas.s16.qacc.ld.ip " W0 ", %[w], 16, " W1 ", q6\n"                       \
    "esp.vmulas.s16.qacc.ld.ip " W1 ", %[w], 16, " W0 ", q7\n"
#define PIE_TAPS_3                                                                   \
    "1:\n" PIE_TAP3("q0", "q2")                                                      \
    "beq %[tab], %[end], 2f\n" PIE_TAP3("q2", "q0")                                  \
    "bne %[tab], %[end], 1b\n"                                                       \
    "2:\n"

// Saturating int16 extraction after `srcmb Y` (y = low 16 bits of v = QACC >> sh). On silicon srcmb wraps instead of saturating
// (the emulator saturates), and it shifts the QACC in place, so two more srcmb give u = (v >> 15) mod 2^16 and p = v >> 31 (exact:
// the QACC is 40 bits). v fits in int16 when u == p == (y < 0 ? -1 : 0); otherwise the result is 0x7fff ^ (p < 0). U, P, M, K are
// scratch registers; q5 is zero. Correct whether srcmb saturates or wraps.
#define PIE_SAT16(Y, U, P, M, K)                                                     \
    "li %[ph], 15\n"                                                                 \
    "esp.srcmb.s16.qacc " U ", %[ph], 0\n"                                           \
    "li %[ph], 16\n"                                                                 \
    "esp.srcmb.s16.qacc " P ", %[ph], 0\n"                                           \
    "esp.vcmp.eq.s16 " M ", " U ", " P "\n"                                          \
    "esp.vcmp.lt.s16 " K ", " Y ", q5\n"                                             \
    "esp.vcmp.eq.s16 " K ", " U ", " K "\n"                                          \
    "esp.andq " M ", " M ", " K "\n"                                                 \
    "esp.vcmp.lt.s16 " P ", " P ", q5\n"                                             \
    "addi %[ph], %[scr], 64\n"                                                       \
    "esp.vld.128.ip " K ", %[ph], 0\n"                                               \
    "esp.xorq " P ", " P ", " K "\n"                                                 \
    "esp.xorq " Y ", " Y ", " P "\n"                                                 \
    "esp.andq " Y ", " Y ", " M "\n"                                                 \
    "esp.xorq " Y ", " Y ", " P "\n"

// Mixin, accumulator offset, shift, leaky ReLU and head sum; leaves the activation in q3
#define PIE_ACTIVATION(SAR_SLOPE, SAR_HEAD)                                                     \
    "esp.vldbc.16.ip q1, %[cd], 0\n"                                                 \
    "esp.vld.128.ip q3, %[vp], 16\n"                                                 \
    "esp.vmulas.s16.qacc.ld.ip q4, %[vp], 16, q3, q1\n"                              \
    "esp.vld.128.ip q3, %[vp], 16\n"                                                 \
    "esp.vmulas.s16.qacc q4, q3\n"                                                   \
    "lw %[ph], 32(%[scr])\n"                                                         \
    "esp.srcmb.s16.qacc q2, %[ph], 0\n"                                              \
    PIE_SAT16("q2", "q3", "q4", "q6", "q7")                                          \
    "esp.vmax.s16 q3, q2, q5\n"                                                      \
    "esp.vmin.s16 q4, q2, q5\n"                                                      \
    SAR_SLOPE                                                                        \
    "esp.vld.128.ip q6, %[vp], 16\n"                                                 \
    "esp.vmul.s16 q4, q4, q6\n"                                                      \
    "esp.vadd.s16 q3, q3, q4\n"                                                      \
    SAR_HEAD                                                                         \
    "esp.vld.128.ip q6, %[vp], 16\n"                                                 \
    "esp.vmul.s16 q6, q3, q6\n"                                                      \
    "esp.vld.128.ip q7, %[hd], 0\n"                                                  \
    "esp.vadd.s16 q7, q7, q6\n"                                                      \
    "esp.vst.128.ip q7, %[hd], 0\n"

// 1x1 convolution of the activation (weights prefetched while multiplying), then the residual update
#define PIE_ONE_BY_ONE_EVEN                                                          \
    "esp.vst.128.ip q3, %[scr], 0\n"                                                 \
    "esp.zero.qacc\n"                                                                \
    "esp.vld.128.ip q0, %[vp], 16\n"                                                 \
    ".rept %[half]\n"                                                                \
    "esp.vldbc.16.ip q1, %[scr], 2\n"                                                \
    "esp.vmulas.s16.qacc.ld.ip q2, %[vp], 16, q0, q1\n"                              \
    "esp.vldbc.16.ip q1, %[scr], 2\n"                                                \
    "esp.vmulas.s16.qacc.ld.ip q0, %[vp], 16, q2, q1\n"                              \
    ".endr\n"                                                                        \
    "addi %[scr], %[scr], %[back]\n"                                                 \
    "esp.vld.128.ip q3, %[vp], 16\n"                                                 \
    "esp.vmulas.s16.qacc q0, q3\n"
#define PIE_ONE_BY_ONE_ODD                                                           \
    "esp.vst.128.ip q3, %[scr], 0\n"                                                 \
    "esp.zero.qacc\n"                                                                \
    "esp.vld.128.ip q0, %[vp], 16\n"                                                 \
    ".rept %[half]\n"                                                                \
    "esp.vldbc.16.ip q1, %[scr], 2\n"                                                \
    "esp.vmulas.s16.qacc.ld.ip q2, %[vp], 16, q0, q1\n"                              \
    "esp.vldbc.16.ip q1, %[scr], 2\n"                                                \
    "esp.vmulas.s16.qacc.ld.ip q0, %[vp], 16, q2, q1\n"                              \
    ".endr\n"                                                                        \
    "esp.vldbc.16.ip q1, %[scr], 2\n"                                                \
    "esp.vmulas.s16.qacc.ld.ip q2, %[vp], 16, q0, q1\n"                              \
    "addi %[scr], %[scr], %[back]\n"                                                 \
    "esp.vld.128.ip q3, %[vp], 16\n"                                                 \
    "esp.vmulas.s16.qacc q2, q3\n"
#define PIE_RESIDUAL(SAR_RES)                                                        \
    "lw %[ph], 36(%[scr])\n"                                                         \
    "esp.srcmb.s16.qacc q4, %[ph], 0\n"                                              \
    PIE_SAT16("q4", "q0", "q1", "q2", "q3")                                          \
    SAR_RES                                                                          \
    "esp.vld.128.ip q6, %[vp], 16\n"                                                 \
    "esp.vld.128.ip q7, %[x], 0\n"                                                   \
    "esp.vmul.s16 q7, q7, q6\n"                                                      \
    "esp.vadd.s16 q7, q7, q4\n"                                                      \
    "esp.vst.128.ip q7, %[x], 0\n"

#define PIE_EPILOGUE                                                                 \
    "addi %[cd], %[cd], 2\n"                                                         \
    "addi %[x], %[x], 16\n"                                                          \
    "addi %[hd], %[hd], 16\n"                                                        \
    "addi %[fo], %[fo], 16\n"                                                        \
    "lw %[ph], 40(%[scr])\n"                                                         \
    "bne %[fo], %[ph], 10b\n"

#define PIE_SET_SAR_14 "li %[ph], 14\nesp.movx.w.sar %[ph]\n"
#define PIE_SET_SAR_HEAD "lw %[ph], 44(%[scr])\nesp.movx.w.sar %[ph]\n"
#define PIE_SET_SAR_RES "lw %[ph], 48(%[scr])\nesp.movx.w.sar %[ph]\n"

#define PIE_OPERANDS                                                                                                              \
    : [w] "=&r"(w), [tab] "=&r"(tab), [ph] "=&r"(ph), [end] "=&r"(end), [fo] "=&r"(fo), [vp] "=&r"(vp), [cd] "+r"(cd), [x] "+r"(x), \
      [hd] "+r"(hd), [scr] "+r"(scr)

template <int C, bool Last>
void pieLayer(const WaveNetInt16Layer& L, uint64_t*) {
    if (L.samples == 0) return;
    Block block;
    block.conv = L.conv;
    block.tapsBegin = L.windows;
    block.vectors = L.vectors;
    block.tapsEnd = L.windows + L.taps;
    block.shConv = L.shConv;
    block.shW1 = L.shW1;
    block.endOffset = L.samples * 16u;
    block.sarHead = L.headSar;
    block.sarRes = L.resSar;
    for (int16_t& v : block.limit) v = 0x7fff;
    // The same shift (14) serves the leaky ReLU, the head term and the residual in almost every layer
    const bool uniform = L.headSar == 14 && (Last || L.resSar == 14);

    register const int16_t* w asm("a0");
    register const int16_t* const* tab asm("a1");
    register const char* ph asm("a2");
    register const int16_t* const* end asm("a3");
    register uint32_t fo asm("a4");
    register const int16_t* vp asm("a5");
    register const int16_t* cd asm("t3") = L.cond;
    register int16_t* x asm("t4") = L.act;
    register int16_t* hd asm("t5") = L.head;
    register Block* scr asm("t6") = &block;
    constexpr int half = C / 2;
    (void)block.activation;

#define PIE_INPUTS : [half] "i"(half), [back] "i"(-2 * C) : "memory"
#define PIE_TAPS_FOR_C (C % 2 == 0 ? 0 : 1)
    if constexpr (C % 2 == 0) {
        if constexpr (Last) {
            if (uniform) asm volatile(PIE_SET_SAR_14 PIE_PROLOGUE PIE_TAPS_EVEN PIE_ACTIVATION("", "") PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
            else asm volatile(PIE_PROLOGUE PIE_TAPS_EVEN PIE_ACTIVATION(PIE_SET_SAR_14, PIE_SET_SAR_HEAD) PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
        } else {
            if (uniform) asm volatile(PIE_SET_SAR_14 PIE_PROLOGUE PIE_TAPS_EVEN PIE_ACTIVATION("", "") PIE_ONE_BY_ONE_EVEN PIE_RESIDUAL("") PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
            else asm volatile(PIE_PROLOGUE PIE_TAPS_EVEN PIE_ACTIVATION(PIE_SET_SAR_14, PIE_SET_SAR_HEAD) PIE_ONE_BY_ONE_EVEN PIE_RESIDUAL(PIE_SET_SAR_RES) PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
        }
    } else if constexpr (C == 3) {
        if constexpr (Last) {
            if (uniform) asm volatile(PIE_SET_SAR_14 PIE_PROLOGUE PIE_TAPS_3 PIE_ACTIVATION("", "") PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
            else asm volatile(PIE_PROLOGUE PIE_TAPS_3 PIE_ACTIVATION(PIE_SET_SAR_14, PIE_SET_SAR_HEAD) PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
        } else {
            if (uniform) asm volatile(PIE_SET_SAR_14 PIE_PROLOGUE PIE_TAPS_3 PIE_ACTIVATION("", "") PIE_ONE_BY_ONE_ODD PIE_RESIDUAL("") PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
            else asm volatile(PIE_PROLOGUE PIE_TAPS_3 PIE_ACTIVATION(PIE_SET_SAR_14, PIE_SET_SAR_HEAD) PIE_ONE_BY_ONE_ODD PIE_RESIDUAL(PIE_SET_SAR_RES) PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
        }
    } else {
        if constexpr (Last) {
            if (uniform) asm volatile(PIE_SET_SAR_14 PIE_PROLOGUE PIE_TAPS_ODD PIE_ACTIVATION("", "") PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
            else asm volatile(PIE_PROLOGUE PIE_TAPS_ODD PIE_ACTIVATION(PIE_SET_SAR_14, PIE_SET_SAR_HEAD) PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
        } else {
            if (uniform) asm volatile(PIE_SET_SAR_14 PIE_PROLOGUE PIE_TAPS_ODD PIE_ACTIVATION("", "") PIE_ONE_BY_ONE_ODD PIE_RESIDUAL("") PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
            else asm volatile(PIE_PROLOGUE PIE_TAPS_ODD PIE_ACTIVATION(PIE_SET_SAR_14, PIE_SET_SAR_HEAD) PIE_ONE_BY_ONE_ODD PIE_RESIDUAL(PIE_SET_SAR_RES) PIE_EPILOGUE PIE_OPERANDS PIE_INPUTS);
        }
    }
}

// Head convolution: one 8-lane dot product per tap into the 40-bit XACC, tap windows read through a pointer table
void pieHead(const WaveNetInt16Head& H) {
    if (H.samples == 0) return;
    register const int16_t* const* tab asm("a1");
    register const int16_t* const* tabEnd asm("a3") = H.windows + H.taps;
    register const int16_t* w asm("a0");
    register const int16_t* ph asm("a2");
    register uint32_t fo asm("a4") = 0;
    register int64_t* out asm("a5") = H.sums;
    register uint32_t lo asm("t3");
    register uint32_t hi asm("t4");
    register const uint32_t end asm("t5") = H.samples * 16u;
    const int16_t* const* const begin = H.windows;
    const int16_t* const weights = H.weights;
    asm volatile(
        "10:\n"
        "mv %[tab], %[begin]\n"
        "mv %[w], %[weights]\n"
        "esp.zero.xacc\n"
        "1:\n"
        "lw %[ph], 0(%[tab])\n"
        "addi %[tab], %[tab], 4\n"
        "add %[ph], %[ph], %[fo]\n"
        "esp.vld.128.ip q0, %[ph], 0\n"
        "esp.vld.128.ip q1, %[w], 16\n"
        "esp.vmulas.s16.xacc q0, q1\n"
        "bne %[tab], %[tabEnd], 1b\n"
        "esp.movx.r.xacc.l %[lo]\n"
        "esp.movx.r.xacc.h %[hi]\n"
        "slli %[hi], %[hi], 24\n"
        "srai %[hi], %[hi], 24\n"
        "sw %[lo], 0(%[out])\n"
        "sw %[hi], 4(%[out])\n"
        "addi %[out], %[out], 8\n"
        "addi %[fo], %[fo], 16\n"
        "bne %[fo], %[end], 10b\n"
        : [tab] "=&r"(tab), [w] "=&r"(w), [ph] "=&r"(ph), [fo] "+r"(fo), [out] "+r"(out), [lo] "=&r"(lo), [hi] "=&r"(hi)
        : [begin] "r"(begin), [weights] "r"(weights), [tabEnd] "r"(tabEnd), [end] "r"(end)
        : "memory");
}

}  // namespace
}  // namespace jamzero::guitar

namespace jamzero::guitar {

void registerWaveNetInt16Pie() {
    registerWaveNetInt16Head(&pieHead);
    registerWaveNetInt16Kernel(3, [](const WaveNetInt16Layer& L, uint64_t* s) { L.last ? pieLayer<3, true>(L, s) : pieLayer<3, false>(L, s); });
    registerWaveNetInt16Kernel(8, [](const WaveNetInt16Layer& L, uint64_t* s) { L.last ? pieLayer<8, true>(L, s) : pieLayer<8, false>(L, s); });
}

}  // namespace jamzero::guitar
