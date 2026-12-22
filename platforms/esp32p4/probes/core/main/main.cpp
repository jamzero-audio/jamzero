// What the emulator leaves out (it counts a cycle per instruction): the wait for a result, a jump, a read by memory. The figures tools/p4_cost.py uses.
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr uint32_t kLine = 128;  // the L2 line of the firmware (sdkconfig.defaults)
volatile uint32_t sink;

// Links one word per line in a scattered order, so no read can be guessed from the one before
void link(uint32_t* area, uint32_t lines) {
    const uint32_t step = kLine / 4;
    uint32_t at = 0;
    for (uint32_t i = 0; i < lines; ++i) {
        const uint32_t next = (at * 5 + 1) % lines;  // visits every line once when lines is a power of two
        area[at * step] = next * step;
        at = next;
    }
}

// Cycles per read, each one waiting for the one before
float chase(const uint32_t* area, uint32_t reads) {
    uint32_t at = 0;
    for (uint32_t i = 0; i < reads; ++i) at = area[at];
    const uint32_t start = esp_cpu_get_cycle_count();
    for (uint32_t i = 0; i < reads; ++i) at = area[at];
    const uint32_t cycles = esp_cpu_get_cycle_count() - start;
    sink = at;
    return static_cast<float>(cycles) / reads;
}

// Cycles per word read, then written, one after the other
void stream(uint32_t* area, uint32_t words, float& read, float& write) {
    uint32_t sum = 0, start = esp_cpu_get_cycle_count();
    for (uint32_t i = 0; i < words; ++i) sum += const_cast<volatile uint32_t*>(area)[i];
    read = static_cast<float>(esp_cpu_get_cycle_count() - start) / words;
    sink = sum;
    start = esp_cpu_get_cycle_count();
    for (uint32_t i = 0; i < words; ++i) const_cast<volatile uint32_t*>(area)[i] = i;
    write = static_cast<float>(esp_cpu_get_cycle_count() - start) / words;
}

void measure(const char* name, uint32_t caps, uint32_t largestKiB) {
    for (uint32_t kib = 16; kib <= largestKiB; kib *= 4) {
        auto* area = static_cast<uint32_t*>(heap_caps_aligned_alloc(kLine, kib * 1024, caps));
        if (area == nullptr) continue;
        float read = 0, write = 0;
        stream(area, kib * 256, read, write);
        link(area, kib * 1024 / kLine);
        printf("MEMORY %-8s %5u KiB: scattered read %6.1f cycles, in order read %5.2f write %5.2f cycles a word\n", name,
               static_cast<unsigned>(kib), chase(area, 16384), read, write);
        heap_caps_free(area);
    }
}

// Cycles per repetition of a few instructions, 32 in a row, interrupts off, without the cost of the loop around them
#define CORE(name, text)                                                                                                  \
    do {                                                                                                                  \
        uint32_t best = UINT32_MAX;                                                                                       \
        for (int run = 0; run < 5; ++run) {                                                                               \
            uint32_t count = 200, p = reinterpret_cast<uint32_t>(cell), a = 3, b = 0, c = 0;                              \
            float x = 1.0f, y = 1.0f, z = 0.0f, w = 0.0f, v = 3.0f, u = 0.7f;                                                          \
            portDISABLE_INTERRUPTS();                                                                                     \
            const uint32_t start = esp_cpu_get_cycle_count();                                                             \
            asm volatile("1:\n.rept 32\n" text "\n.endr\naddi %[n], %[n], -1\nbeqz %[n], 2f\nj 1b\n2:\n"                \
                         : [n] "+r"(count), [p] "+r"(p), [a] "+r"(a), [b] "+r"(b), [c] "+r"(c), [x] "+f"(x), [y] "+f"(y), \
                           [z] "+f"(z), [w] "+f"(w), [v] "+f"(v), [u] "+f"(u)                                                                \
                         : : "memory", "ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7");                                                                                 \
            const uint32_t cycles = esp_cpu_get_cycle_count() - start;                                                    \
            portENABLE_INTERRUPTS();                                                                                      \
            best = cycles < best ? cycles : best;                                                                         \
        }                                                                                                                 \
        printf("CORE %-34s %6.2f\n", name, static_cast<float>(best) / (200 * 32));                                        \
    } while (0)

