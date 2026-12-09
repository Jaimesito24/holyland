/* weapon_ready_hand.c: PC-only. "Weapon in Hand" (game/weapon_ready.c): the fingers curled round the weapon. The
   hand is one rigid part with no finger joints, so whenever the arm is drawn with a weapon (at rest and in swings) a
   copy of the hand part's mesh with the fingers bent is drawn instead of the game's (ready_curl_begin, put back by
   ready_curl_end; the game's own blocks are never written), cut across the fingers so that they bend at joints along
   a curve (ready_joints_add) and lengthened. Only for the hands measured (ready_hands). PLAN 7.8 rounds 2 and 3. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "core/game.h"
#include "model/model.h"
#include "player/player.h"
#include "port/platform.h"
#include "weapon_ready.h"

extern PlayerState player_state;
extern int loaded_arm_gauntlet; /* the gauntlets whose arm model is loaded (player/held_weapon.c) */

static f32 ready_curl_override;                 /* KF4_READY_CURL (degrees) */
static int ready_curl_overridden;
static f32 ready_fingers = 1.4f;   /* the fingers' length past the knuckles times the game's, bent (the user's pick "B",
                                      2026-12-02, with READY_CURL; KF4_READY_FINGERS to try others) */
static int ready_joints_on = 1;    /* KF4_READY_JOINTS=0: the fingers bent without joints, as in round 2 */

/* The fingers' switches, read once (by ready_read_options):
   - KF4_READY_CURL=degrees: the fingers' bend (0 as the game has them).
   - KF4_READY_FINGERS=factor: their length past the knuckles, bent.
   - KF4_READY_JOINTS=0: bent without joints, as in round 2. */
void ready_hand_read_options(void) {
    const char *text;

    if ((text = getenv("KF4_READY_CURL")) != NULL) {
        ready_curl_override = (f32)atof(text);
        ready_curl_overridden = TRUE;
    }
    if ((text = getenv("KF4_READY_FINGERS")) != NULL && atof(text) > 0.0) {
        ready_fingers = (f32)atof(text);
    }
    if ((text = getenv("KF4_READY_JOINTS")) != NULL) {
        ready_joints_on = atoi(text) != 0;
    }
}

/* ---- The fingers (PLAN 7.8 round 2) ---------------------------------------------------------------------------- */
/* Walks `count` data blocks from `blocks` (each a qword whose low 16 bits are the VIF stream's qwords, then the
   stream: UNPACKs relative to TOPS and an MSCAL/MSCNT per batch, as port/render/render.cpp's parse_block reads
   them) and calls fn for every vertex of every batch: TOP+0 the strip's GIF tag (NLOOP = n), TOP+2+4k vertex k
   (position, normal, ST, colour), each written by a V4-32 UNPACK as is. Returns the vertices' count, or -1 for a
   stream it does not know (then fn may have been called for the blocks before). */
