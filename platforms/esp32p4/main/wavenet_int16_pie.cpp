// WaveNet int16 layer kernels on the ESP32-P4 PIE vector unit; bit-exact with waveNetInt16LayerPortable
#include "wavenet_int16_pie.hpp"

#include "wavenet_int16_kernel.hpp"

namespace audionode::guitar {
namespace {

// One sample of one layer. PIE address operands only accept a0-a5, s1, s8-s11 and t3-t6, so the registers are pinned.
// Steps: taps (broadcast input x weight vector into the QACC), mixin and offset, truncating shift, leaky ReLU, head sum,
// 1x1 convolution, residual update. Constant vectors are read in memory order through `vp`.
#define PIE_TAPS                                                                     \
    "esp.zero.qacc\n"                                                                \
    "esp.vld.128.ip q0, %[w], 16\n"                                                  \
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
    "addi %[n], %[n], -1\n"                                                          \
    "bnez %[n], 1b\n"                                                                \
    /* mixin and the accumulator offset */                                           \
    "esp.vldbc.16.ip q1, %[cd], 0\n"                                                 \
    "esp.vld.128.ip q0, %[vp], 16\n"                                                 \
    "esp.vmulas.s16.qacc q0, q1\n"                                                   \
    "esp.vld.128.ip q0, %[vp], 16\n"                                                 \
    "esp.vld.128.ip q1, %[vp], 16\n"                                                 \
    "esp.vmulas.s16.qacc q0, q1\n"                                                   \
    "esp.srcmb.s16.qacc q2, %[shc], 0\n"                                             \
    /* leaky ReLU: max(z, 0) + (min(z, 0) * slope) >> 15 */                          \
    "esp.zero.q q5\n"                                                                \
    "esp.vmax.s16 q3, q2, q5\n"                                                      \
    "esp.vmin.s16 q4, q2, q5\n"                                                      \
    "li %[ph], 15\n"                                                                 \
    "esp.movx.w.sar %[ph]\n"                                                         \
    "esp.vld.128.ip q6, %[vp], 16\n"                                                 \
    "esp.vmul.s16 q4, q4, q6\n"                                                      \
    "esp.vadd.s16 q3, q3, q4\n"                                                      \
    /* head sum */                                                                   \
    "esp.movx.w.sar %[sarh]\n"                                                       \
    "esp.vld.128.ip q6, %[vp], 16\n"                                                 \
    "esp.vmul.s16 q6, q3, q6\n"                                                      \
    "esp.vld.128.ip q7, %[hd], 0\n"                                                  \
    "esp.vadd.s16 q7, q7, q6\n"                                                      \
    "esp.vst.128.ip q7, %[hd], 0\n"

#define PIE_TAIL                                                                     \
    /* 1x1 convolution of the activation, then the residual update */                \
    "esp.vst.128.ip q3, %[scr], 0\n"                                                 \
    "esp.zero.qacc\n"                                                                \
    ".rept %[c]\n"                                                                   \
    "esp.vld.128.ip q0, %[vp], 16\n"                                                 \
    "esp.vldbc.16.ip q1, %[scr], 2\n"                                                \
    "esp.vmulas.s16.qacc q0, q1\n"                                                   \
    ".endr\n"                                                                        \
    "esp.vld.128.ip q0, %[vp], 16\n"                                                 \
    "esp.vld.128.ip q1, %[vp], 16\n"                                                 \
    "esp.vmulas.s16.qacc q0, q1\n"                                                   \
    "esp.srcmb.s16.qacc q2, %[shw], 0\n"                                             \
    "esp.movx.w.sar %[sarr]\n"                                                       \
    "esp.vld.128.ip q6, %[vp], 16\n"                                                 \
    "esp.vld.128.ip q5, %[x], 0\n"                                                   \
    "esp.vmul.s16 q5, q5, q6\n"                                                      \
    "esp.vadd.s16 q5, q5, q2\n"                                                      \
    "esp.vst.128.ip q5, %[x], 0\n"

template <int C, bool Last>
void pieLayer(const WaveNetInt16Layer& L, uint64_t*) {
    alignas(16) int16_t scratch[8];
    const int16_t* const* tabBase = L.windows;
    for (uint32_t f = 0; f < L.samples; ++f) {
        register const int16_t* w asm("a0") = L.conv;
        register const int16_t* const* tab asm("a1") = tabBase;
        register int n asm("a2") = L.taps;
        register const char* ph asm("a3");
        register int fo asm("a4") = static_cast<int>(f) * 16;
        register const int16_t* vp asm("a5") = L.vectors;
        register const int16_t* cd asm("t3") = L.cond + f;
        register int16_t* x asm("t4") = L.act + static_cast<size_t>(f) * 8;
        register int16_t* hd asm("t5") = L.head + static_cast<size_t>(f) * 8;
        register int16_t* scr asm("t6") = scratch;
        register int shc asm("s8") = L.shConv;
        register int shw asm("s9") = L.shW1;
        register int sarh asm("s10") = L.headSar;
        register int sarr asm("s11") = L.resSar;
        if constexpr (Last) {
            asm volatile(PIE_TAPS
                         : [w] "+r"(w), [tab] "+r"(tab), [n] "+r"(n), [ph] "=&r"(ph), [vp] "+r"(vp)
                         : [fo] "r"(fo), [cd] "r"(cd), [hd] "r"(hd), [shc] "r"(shc), [sarh] "r"(sarh), [half] "i"(waveNetConvStride(C) / 2)
                         : "memory");
        } else {
            asm volatile(PIE_TAPS PIE_TAIL
                         : [w] "+r"(w), [tab] "+r"(tab), [n] "+r"(n), [ph] "=&r"(ph), [vp] "+r"(vp), [scr] "+r"(scr)
                         : [fo] "r"(fo), [cd] "r"(cd), [x] "r"(x), [hd] "r"(hd), [shc] "r"(shc), [shw] "r"(shw), [sarh] "r"(sarh),
                           [sarr] "r"(sarr), [half] "i"(waveNetConvStride(C) / 2), [c] "i"(C)
                         : "memory");
        }
    }
}

}  // namespace

void registerWaveNetInt16Pie() {
    registerWaveNetInt16Kernel(3, [](const WaveNetInt16Layer& L, uint64_t* s) { L.last ? pieLayer<3, true>(L, s) : pieLayer<3, false>(L, s); });
    registerWaveNetInt16Kernel(8, [](const WaveNetInt16Layer& L, uint64_t* s) { L.last ? pieLayer<8, true>(L, s) : pieLayer<8, false>(L, s); });
}

}  // namespace audionode::guitar