void instructions() {
    alignas(16) static uint32_t cell[4];
    cell[0] = reinterpret_cast<uint32_t>(cell);  // points to itself: a chain of reads
    CORE("add alone", "add %[b], %[a], %[a]");
    CORE("add chain", "add %[b], %[b], %[a]");
    CORE("mul alone", "mul %[b], %[a], %[a]");
    CORE("mul chain", "mul %[b], %[b], %[a]");
    CORE("lw alone", "lw %[b], 0(%[p])");
    CORE("lw chain", "lw %[p], 0(%[p])");
    CORE("lw then add", "lw %[b], 0(%[p])\nadd %[c], %[b], %[a]");
    CORE("sw alone", "sw %[a], 4(%[p])");
    CORE("flw alone", "flw %[z], 0(%[p])");
    CORE("flw then fadd", "flw %[z], 0(%[p])\nfadd.s %[w], %[z], %[x]");
    CORE("flw, 2 adds, fadd", "flw %[z], 0(%[p])\nadd %[b], %[a], %[a]\nadd %[c], %[a], %[a]\nfadd.s %[w], %[z], %[x]");
    CORE("fsw alone", "fsw %[x], 4(%[p])");
    CORE("fadd then fsw", "fadd.s %[z], %[x], %[y]\nfsw %[z], 4(%[p])");
    CORE("fadd alone", "fadd.s %[z], %[x], %[y]");
    CORE("fadd chain", "fadd.s %[z], %[z], %[y]");
    CORE("fmul alone", "fmul.s %[z], %[x], %[y]");
    CORE("fmul chain", "fmul.s %[x], %[x], %[y]");
    CORE("fmadd alone", "fmadd.s %[z], %[x], %[y], %[y]");
    CORE("fmadd chain, by the sum", "fmadd.s %[z], %[x], %[y], %[z]");
    CORE("fmadd chain, by a factor", "fmadd.s %[w], %[w], %[y], %[x]");
    CORE("fdiv alone", "fdiv.s %[z], %[x], %[y]");
    CORE("fdiv chain", "fdiv.s %[x], %[x], %[y]");
    CORE("fdiv then 8 fadd alone", "fdiv.s %[z], %[x], %[y]\n.rept 8\nfadd.s %[w], %[x], %[y]\n.endr");
    CORE("fsqrt alone", "fsqrt.s %[z], %[x]");
    CORE("fmv.s chain", "fmv.s %[x], %[x]");
    CORE("fmv.w.x alone", "fmv.w.x %[z], %[a]");
    CORE("fmv.x.w alone", "fmv.x.w %[b], %[x]");
    CORE("fcvt.s.w alone", "fcvt.s.w %[z], %[a]");
    CORE("fcvt.w.s alone", "fcvt.w.s %[b], %[x], rtz");
    CORE("fcvt.w.s then fcvt.s.w", "fcvt.w.s %[b], %[x], rtz\nfcvt.s.w %[x], %[b]");
    CORE("flt alone", "flt.s %[b], %[x], %[y]");
    CORE("flt then branch not taken", "flt.s %[b], %[x], %[z]\nbnez %[b], 3f\n3:");
    CORE("branch not taken", "beqz %[a], 3f\n3:");
    CORE("branch taken", "bnez %[a], 3f\nnop\n3:");
    CORE("jump", "j 3f\nnop\n3:");
    CORE("branch changing every time", "xori %[b], %[b], 1\nbnez %[b], 3f\nnop\n3:");
    // The same instructions with another result register each time: none waits for another, not even to write
    CORE("4 fadd apart", "fadd.s ft0, %[x], %[y]\nfadd.s ft1, %[x], %[y]\nfadd.s ft2, %[x], %[y]\nfadd.s ft3, %[x], %[y]");
    CORE("4 fmul apart", "fmul.s ft0, %[x], %[y]\nfmul.s ft1, %[x], %[y]\nfmul.s ft2, %[x], %[y]\nfmul.s ft3, %[x], %[y]");
    CORE("8 fmadd apart", ".irp r,0,1,2,3,4,5,6,7\nfmadd.s ft\\r, %[x], %[y], %[y]\n.endr");
    CORE("4 flw apart", "flw ft0, 0(%[p])\nflw ft1, 4(%[p])\nflw ft2, 8(%[p])\nflw ft3, 12(%[p])");
    CORE("4 fmv.s apart", "fmv.s ft0, %[x]\nfmv.s ft1, %[x]\nfmv.s ft2, %[x]\nfmv.s ft3, %[x]");
    CORE("4 fcvt.s.w apart", "fcvt.s.w ft0, %[a]\nfcvt.s.w ft1, %[a]\nfcvt.s.w ft2, %[a]\nfcvt.s.w ft3, %[a]");
    CORE("4 fdiv apart", "fdiv.s ft0, %[x], %[y]\nfdiv.s ft1, %[x], %[y]\nfdiv.s ft2, %[x], %[y]\nfdiv.s ft3, %[x], %[y]");
    // 1 / 1 ends early: with other numbers a division takes its full time (v = 3, u = 0.7)
    CORE("4 fdiv 0.7/3 apart", "fdiv.s ft0, %[u], %[v]\nfdiv.s ft1, %[u], %[v]\nfdiv.s ft2, %[u], %[v]\nfdiv.s ft3, %[u], %[v]");
    CORE("fdiv 0.7/3 then fadd", "fdiv.s ft0, %[u], %[v]\nfadd.s ft1, ft0, %[x]");
    CORE("fdiv 0.7/3 then 7 fadd apart", "fdiv.s ft0, %[u], %[v]\n.irp r,1,2,3,4,5,6,7\nfadd.s ft\\r, %[x], %[y]\n.endr");
    CORE("fdiv 0.7/3 then 24 add", "fdiv.s ft0, %[u], %[v]\n.rept 24\nadd %[b], %[a], %[a]\n.endr");
    CORE("4 fsqrt 0.7 apart", "fsqrt.s ft0, %[u]\nfsqrt.s ft1, %[u]\nfsqrt.s ft2, %[u]\nfsqrt.s ft3, %[u]");
    CORE("flt then add", "flt.s %[b], %[x], %[y]\nadd %[c], %[b], %[a]");
    CORE("fcvt.w.s then add", "fcvt.w.s %[b], %[x], rtz\nadd %[c], %[b], %[a]");
    CORE("fmv.s then fadd, apart", "fmv.s ft0, %[x]\nfadd.s ft1, ft0, %[y]\nfmv.s ft2, %[x]\nfadd.s ft3, ft2, %[y]");
    CORE("fmv.w.x then fadd, apart", "fmv.w.x ft0, %[a]\nfadd.s ft1, ft0, %[y]\nfmv.w.x ft2, %[a]\nfadd.s ft3, ft2, %[y]");
    CORE("fmadd then fadd, apart", "fmadd.s ft0, %[x], %[y], %[y]\nfadd.s ft1, ft0, %[y]\nfmadd.s ft2, %[x], %[y], %[y]\nfadd.s ft3, ft2, %[y]");
    CORE("16 adds then branch taken", ".rept 16\nadd %[b], %[a], %[a]\n.endr\nbnez %[a], 3f\nnop\n3:");
    CORE("16 adds then jump", ".rept 16\nadd %[b], %[a], %[a]\n.endr\nj 3f\nnop\n3:");
    CORE("fdiv then 7 fadd apart", "fdiv.s ft0, %[x], %[y]\n.irp r,1,2,3,4,5,6,7\nfadd.s ft\\r, %[x], %[y]\n.endr");
    CORE("flw then fadd, apart", "flw ft0, 0(%[p])\nfadd.s ft1, ft0, %[x]\nflw ft2, 0(%[p])\nfadd.s ft3, ft2, %[x]");
    CORE("fadd then fsw, apart", "fadd.s ft0, %[x], %[y]\nfsw ft0, 4(%[p])\nfadd.s ft1, %[x], %[y]\nfsw ft1, 8(%[p])");
    CORE("fadd then fmul, apart", "fadd.s ft0, %[x], %[y]\nfmul.s ft1, ft0, %[y]\nfadd.s ft2, %[x], %[y]\nfmul.s ft3, ft2, %[y]");
}

