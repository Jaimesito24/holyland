/* port/platform/fiber.c on arm64 (macOS): the switch between the EE threads' fibers. Two sides take turns; the
   registers a call keeps (x19..x28, x29, d8..d15) survive a switch both ways; each side keeps its own float mode
   (FPCR) and flags (FPSR); a new fiber starts in the EE's mode (round toward zero, denormals flushed), or the host's
   with --fpu-round nearest; and a save state of a parked fiber (port_fiber_state), loaded after it ran on, puts it
   back where it was, in the mode this run asks for; and port_host_float_begin/end (port/fpu.h) give host code on a
   fiber the host's mode and put the EE's back.

     fiber_test */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/host.h"
#include "port/platform.h"
#include "port/savestate.h"

#if !(defined(__APPLE__) && defined(__aarch64__))
#error "fiber_test: macOS on arm64 only (its register checks are AArch64 assembly, with Mach-O names)"
#endif

#define STACK (256u << 10)
#define FPCR_UP 0x00400000u /* round toward +infinity (RMode 1): a mode neither side starts with */
#define FPSR_IOC 0x01u      /* invalid operation */
#define FPSR_DZC 0x02u      /* division by zero */

static int failed, checked;

static void check(const char *what, uint64_t got, uint64_t want) {
    checked++;
    if (got != want) {
        failed++;
        printf("FAIL %s: 0x%llx, not 0x%llx\n", what, (unsigned long long)got, (unsigned long long)want);
    } else {
        printf("ok   %s\n", what);
    }
}