int ready_walk_vertices(u8 *blocks, int count, ReadyVertexFn fn, void *context) {
    static u32 *written[1024]; /* (the game's thread only) by qword after TOPS: the block's words a V4-32 UNPACK put there */
    int vertices = 0;
    int b;

    for (b = 0; b < count; b++) {
        u32 qwc = *(u32 *)blocks & 0xFFFF;
        u32 *w = (u32 *)(blocks + 16);
        u32 words = qwc * 4;
        u32 i = 0;
        u32 cl = 1, wl = 1, mode = 0;

        memset(written, 0, sizeof(written));
        while (i < words) {
            u32 code = w[i++];
            u32 cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;

            if (cmd >= 0x60) {
                u32 n = num ? num : 256;
                u32 vn = (cmd >> 2) & 3, vl = cmd & 3;
                u32 bits = vl == 3 ? 16 : (vn + 1) * (32u >> vl);
                u32 need = (n * bits + 31) / 32;
                u32 k;

                if ((cmd & 0x10) || wl == 0 || cl < wl || i + need > words || !((imm >> 15) & 1)) {
                    return -1; /* (masked, filling, past the end, fixed address: render.cpp refuses them too) */
                }
                for (k = 0; k < n; k++) {
                    u32 q = ((imm & 0x3FF) + (k / wl) * cl + k % wl) % 1024;

                    written[q] = vn == 3 && vl == 0 && mode == 0 ? &w[i + k * 4] : NULL;
                }
                i += need;
                continue;
            }
            switch (cmd) {
            case 0x00: /* NOP, MSKPATH3, MARK, FLUSHE, FLUSH, FLUSHA */
            case 0x06:
            case 0x07:
            case 0x10:
            case 0x11:
            case 0x13:
                break;
            case 0x01: /* STCYCL */
                cl = imm & 0xFF;
                wl = (imm >> 8) & 0xFF;
                break;
            case 0x05: /* STMOD */
                mode = imm & 3;
                break;
            case 0x14: /* MSCAL, MSCALF, MSCNT: a batch at TOP */
            case 0x15:
            case 0x17: {
                u32 n, k;

                if (written[0] == NULL) {
                    return -1;
                }
                n = written[0][0] & 0x7FFF;
                for (k = 0; k < n && 4 + 4 * k < 1024; k++) {
                    ReadyVertex vertex;

                    if (written[2 + 4 * k] == NULL || written[3 + 4 * k] == NULL || written[4 + 4 * k] == NULL) {
                        return -1;
                    }
                    vertex.position = written[2 + 4 * k];
                    vertex.normal = written[3 + 4 * k];
                    vertex.set = written[4 + 4 * k][3] & 0xFFFF;
                    vertex.index = k;
                    vertex.count = n;
                    vertex.type = (written[0][1] >> 15) & 7;
                    fn(&vertex, context);
                    vertices++;
                }
                memset(written, 0, sizeof(written)); /* (TOPS flips: the next batch is written whole again) */
                break;
            }
            case 0x20: /* STMASK */
                i += 1;
                break;
            case 0x30: /* STROW, STCOL */
            case 0x31:
                i += 4;
                break;
            default: /* OFFSET, BASE, ITOP, MPG, DIRECT ... */
                return -1;
            }
        }
        blocks += (qwc + 1) * 16;
    }
    return vertices;
}

/* the bytes of `count` data blocks from `blocks` */
u32 ready_blocks_size(const u8 *blocks, int count) {
    u32 size = 0;
    int b;

    for (b = 0; b < count; b++) {
        u32 qwc = *(const u32 *)(blocks + size) & 0xFFFF;

        size += (qwc + 1) * 16;
    }
    return size;
}

/* The hands whose fingers are curled around the weapon, by the gauntlets worn (PlayerState.equipment[EQUIP_GAUNTLET]:
   the arm model is per gauntlet). The hand is in the arm's part READY_FOREARM, one rigid part with no finger joints,
   so the fingers are bent in its mesh: a copy of its blocks with the finger vertices moved is drawn instead of the
   game's (ready_curl_begin). Each finger has vertices only at its knuckle and its tip, so bending it swings the tip
   round. Measured in the part's own frame from its vertices (KF4_READY_HANDLOG, PLAN 7.8 round 2). */
typedef struct {
    s16 gauntlet;     /* PlayerState.equipment[EQUIP_GAUNTLET] */
    s16 vertices;     /* the part's vertices and its blocks' bytes: another model is left alone */
    u32 bytes;
    f32 knuckle[2];   /* x, y: a point of the knuckle line, on the fingers' palm side; the line is parallel to z */
    f32 way[2];       /* x, y: the fingers' way from it (a unit vector); the handle is on its clockwise side */
    f32 length;       /* the fingers' length bent round (past it they go straight on) */
    f32 thumb_z[2];   /* z: below the first nothing is bent (the thumb), above the second all of it, smooth between */
} ReadyHand;

static const ReadyHand ready_hands[] = {
    /* "None", the bare hand (weapon_name_defs[150]'s arm): the four fingers from z -5 to 10, the thumb below -5.9 */
    {80, 147, 13440, {0.0f, 17.6f}, {0.67118f, 0.74130f}, 8.0f, {-5.9f, -5.1f}},
};

#define READY_CURL 180            /* degrees the fingers bend (0: as the game has them); with the joints and the fingers
                                     1.4 times as long, the user's pick "B" of five (2026-12-02: a finger crosses in front
                                     of the handle; 130 without joints before, their pick of 2026-12-01) */
#define READY_HAND_BYTES 0x20000  /* a hand part's blocks at most, with its joints' (the bare hand's: 13440 before) */
#define READY_JOINT_CUTS 3        /* the fingers' joints: lines across them, READY_JOINT_STEP apart from the knuckles */
#define READY_JOINT_STEP 2.0f     /* (so a finger bends at up to 4 places along its length, not only at its knuckle) */
#define READY_JOINT_MOST 400      /* triangles cut at the joints at most */

