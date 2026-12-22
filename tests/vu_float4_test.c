/* port/vu_float4.h (VU float arithmetic four lanes at once, arm64 macOS) against port/vu_float.h's, bit for bit: the
   matrix by a vector and the projection of three points, over random operands of every kind (ordinary sizes, any bits
   at all, sizes about the limits it checks, zeros, denormals, exponent 255). Where it refuses it must write nothing. */
#include <stdio.h>
#include <string.h>

#include "port/fpu.h"
#include "port/platform.h"
#include "port/vu_float.h"
#include "port/vu_float4.h"

static uint64_t state = 0x9E3779B97F4A7C15u;

static uint32_t next(void) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)(state >> 16);
}

/* a float's bits: `kind` 0 the sizes of the game's matrices and places, 1 any bits, 2 about the limits, 3 a mix with
   zeros, denormals and exponent 255 */
static uint32_t operand(int kind) {
    uint32_t r = next(), e;

    switch (kind) {
    case 0:
        return (r & 0x807FFFFFu) | ((110 + next() % 36) << 23);
    case 1:
        return r;
    case 2:
        e = next() % 3 == 0 ? 1 + next() % 4 : next() % 2 ? 186 + next() % 6 : 60 + next() % 8;
        return (r & 0x807FFFFFu) | (e << 23);
    default:
        switch (next() % 8) {
        case 0:
            return r & VU_FLOAT_SIGN;
        case 1:
            return r & 0x807FFFFFu;
        case 2:
            return r | 0x7F800000u;
        default:
            return operand(0);
        }
    }
}

static void exact_transform(float *out, float *acc, const float *m, const float *v) {
    int i;

    for (i = 0; i < 4; i++) {
        float sum = Vu_FMul(m[i], v[0]);

        sum = Vu_FAdd(sum, Vu_FMul(m[4 + i], v[1]));
        sum = Vu_FAdd(sum, Vu_FMul(m[8 + i], v[2]));
        acc[i] = sum;
        out[i] = Vu_FAdd(sum, Vu_FMul(m[12 + i], v[3]));
    }
}

typedef struct {
    float vf[32][4];
    float acc[4];
    float q;
    int32_t screen[3][4];
} Registers;

static void exact_project3(Registers *r, float point[3][4]) {
    int i, k;

    for (i = 0; i < 3; i++) {
        float v[4];

        exact_transform(v, r->acc, r->vf[1], point[i]);
        r->q = Vu_FDiv(1.0f, v[3]);
        for (k = 0; k < 4; k++) {
            r->vf[26 + i][k] = Vu_FMul(v[k], r->q);
            r->screen[i][k] = vu_float_ftoi(vu_float_bits(r->vf[26 + i][k]), 4);
        }
        memcpy(r->vf[16 + i], r->screen[i], 16);
    }
}

int main(void) {
    static Registers start, fast, exact;
    long done[4][2] = {{0}}, failed = 0;
    float m[16], v[16], got[16], want[16], acc[4], point[3][4];
    int kind, n, i;

    port_fpu_set_mode(PORT_FPU_EE);
    for (kind = 0; kind < 4; kind++) {
        for (n = 0; n < 1500000; n++) {
            void *screens[3], *points[3];

            for (i = 0; i < 16; i++) {
                m[i] = vu_float_from_bits(operand(kind));
                v[i] = vu_float_from_bits(operand(kind));
            }
            memset(got, 0x5A, sizeof(got));
            memcpy(want, got, sizeof(got));
            if (vu4_apply(got, m, v, 4)) {
                done[kind][0]++;
                for (i = 0; i < 4; i++) {
                    exact_transform(want + i * 4, acc, m, v + i * 4);
                }
            }
            failed += memcmp(got, want, sizeof(got)) != 0;

            memset(&start, 0x5A, sizeof(start));
            memcpy(start.vf[1], m, sizeof(m));
            fast = exact = start;
            for (i = 0; i < 3; i++) {
                memcpy(point[i], v + i * 4, 16);
                if (kind == 0) {
                    point[i][3] = 1.0f;
                }
                screens[i] = fast.screen[i];
                points[i] = point[i];
            }
            if (vu4_project3(fast.vf, fast.acc, &fast.q, screens, points)) {
                done[kind][1]++;
                exact_project3(&exact, point);
            }
            failed += memcmp(&fast, &exact, sizeof(fast)) != 0;
        }
    }
    /* another float mode: refused */
    port_fpu_set_mode(PORT_FPU_HOST);
    memset(m, 0, sizeof(m));
    failed += vu4_apply(got, m, m, 4) != 0;
    for (kind = 0; kind < 4; kind++) {
        printf("kind %d: %ld of %d matrices and %ld projections the fast way\n", kind, done[kind][0], n, done[kind][1]);
    }
    /* (ordinary operands must go the fast way, or nothing was tested) */
    failed += done[0][0] < n * 9L / 10 || done[0][1] < n * 9L / 10;
    printf("%ld failed\n", failed);
    return failed != 0;
}