// The vector instructions of the NAM kernel (wavenet_int16_pie.cpp)
void vectors() {
    alignas(16) static int16_t cell[64];
    asm volatile("esp.zero.qacc\nesp.zero.q q0\nesp.zero.q q1\nesp.zero.q q2\nesp.zero.q q3\nesp.zero.q q4\nesp.zero.q q5");  // the first use switches the unit on
    CORE("vld, same register", "esp.vld.128.ip q0, %[p], 0");
    CORE("4 vld apart", "esp.vld.128.ip q0, %[p], 0\nesp.vld.128.ip q1, %[p], 0\nesp.vld.128.ip q2, %[p], 0\nesp.vld.128.ip q3, %[p], 0");
    CORE("vld then vadd", "esp.vld.128.ip q0, %[p], 0\nesp.vadd.s16 q1, q0, q2");
    CORE("vldbc then vmulas", "esp.vldbc.16.ip q0, %[p], 0\nesp.vmulas.s16.qacc q0, q1");
    CORE("vld, vldbc then vmulas", "esp.vld.128.ip q0, %[p], 0\nesp.vldbc.16.ip q1, %[p], 0\nesp.vmulas.s16.qacc q0, q1");
    CORE("4 vmulas", "esp.vmulas.s16.qacc q0, q1\nesp.vmulas.s16.qacc q2, q1\nesp.vmulas.s16.qacc q3, q1\nesp.vmulas.s16.qacc q4, q1");
    CORE("ld.usar then src.q", "esp.ld.128.usar.ip q0, %[p], 0\nesp.src.q q2, q0, q1");
    CORE("vmulas then srcmb", "esp.vmulas.s16.qacc q0, q1\nesp.srcmb.s16.qacc q2, %[a], 1");
    CORE("srcmb alone", "esp.srcmb.s16.qacc q2, %[a], 1");
    CORE("srcmb then vadd", "esp.srcmb.s16.qacc q2, %[a], 1\nesp.vadd.s16 q3, q2, q1");
    CORE("vadd alone", "esp.vadd.s16 q3, q2, q1");
    CORE("vadd chain", "esp.vadd.s16 q3, q3, q1");
    CORE("vmul alone", "esp.vmul.s16 q3, q2, q1");
    CORE("vmul then vadd", "esp.vmul.s16 q3, q2, q1\nesp.vadd.s16 q4, q3, q1");
    CORE("vmax chain", "esp.vmax.s16 q3, q3, q1");
    CORE("vst alone", "esp.vst.128.ip q0, %[p], 0");
    CORE("vadd then vst", "esp.vadd.s16 q3, q2, q1\nesp.vst.128.ip q3, %[p], 0");
    CORE("movx.w.sar then vmul", "esp.movx.w.sar %[a]\nesp.vmul.s16 q3, q2, q1");
    CORE("zero.qacc then vmulas", "esp.zero.qacc\nesp.vmulas.s16.qacc q0, q1");
}