typedef struct {
    const ReadyHand *hand;
    f32 angle; /* radians */
} ReadyCurl;

/* the curled copies: two, so that a copy a packet chain still names is never written while it is sent (a change
   goes to the other); the program's memory has EE addresses, so a part's data_addr can name them */
static u8 ready_hand_copies[2][READY_HAND_BYTES] __attribute__((aligned(16)));
static u8 ready_hand_next[READY_HAND_BYTES] __attribute__((aligned(16)));
static int ready_hand_current = -1;
static u32 ready_hand_size;
static ModelPart *saved_curl_part; /* the part whose data_addr ready_curl_begin changed, and what it was */
static u32 saved_curl_addr;
static u16 saved_curl_count;

/* A vertex of the hand bent: past the knuckle line, the finger's first `length` units laid on a circle that turns
   by the angle in all, toward the handle, the rest straight on from there; z (along the knuckles) unchanged, the
   normal turned with it. A function of the position alone, so a vertex repeated in several strips moves alike. */
static void ready_curl_vertex(ReadyVertex *vertex, void *context) {
    const ReadyCurl *curl = (const ReadyCurl *)context;
    const ReadyHand *hand = curl->hand;
    f32 hx = hand->way[1], hy = -hand->way[0]; /* toward the handle */
    f32 p[3], n[3];
    f32 rx, ry, s, h, a, radius, arc, theta, r, c, sn, u, v;

    if (vertex->set != 0) {
        return; /* (the wrist's, drawn by the parent's matrix) */
    }
    memcpy(p, vertex->position, sizeof(p));
    rx = p[0] - hand->knuckle[0];
    ry = p[1] - hand->knuckle[1];
    s = rx * hand->way[0] + ry * hand->way[1];
    a = curl->angle * ready_ease((p[2] - hand->thumb_z[0]) / (hand->thumb_z[1] - hand->thumb_z[0]));
    if (s <= 0.0f || a < 0.0001f) {
        return;
    }
    s *= ready_fingers;
    h = rx * hx + ry * hy;
    radius = hand->length / a;
    arc = s < hand->length ? s : hand->length;
    theta = arc / radius;
    c = cosf(theta);
    sn = sinf(theta);
    r = radius - h;
    u = r * sn + (s - arc) * c;
    v = radius - r * c + (s - arc) * sn;
    p[0] = hand->knuckle[0] + u * hand->way[0] + v * hx;
    p[1] = hand->knuckle[1] + u * hand->way[1] + v * hy;
    memcpy(vertex->position, p, sizeof(p));
    memcpy(n, vertex->normal, sizeof(n));
    u = n[0] * hand->way[0] + n[1] * hand->way[1];
    v = n[0] * hx + n[1] * hy;
    n[0] = (u * c - v * sn) * hand->way[0] + (u * sn + v * c) * hx;
    n[1] = (u * c - v * sn) * hand->way[1] + (u * sn + v * c) * hy;
    memcpy(vertex->normal, n, sizeof(n)); /* (x, y, z: w's ADC bit kept) */
}

/* ---- The fingers' joints (PLAN 7.8 round 3) ----------------------------------------------------------------------
   Each finger has vertices only at its knuckle and its tip, so bent it swings round as one straight piece and cannot
   follow the curl round the handle. In the copy, every triangle that crosses a joint line (READY_JOINT_CUTS lines
   across the fingers, READY_JOINT_STEP apart from the knuckle line) is left undrawn in its strip (its last vertex's
   ADC bit set) and drawn again cut at the lines, in blocks added after the part's own, so the bend then lays each
   finger along the curve. A cut's new vertex depends only on its edge's two ends, so neighbouring triangles (in other
   strips too) share it: no cracks. Each of the hand's blocks is one batch of one strip, laid out alike (a code qword,
   6 constant qwords, a code qword, the two GIF tag qwords, 4 qwords a vertex, a code qword: MSCAL 0x280 in the first,
   MSCNT in the others); a new block is a copy of
   the block its triangles came from, holding up to READY_JOINT_BATCH of them as one strip (ADC 1, 1, 0 a triangle). */
#define READY_JOINT_BATCH 12 /* triangles a block (36 vertices: the hand's own strips have up to 14) */

