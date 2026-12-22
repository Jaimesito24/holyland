/* VU float arithmetic four lanes at once (arm64 macOS), bit for bit port/vu_float.h's: the matrix by a vector, and the
   projection to the screen (libvu0's and the game's math/vu0.c). Each returns 0, with nothing written, when it cannot
   be sure of that; the caller then does the same the exact way, a lane at a time.

   In the EE's float mode (PORT_FPCR_EE: toward zero, denormals read and written as zero), the game's threads' own, a
   host operation is the VU's unless an operand has exponent 255 (a number to the VU, an infinity or NaN to the host),
   the result is past FLT_MAX (a number up to 0x7FFFFFFF to the VU, FLT_MAX to the host) or it divides by zero
   (port/render/vu1_record.cpp says the same of its fast way). So: the mode is read, the operands of the sums are below
   2^62 (a product is then below 2^124 and four of them below 2^126), and what the division by w can make too large
   (or, with w zero, an infinity or a NaN) is looked at after. */
#ifndef PORT_VU_FLOAT4_H
#define PORT_VU_FLOAT4_H

#if defined(__aarch64__) && defined(__APPLE__)
#define VU_FLOAT4 1

#include <arm_neon.h>
#include <stdint.h>

#include "port/platform.h"

#define VU4_SMALL 0x5E800000u   /* 2^62 */
#define VU4_FLT_MAX 0x7F7FFFFFu /* (what an overflow gives, toward zero) */

static inline int vu4_ee_mode(void) {
    uint64_t mode;

    __asm__ volatile("mrs %0, fpcr" : "=r"(mode));
    return mode == PORT_FPCR_EE;
}

static inline uint32x4_t vu4_size(float32x4_t v) {
    return vreinterpretq_u32_f32(vabsq_f32(v));
}

/* the largest size among a matrix's lanes */
static inline uint32x4_t vu4_matrix_size(const float32x4_t m[4]) {
    return vmaxq_u32(vmaxq_u32(vu4_size(m[0]), vu4_size(m[1])), vmaxq_u32(vu4_size(m[2]), vu4_size(m[3])));
}

/* vmulax, vmadday, vmaddaz, vmaddw: m0*x + m1*y + m2*z (*acc), + m3*w */
static inline float32x4_t vu4_transform(const float32x4_t m[4], float32x4_t v, float32x4_t *acc) {
    float32x4_t sum = vmulq_laneq_f32(m[0], v, 0);

    sum = vaddq_f32(sum, vmulq_laneq_f32(m[1], v, 1));
    sum = vaddq_f32(sum, vmulq_laneq_f32(m[2], v, 2));
    *acc = sum;
    return vaddq_f32(sum, vmulq_laneq_f32(m[3], v, 3));
}

/* dst[i] = m applied to v[i], n of them (dst may be m or v: all read first; n at most 4) */
static inline int vu4_apply(float *dst, const float *m, const float *v, int n) {
    float32x4_t rows[4], in[4], acc;
    uint32x4_t size;
    int i;

    for (i = 0; i < 4; i++) {
        rows[i] = vld1q_f32(m + i * 4);
    }
    size = vu4_matrix_size(rows);
    for (i = 0; i < n; i++) {
        in[i] = vld1q_f32(v + i * 4);
        size = vmaxq_u32(size, vu4_size(in[i]));
    }
    if (vmaxvq_u32(size) >= VU4_SMALL || !vu4_ee_mode()) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        vst1q_f32(dst + i * 4, vu4_transform(rows, in[i], &acc));
    }
    return 1;
}

/* Vu0_ProjectToScreen3's: the vf1-vf4 matrix by each point, over its w (vdiv, vmulq.xyzw), vftoi4; and the registers
   as it leaves them: vf16-vf18 the integers, vf26-vf28 the quotients, ACC and Q the last point's */
static inline int vu4_project3(float vf[32][4], float *acc_out, float *q_out, void *const screen[3], void *const point[3]) {
    const float32x4_t rows[4] = {vld1q_f32(vf[1]), vld1q_f32(vf[2]), vld1q_f32(vf[3]), vld1q_f32(vf[4])};
    float32x4_t in[3], over[3], acc = vdupq_n_f32(0.0f), q = acc;
    uint32x4_t size = vu4_matrix_size(rows);
    int i;

    for (i = 0; i < 3; i++) {
        in[i] = vld1q_f32((const float *)point[i]);
        size = vmaxq_u32(size, vu4_size(in[i]));
    }
    if (vmaxvq_u32(size) >= VU4_SMALL || !vu4_ee_mode()) {
        return 0;
    }
    size = vdupq_n_u32(0);
    for (i = 0; i < 3; i++) {
        float32x4_t v = vu4_transform(rows, in[i], &acc);

        q = vdivq_f32(vdupq_n_f32(1.0f), vdupq_laneq_f32(v, 3));
        over[i] = vmulq_f32(v, q);
        size = vmaxq_u32(size, vu4_size(over[i]));
    }
    if (vmaxvq_u32(size) >= VU4_FLT_MAX) {
        return 0;
    }
    for (i = 0; i < 3; i++) {
        /* (toward zero, held at the integers' limits: vftoi4's) */
        int32x4_t whole = vcvtq_n_s32_f32(over[i], 4);

        vst1q_f32(vf[26 + i], over[i]);
        vst1q_s32((int32_t *)vf[16 + i], whole);
        vst1q_s32((int32_t *)screen[i], whole);
    }
    vst1q_f32(acc_out, acc);
    *q_out = vgetq_lane_f32(q, 0);
    return 1;
}
#else
#define VU_FLOAT4 0
#endif

#endif
