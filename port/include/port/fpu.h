/* The host's float unit mode, for code that switches it and puts it back (port/include/port/platform.h, "The EE's
   float unit", has the modes the port uses). On x86 the mode is MXCSR, flags included. On arm64 it is FPCR (rounding
   in bits 22-23, FZ in bit 24); its flags are in FPSR, which is left alone here. Elsewhere there is no mode: reading
   gives 0 and setting does nothing.

   As with x86's _mm_setcsr, the compiler keeps float operations on their side of a switch only in a file built with
   -frounding-math (the VU1 files and the float tests are). */
#ifndef PORT_FPU_H
#define PORT_FPU_H

#include <stdint.h>

#if defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>

/* (the intrinsics themselves: an inline function around them changes how the compiler keeps the saved mode) */
#define port_fpu_mode() ((uint32_t)_mm_getcsr())
#define port_fpu_set_mode(mode) _mm_setcsr(mode)
#elif defined(__aarch64__)
static inline uint32_t port_fpu_mode(void) {
    uint64_t fpcr;

    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr)::"memory");
    return (uint32_t)fpcr; /* (FPCR's upper half is reserved, zero) */
}
static inline void port_fpu_set_mode(uint32_t mode) {
    __asm__ volatile("msr fpcr, %0" ::"r"((uint64_t)mode) : "memory");
}
#else
static inline uint32_t port_fpu_mode(void) {
    return 0;
}
static inline void port_fpu_set_mode(uint32_t mode) {
    (void)mode;
}
#endif

#endif /* PORT_FPU_H */