typedef struct {
    f32 q[16]; /* position, normal, ST, colour (the words as floats; normal's and ST's w copied as words) */
} ReadyFullVertex;

typedef struct {
    ReadyFullVertex v[3]; /* in drawing order (the strip's winding undone) */
    int block;            /* the block it came from (its template) */
} ReadyJointTri;

static ReadyJointTri ready_joint_tris[READY_JOINT_MOST * 4];
static int ready_joint_count; /* the last copy's triangles drawn cut */

/* the block's vertices, or NULL when it is not laid out as the hand's blocks are */
static u8 *ready_block_vertices(u8 *block, u32 *count) {
    const u32 *w = (const u32 *)block;
    u32 qwc = w[0] & 0xFFFF, n;

    if (qwc < 11 || (qwc - 11) % 4 != 0) {
        return NULL;
    }
    n = (qwc - 11) / 4;
    if (w[4] != 0 || w[5] != 0 || w[6] != 0 || (w[7] >> 16) != 0x6C06 || (w[7] & 0xFFFF) != 0xC0A0 ||
        w[32] != 0 || w[33] != 0 || w[34] != 0 || w[35] != (0x6C000000u | ((4 * n + 2) << 16) | 0xC000u) ||
        (w[36] & 0x7FFF) != n || (w[40] & 0x7FFF) != n || w[qwc * 4] != 0 || w[qwc * 4 + 1] != 0 ||
        w[qwc * 4 + 2] != 0 || ((w[qwc * 4 + 3] >> 24) & 0x7F) < 0x14 || ((w[qwc * 4 + 3] >> 24) & 0x7F) > 0x17) {
        return NULL;
    }
    *count = n;
    return block + 176;
}

static f32 ready_joint_s(const ReadyHand *hand, const f32 *p) {
    return (p[0] - hand->knuckle[0]) * hand->way[0] + (p[1] - hand->knuckle[1]) * hand->way[1];
}

static ReadyFullVertex ready_joint_mix(const ReadyFullVertex *a, const ReadyFullVertex *b, f32 t) {
    ReadyFullVertex m = *a;
    int i;

    for (i = 0; i < 16; i++) {
        if (i == 3 || i == 7 || i == 11) {
            continue; /* (the position's w; the normal's w, ADC; the ST's w, the matrix: words, a's kept) */
        }
        m.q[i] = a->q[i] + (b->q[i] - a->q[i]) * t;
    }
    return m;
}

/* the polygon (n vertices) clipped to s >= edge (keep 1) or s <= edge (keep 0); its new vertex count */
static int ready_joint_clip(const ReadyHand *hand, const ReadyFullVertex *in, int n, ReadyFullVertex *out, f32 edge,
                            int keep_above) {
    int i, m = 0;

    for (i = 0; i < n; i++) {
        const ReadyFullVertex *a = &in[i], *b = &in[(i + 1) % n];
        f32 da = ready_joint_s(hand, a->q) - edge, db = ready_joint_s(hand, b->q) - edge;
        int ina = keep_above ? da >= 0.0f : da <= 0.0f, inb = keep_above ? db >= 0.0f : db <= 0.0f;

        if (ina) {
            out[m++] = *a;
        }
        if (ina != inb) {
            out[m++] = ready_joint_mix(a, b, da / (da - db));
        }
    }
    return m;
}

/* The joints added to the copy `blocks` (count blocks, size bytes, room for `room`): its new block count (and size),
   or -1 if they would not fit or a block is not laid out as expected (the copy then as it was: the caller starts
   again from the game's blocks) */
