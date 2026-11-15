#include "resample_pie.hpp"

#include "audionode/player/resampler.hpp"

namespace audionode::esp {
namespace {

static_assert(player::kResampleTaps == 32, "the kernel is unrolled for 32 taps");

// 32-tap dot product: x is read through the alignment unit (any 2-byte alignment), taps are 16-byte aligned, the sum goes through the 40-bit XACC.
// PIE address operands only accept a0-a5, s1, s8-s11 and t3-t6, so the registers are pinned.
int32_t resampleDotPie(const int16_t* x, const int16_t* taps) {
    register const int16_t* xp asm("a0") = x;
    register const int16_t* tp asm("a1") = taps;
    register int32_t sum asm("a2");
    asm volatile(
        "esp.ld.128.usar.ip q0, %[x], 16\n"  // aligned block 0, the low address bits go to SAR_BYTE
        "esp.vld.128.ip q1, %[x], 16\n"
        "esp.vld.128.ip q2, %[x], 16\n"
        "esp.vld.128.ip q3, %[x], 16\n"
        "esp.vld.128.ip q4, %[x], 0\n"
        "esp.src.q q0, q0, q1\n"  // funnel shift by SAR_BYTE: the 32 samples of the window as four aligned vectors
        "esp.src.q q1, q1, q2\n"
        "esp.src.q q2, q2, q3\n"
        "esp.src.q q3, q3, q4\n"
        "esp.vld.128.ip q4, %[t], 16\n"
        "esp.vld.128.ip q5, %[t], 16\n"
        "esp.vld.128.ip q6, %[t], 16\n"
        "esp.vld.128.ip q7, %[t], 0\n"
        "esp.zero.xacc\n"
        "esp.vmulas.s16.xacc q0, q4\n"
        "esp.vmulas.s16.xacc q1, q5\n"
        "esp.vmulas.s16.xacc q2, q6\n"
        "esp.vmulas.s16.xacc q3, q7\n"
        "esp.movx.r.xacc.l %[sum]\n"
        : [x] "+r"(xp), [t] "+r"(tp), [sum] "=r"(sum)
        :
        : "memory");
    return sum;
}

}  // namespace

void registerResamplePie() { player::setResampleKernel(&resampleDotPie); }

}  // namespace audionode::esp