/* fiber.c's one need outside it (the state's is the PortStateIo below) */
void port_fatal(const char *file, int line, const char *fmt, ...) {
    va_list ap;

    fprintf(stderr, "fatal (%s:%d): ", file, line);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

static uint64_t get_fpcr(void) {
    uint64_t v;

    __asm__ volatile("mrs %0, fpcr" : "=r"(v)::"memory");
    return v;
}

static void set_fpcr(uint64_t v) {
    __asm__ volatile("msr fpcr, %0" ::"r"(v) : "memory");
}

static uint64_t get_fpsr(void) {
    uint64_t v;

    __asm__ volatile("mrs %0, fpsr" : "=r"(v)::"memory");
    return v;
}

static void set_fpsr(uint64_t v) {
    __asm__ volatile("msr fpsr, %0" ::"r"(v) : "memory");
}

/* What the mode computes: 1/3 is 0x3EAAAAAB rounded to nearest and 0x3EAAAAAA toward zero; FLT_MIN/2 is the
   denormal 0x00400000, or 0 when results are flushed */
static volatile float one = 1.0f, three = 3.0f, flt_min = 1.17549435e-38f, half = 0.5f;
#define WITNESS_EE 0x3EAAAAAA00000000ull
#define WITNESS_HOST 0x3EAAAAAB00400000ull

static uint32_t float_bits(float f) {
    uint32_t u;

    memcpy(&u, &f, 4);
    return u;
}

__attribute__((noinline)) static uint64_t witness(void) {
    return (uint64_t)float_bits(one / three) << 32 | float_bits(flt_min * half);
}

static PortFiber *host;

/* ---- 1. Turns, and each side's float mode and flags ------------------------------------------- */
static PortFiber *f_turns;
static int turns_arg = 1234;
static int turn; /* how far the fiber got */

static void turns(void *arg) {
    uint64_t sp, fpcr, fpsr;

    __asm__ volatile("mov %0, sp" : "=r"(sp));
    check("a new fiber gets its argument", (uint64_t)*(int *)arg, 1234);
    check("its sp is a multiple of 16", sp & 15, 0);
    check("it starts in the EE's mode (FPCR)", get_fpcr(), PORT_FPCR_EE);
    check("and computes in it (1/3 toward zero, FLT_MIN/2 flushed)", witness(), WITNESS_EE);
    set_fpsr(FPSR_IOC);
    turn = 1;
    port_fiber_switch(f_turns, host);
    fpcr = get_fpcr();
    fpsr = get_fpsr();
    check("back on the fiber: its FPCR is still the EE's", fpcr, PORT_FPCR_EE);
    check("and its flags its own", fpsr, FPSR_IOC);
    set_fpcr(FPCR_UP);
    turn = 2;
    port_fiber_switch(f_turns, host);
    fpcr = get_fpcr();
    check("a fiber's own change of mode stays with it", fpcr, FPCR_UP);
    turn = 3;
    for (;;) {
        port_fiber_switch(f_turns, host);
    }
}

static void test_turns(void) {
    uint64_t fpcr, fpsr;

    f_turns = port_fiber_create(STACK, turns, &turns_arg);
    port_fiber_switch(host, f_turns);
    fpcr = get_fpcr();
    fpsr = get_fpsr();
    check("the fiber ran to its first switch", (uint64_t)turn, 1);
    check("back on the host: its FPCR is its own", fpcr, PORT_FPCR_HOST);
    check("its flags too (none of the fiber's)", fpsr, 0);
    check("and it computes in its own mode", witness(), WITNESS_HOST);
    set_fpsr(FPSR_DZC);
    port_fiber_switch(host, f_turns);
    fpcr = get_fpcr();
    fpsr = get_fpsr();
    check("the fiber's second turn", (uint64_t)turn, 2);
    check("the host's FPCR, after the fiber changed its own", fpcr, PORT_FPCR_HOST);
    check("the host's flags", fpsr, FPSR_DZC);
    port_fiber_switch(host, f_turns);
    check("the fiber's third turn", (uint64_t)turn, 3);
    check("the host's FPCR, after the fiber ran in its own mode", get_fpcr(), PORT_FPCR_HOST);
}

/* ---- 2. The registers a call keeps, both ways ------------------------------------------------
   regs_across(in, out, fn): x19..x28 and d8..d15 from in[0..17], then fn(), then those registers to
   out[0..17], and to out[18] how far x29 moved (0: it came back). It keeps its caller's own. */
void regs_across(const uint64_t *in, uint64_t *out, void (*fn)(void));
__asm__(".text\n"
        ".globl _regs_across\n"
        ".p2align 2\n"
        "_regs_across:\n"
        "    sub sp, sp, #176\n"
        "    stp x29, x30, [sp, #160]\n"
        "    add x29, sp, #160\n"
        "    stp x19, x20, [sp, #0]\n"
        "    stp x21, x22, [sp, #16]\n"
        "    stp x23, x24, [sp, #32]\n"
        "    stp x25, x26, [sp, #48]\n"
        "    stp x27, x28, [sp, #64]\n"
        "    stp d8, d9, [sp, #80]\n"
        "    stp d10, d11, [sp, #96]\n"
        "    stp d12, d13, [sp, #112]\n"
        "    stp d14, d15, [sp, #128]\n"
        "    str x1, [sp, #144]\n"
        "    ldp x19, x20, [x0, #0]\n"
        "    ldp x21, x22, [x0, #16]\n"
        "    ldp x23, x24, [x0, #32]\n"
        "    ldp x25, x26, [x0, #48]\n"
        "    ldp x27, x28, [x0, #64]\n"
        "    ldp d8, d9, [x0, #80]\n"
        "    ldp d10, d11, [x0, #96]\n"
        "    ldp d12, d13, [x0, #112]\n"
        "    ldp d14, d15, [x0, #128]\n"
        "    blr x2\n"
        "    ldr x1, [sp, #144]\n"
        "    stp x19, x20, [x1, #0]\n"
        "    stp x21, x22, [x1, #16]\n"
        "    stp x23, x24, [x1, #32]\n"
        "    stp x25, x26, [x1, #48]\n"
        "    stp x27, x28, [x1, #64]\n"
        "    stp d8, d9, [x1, #80]\n"
        "    stp d10, d11, [x1, #96]\n"
        "    stp d12, d13, [x1, #112]\n"
        "    stp d14, d15, [x1, #128]\n"
        "    add x9, sp, #160\n"
        "    sub x9, x29, x9\n"
        "    str x9, [x1, #144]\n"
        "    ldp x19, x20, [sp, #0]\n"
        "    ldp x21, x22, [sp, #16]\n"
        "    ldp x23, x24, [sp, #32]\n"
        "    ldp x25, x26, [sp, #48]\n"
        "    ldp x27, x28, [sp, #64]\n"
        "    ldp d8, d9, [sp, #80]\n"
        "    ldp d10, d11, [sp, #96]\n"
        "    ldp d12, d13, [sp, #112]\n"
        "    ldp d14, d15, [sp, #128]\n"
        "    ldp x29, x30, [sp, #160]\n"
        "    add sp, sp, #176\n"
        "    ret\n");

static PortFiber *f_regs;
static uint64_t host_in[18], host_out[19], fiber_in[18], fiber_out[19];
static int regs_done;

static void regs_to_fiber(void) {
    port_fiber_switch(host, f_regs);
}

static void regs_to_host(void) {
    port_fiber_switch(f_regs, host);
}

/* the fiber holds its own values in the kept registers while the host runs, and the host its own */
static void regs(void *arg) {
    (void)arg;
    regs_across(fiber_in, fiber_out, regs_to_host);
    regs_done = 1;
    for (;;) {
        port_fiber_switch(f_regs, host);
    }
}

static void check_regs(const char *what, const uint64_t *in, const uint64_t *out) {
    static const char *const names[18] = {"x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27",
                                          "x28", "d8",  "d9",  "d10", "d11", "d12", "d13", "d14", "d15"};
    int i, wrong = 0;

    for (i = 0; i < 18; i++) {
        if (out[i] != in[i]) {
            printf("     %s: %s is 0x%016llx, not 0x%016llx\n", what, names[i], (unsigned long long)out[i],
                   (unsigned long long)in[i]);
            wrong++;
        }
    }
    check(what, (uint64_t)wrong, 0);
}

static void test_regs(void) {
    int i;

    for (i = 0; i < 18; i++) {
        host_in[i] = 0xA5A5000000000011ull | (uint64_t)i << 8;
        fiber_in[i] = 0x5A5A000000000022ull | (uint64_t)i << 8;
    }
    f_regs = port_fiber_create(STACK, regs, NULL);
    regs_across(host_in, host_out, regs_to_fiber);
    check_regs("the host's x19..x28 and d8..d15 survive its turn away", host_in, host_out);
    check("and its x29", host_out[18], 0);
    port_fiber_switch(host, f_regs);
    check("the fiber came back to its registers' check", (uint64_t)regs_done, 1);
    check_regs("the fiber's x19..x28 and d8..d15 survive its turn away", fiber_in, fiber_out);
    check("and its x29", fiber_out[18], 0);
}

/* ---- 3. --fpu-round nearest: a new fiber in the host's mode ------------------------------------ */
static PortFiber *f_nearest;
static uint64_t nearest_fpcr, nearest_witness;

static void nearest(void *arg) {
    (void)arg;
    nearest_fpcr = get_fpcr();
    nearest_witness = witness();
    for (;;) {
        port_fiber_switch(f_nearest, host);
    }
}

static void test_nearest(void) {
    port_fpu_round_nearest = 1;
    f_nearest = port_fiber_create(STACK, nearest, NULL);
    port_fpu_round_nearest = 0;
    port_fiber_switch(host, f_nearest);
    check("with --fpu-round nearest a new fiber starts in the host's mode", nearest_fpcr, PORT_FPCR_HOST);
    check("and computes in it", nearest_witness, WITNESS_HOST);
}

/* ---- 4. A save state's round trip ------------------------------------------------------------- */
typedef struct {
    PortStateIo io;
    unsigned char *data;
    size_t at, size;
} MemState;

static void mem_bytes(PortStateIo *io, void *data, size_t size) {
    MemState *m = (MemState *)io;

    if (!io->loading) {
        m->data = realloc(m->data, m->at + size);
        if (m->data == NULL) {
            port_fatal(__FILE__, __LINE__, "out of memory");
        }
        if (data != NULL) {
            memcpy(m->data + m->at, data, size);
        } else {
            memset(m->data + m->at, 0, size);
        }
        m->size = m->at + size;
    } else {
        if (m->at + size > m->size) {
            port_fatal(__FILE__, __LINE__, "the state is shorter than its load");
        }
        if (data != NULL) {
            memcpy(data, m->data + m->at, size);
        }
    }
    m->at += size;
}

static PortFiber *f_count;
static int count_seen;
static uint64_t count_fpcr;

static void count(void *arg) {
    volatile int n = 0; /* on the fiber's own stack, which the state holds */

    (void)arg;
    for (;;) {
        n++;
        count_seen = n;
        count_fpcr = get_fpcr();
        port_fiber_switch(f_count, host);
    }
}

static void state(MemState *m, int loading) {
    m->io.bytes = mem_bytes;
    m->io.loading = loading;
    m->at = 0;
    port_fiber_state(&m->io);
}

static void test_state(void) {
    MemState m = {0};

    f_count = port_fiber_create(STACK, count, NULL);
    port_fiber_switch(host, f_count);
    check("the counting fiber's first turn", (uint64_t)count_seen, 1);
    state(&m, 0);
    port_fiber_switch(host, f_count);
    port_fiber_switch(host, f_count);
    check("it counts on", (uint64_t)count_seen, 3);

    port_fpu_round_nearest = 1;
    state(&m, 1);
    port_fiber_switch(host, f_count);
    check("loaded, it goes on from where the state was taken", (uint64_t)count_seen, 2);
    check("in the mode this run asks for (--fpu-round nearest)", count_fpcr, PORT_FPCR_HOST);

    port_fpu_round_nearest = 0;
    state(&m, 1);
    port_fiber_switch(host, f_count);
    check("loaded again, from the same place", (uint64_t)count_seen, 2);
    check("in the EE's mode", count_fpcr, PORT_FPCR_EE);

    /* the other fibers were in the state too, parked: they still take their turns */
    port_fiber_switch(host, f_turns);
    check("a fiber the state also held still runs", (uint64_t)turn, 3);
    free(m.data);
}

/* ---- 5. port_host_float_begin/end (port/fpu.h): host code on a fiber, in the host's mode ------ */
static PortFiber *f_host_float;
static uint64_t hf_mode, hf_inside, hf_inside_witness, hf_after, hf_after_witness, hf_flags;

static void host_float(void *arg) {
    uint32_t saved;

    (void)arg;
    hf_mode = port_fpu_mode();
    set_fpsr(FPSR_DZC);
    saved = port_host_float_begin();
    hf_inside = get_fpcr();
    hf_inside_witness = witness();
    port_host_float_end(saved);
    hf_after = get_fpcr();
    hf_after_witness = witness();
    hf_flags = get_fpsr() & FPSR_DZC;
    for (;;) {
        port_fiber_switch(f_host_float, host);
    }
}

static void test_host_float(void) {
    f_host_float = port_fiber_create(STACK, host_float, NULL);
    port_fiber_switch(host, f_host_float);
    check("port_fpu_mode reads the fiber's FPCR", hf_mode, PORT_FPCR_EE);
    check("port_host_float_begin puts the host's mode", hf_inside, PORT_FPCR_HOST);
    check("and host code computes in it", hf_inside_witness, WITNESS_HOST);
    check("port_host_float_end puts the EE's back", hf_after, PORT_FPCR_EE);
    check("and the game's code computes in it again", hf_after_witness, WITNESS_EE);
    check("FPSR's flags are left alone", hf_flags, FPSR_DZC);
}

int main(void) {
    host = port_fiber_main();
    set_fpcr(PORT_FPCR_HOST);
    set_fpsr(0);
    check("the stacks are at their fixed address (save states)", (uint64_t)port_fiber_fixed(), 1);
    test_turns();
    test_regs();
    test_nearest();
    test_state();
    test_host_float();
    printf("fiber_test: %d of %d passed\n", checked - failed, checked);
    return failed ? 1 : 0;
}