static int ready_joints_add(const ReadyHand *hand, u8 *blocks, int count, u32 *size, u32 room) {
    int tris = 0, b, t, added = 0;
    u32 at = 0, end = *size;
    u8 *starts[64];

    if (count > 64) {
        return -1;
    }
    for (b = 0; b < count; b++) {
        u8 *block = blocks + at;
        u32 n, k, i;
        u8 *verts;

        starts[b] = block;
        at += ((*(u32 *)block & 0xFFFF) + 1) * 16;
        if ((verts = ready_block_vertices(block, &n)) == NULL) {
            return -1;
        }
        for (k = 2; k < n; k++) {
            u32 *normal_k = (u32 *)(verts + 64 * k + 16);
            f32 lo = 1e9f, hi = -1e9f;
            int set = 0, cut = 0, c;
            ReadyJointTri *tri;

            if ((normal_k[3] >> 15) & 1) {
                continue; /* (not drawn: a strip's start) */
            }
            for (i = 0; i < 3; i++) {
                const f32 *p = (const f32 *)(verts + 64 * (k - 2 + i));
                f32 sv = ready_joint_s(hand, p);

                set |= (int)(((const u32 *)p)[11] & 0xFFFF);
                lo = sv < lo ? sv : lo;
                hi = sv > hi ? sv : hi;
            }
            for (c = 1; c <= READY_JOINT_CUTS; c++) {
                cut |= lo < READY_JOINT_STEP * (f32)c && hi > READY_JOINT_STEP * (f32)c;
            }
            if (set != 0 || !cut) {
                continue;
            }
            if (tris >= READY_JOINT_MOST) {
                return -1;
            }
            tri = &ready_joint_tris[tris++];
            tri->block = b;
            for (i = 0; i < 3; i++) {
                /* (a strip's triangle k: k - 2, k - 1, k, its first two swapped where k is odd) */
                u32 from = k - 2 + ((k & 1) ? (i == 0 ? 1 : i == 1 ? 0 : 2) : i);

                memcpy(tri->v[i].q, verts + 64 * from, 64);
            }
            normal_k[3] |= 0x8000u; /* (no longer drawn here) */
            if (k == n - 1) {
                /* (program 0x280 takes a batch's last vertex's ADC from its clipping alone, not the bit: the
                   triangle made empty instead, its last vertex, used by no other, put on the one before) */
                memcpy(verts + 64 * k, verts + 64 * (k - 1), 12);
            }
        }
    }
    /* each triangle cut at the lines: the slabs between them, each a convex polygon fanned into triangles */
    {
        int first = tris, out = tris;

        for (t = 0; t < first; t++) {
            int slab;

            for (slab = 0; slab <= READY_JOINT_CUTS; slab++) {
                ReadyFullVertex a[8], c[8];
                int n = 3, i;

                memcpy(a, ready_joint_tris[t].v, sizeof(ReadyFullVertex) * 3);
                if (slab > 0) {
                    n = ready_joint_clip(hand, a, n, c, READY_JOINT_STEP * (f32)slab, 1);
                    memcpy(a, c, sizeof(ReadyFullVertex) * (size_t)n);
                }
                if (slab < READY_JOINT_CUTS && n >= 3) {
                    n = ready_joint_clip(hand, a, n, c, READY_JOINT_STEP * (f32)(slab + 1), 0);
                    memcpy(a, c, sizeof(ReadyFullVertex) * (size_t)n);
                }
                for (i = 1; i + 1 < n; i++) {
                    if (out >= (int)(sizeof(ready_joint_tris) / sizeof(ready_joint_tris[0]))) {
                        return -1;
                    }
                    ready_joint_tris[out].block = ready_joint_tris[t].block;
                    ready_joint_tris[out].v[0] = a[0];
                    ready_joint_tris[out].v[1] = a[i];
                    ready_joint_tris[out].v[2] = a[i + 1];
                    out++;
                }
            }
        }
        /* the cut triangles written out, grouped by the block they came from */
        for (b = 0; b < count; b++) {
            int group[READY_JOINT_BATCH], g = 0;

            for (t = first; t <= out; t++) {
                if (t < out && ready_joint_tris[t].block != b) {
                    continue;
                }
                if (t < out) {
                    group[g++] = t;
                }
                if (g == READY_JOINT_BATCH || (t == out && g > 0)) {
                    u32 m = 3 * (u32)g, bytes = (4 * m + 12) * 16, j, i;
                    u8 *dst = blocks + end;
                    u32 *w = (u32 *)dst;

                    if (end + bytes > room || count + added >= 0xFFFF) {
                        return -1;
                    }
                    memcpy(dst, starts[b], 176); /* (the head, the constants, the codes, the GIF tags) */
                    w[0] = (w[0] & 0xFFFF0000u) | (4 * m + 11);
                    w[35] = 0x6C000000u | ((4 * m + 2) << 16) | 0xC000u;
                    w[36] = (w[36] & ~0x7FFFu) | m;
                    w[40] = (w[40] & ~0x7FFFu) | m;
                    for (j = 0; j < (u32)g; j++) {
                        const ReadyJointTri *tri = &ready_joint_tris[group[j]];

                        for (i = 0; i < 3; i++) {
                            /* (written so that the strip's winding at this place gives the triangle's own) */
                            u32 from = (j & 1) ? (i == 0 ? 1 : i == 1 ? 0 : 2) : i;
                            u32 *q = (u32 *)(dst + 176 + 64 * (3 * j + i));

                            memcpy(q, tri->v[from].q, 64);
                            q[7] = (q[7] & ~0x8000u) | (i < 2 ? 0x8000u : 0);
                        }
                    }
                    memset(dst + 176 + 64 * m, 0, 16);
                    ((u32 *)(dst + 176 + 64 * m))[3] = 0x17000000u; /* (MSCNT: the part's first block alone calls 0x280) */
                    end += bytes;
                    added++;
                    g = 0;
                }
            }
        }
        ready_joint_count = out - first;
    }
    *size = end;
    return count + added;
}