// What the other core does meanwhile: 0 nothing, 1 reads a large area, 2 fills it (a screen being drawn)
volatile int otherWork = 0;
void otherCore(void* area) {
    auto* words = static_cast<volatile uint32_t*>(area);
    constexpr uint32_t kWords = 1024 * 1024 / 4;
    while (true) {
        const int work = otherWork;
        if (work == 0) vTaskDelay(1);
        for (uint32_t i = 0; work != 0 && i < kWords && otherWork == work; i += work == 1 ? 32 : 1) {
            if (work == 1) sink = words[i];
            else words[i] = i;
        }
    }
}

// Cycles per line of an area read once per audio block, as a model reads its history, while the other core works
void shared() {
    auto* large = static_cast<uint32_t*>(heap_caps_aligned_alloc(kLine, 1024 * 1024, MALLOC_CAP_SPIRAM));
    xTaskCreatePinnedToCore(otherCore, "other", 4096, large, 1, nullptr, 1);
    for (uint32_t kib : {32, 96, 160}) {
        auto* area = static_cast<uint32_t*>(heap_caps_aligned_alloc(kLine, kib * 1024, MALLOC_CAP_SPIRAM));
        const uint32_t lines = kib * 1024 / 64;
        for (int work = 0; work < 3; ++work) {
            otherWork = work;
            vTaskDelay(20);
            uint32_t sum = 0, worst = 0;
            for (int block = 0; block < 200; ++block) {
                const uint32_t start = esp_cpu_get_cycle_count();
                uint32_t total = 0;
                for (uint32_t i = 0; i < lines; ++i) total += const_cast<volatile uint32_t*>(area)[i * 16];
                const uint32_t cycles = esp_cpu_get_cycle_count() - start;
                sink = total;
                sum += cycles;
                worst = cycles > worst ? cycles : worst;
                while (esp_cpu_get_cycle_count() - start < 533333) {}
            }
            printf("MEMORY shared %3u KiB, other core %-7s: %6.1f cycles a 64-byte line, worst block %6.1f\n", static_cast<unsigned>(kib),
                   work == 0 ? "idle" : work == 1 ? "reading" : "writing", static_cast<float>(sum) / 200 / lines, static_cast<float>(worst) / lines);
        }
        otherWork = 0;
        heap_caps_free(area);
    }
}
}  // namespace

extern "C" void app_main() {
    instructions();
    vectors();
    measure("internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, 64);
    measure("psram", MALLOC_CAP_SPIRAM, 4096);
    shared();
    printf("PROBE_DONE\n");
    while (true) vTaskDelay(1000);
}