/* Before the arm is drawn (the setting on, a weapon with a model in hand): its hand part drawn from a curled copy of
   its blocks. The game's blocks are never written: the DMA reads a block when the frame's packets are sent, after
   WeaponReady_EndDraw, so only a copy that stays put reaches VU1. ready_curl_end puts data_addr back. */
void ready_curl_begin(ModelInstance *arm) {
    const ReadyHand *hand = NULL;
    ReadyCurl curl;
    ModelPart *part;
    u8 *blocks;
    u32 size;
    int i, count, expected;

    saved_curl_part = NULL;
    curl.angle = (ready_curl_overridden ? ready_curl_override : (f32)READY_CURL) * READY_DEG;
    if (curl.angle <= 0.0f || player_state.weapon == 0 || player_state.weapon >= READY_WEAPONS ||
        ready_frames[player_state.weapon] < 0 || arm->parts == NULL || READY_FOREARM >= arm->part_count) {
        return; /* (bare hands keep the PS2's fist) */
    }
    for (i = 0; i < (int)(sizeof(ready_hands) / sizeof(ready_hands[0])); i++) {
        if (ready_hands[i].gauntlet == loaded_arm_gauntlet) {
            hand = &ready_hands[i];
        }
    }
    part = &arm->parts[READY_FOREARM];
    if (hand == NULL || part->data_addr == 0) {
        return;
    }
    blocks = EE_PTR(u8 *, part->data_addr);
    size = ready_blocks_size(blocks, part->data_count);
    if (size != hand->bytes || size > READY_HAND_BYTES) {
        return;
    }
    ready_debug_hand_blocks(blocks, size, part->data_count);
    memcpy(ready_hand_next, blocks, size);
    curl.hand = hand;
    count = part->data_count;
    expected = hand->vertices;
    if (ready_joints_on) {
        u32 joined = size;
        int joined_count = ready_joints_add(hand, ready_hand_next, count, &joined, READY_HAND_BYTES);

        ready_debug_hand_joints(joined_count, count, joined, ready_joint_count);
        if (joined_count > count) {
            size = joined;
            expected += 3 * ready_joint_count;
            count = joined_count;
        } else if (joined_count < 0) {
            memcpy(ready_hand_next, blocks, size); /* (as in round 2: no joints) */
        }
    }
    if (ready_walk_vertices(ready_hand_next, count, ready_curl_vertex, &curl) != expected) {
        return;
    }
    ready_debug_hand_drawn(ready_hand_next, count);
    if (ready_hand_current < 0 || ready_hand_size != size ||
        memcmp(ready_hand_copies[ready_hand_current], ready_hand_next, size) != 0) {
        ready_hand_current = ready_hand_current == 0 ? 1 : 0;
        memcpy(ready_hand_copies[ready_hand_current], ready_hand_next, size);
        ready_hand_size = size;
    }
    saved_curl_part = part;
    saved_curl_addr = (u32)part->data_addr;
    saved_curl_count = (u16)part->data_count;
    part->data_addr = EE_WORD(ready_hand_copies[ready_hand_current]);
    part->data_count = count;
}

/* After the arm is drawn (WeaponReady_EndDraw): the hand part drawn from the game's own blocks again. */
void ready_curl_end(void) {
    if (saved_curl_part != NULL) {
        saved_curl_part->data_addr = saved_curl_addr;
        saved_curl_part->data_count = saved_curl_count;
        saved_curl_part = NULL;
    }
}
