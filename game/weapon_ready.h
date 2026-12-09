/* weapon_ready.h: PC-only. What the files of "Weapon in Hand" share: game/weapon_ready.c (the feature),
   game/weapon_ready_hand.c (the fingers curled round the weapon), game/weapon_ready_debug.c (switches for tests and
   logs). Not for the rest of the game, which calls only WeaponReady_Update, WeaponReady_BeginDraw and
   WeaponReady_EndDraw (declared in patches/game/player.patch). */
#ifndef GAME_WEAPON_READY_H
#define GAME_WEAPON_READY_H

#include "common.h"
#include "model/model.h"

#define READY_WEAPONS 70           /* weapon_defs' rows */
#define READY_SWING 0              /* the swing's (or shot's) motion: the ready frame is one of its frames */
#define READY_FOREARM 3            /* the hand's part in the weapons' skeleton (0 root, 1 upper arm, 2 forearm, 3 the
                                      hand: the arm's model has the hand on it; 4 the weapon), turned at the wrist */
#define READY_ELBOW 2              /* the forearm's part (the arm's model: the sleeve), turned at the elbow */
#define READY_DEG 0.017453292f     /* radians in a degree */

/* ---- weapon_ready.c ---- */
extern s16 ready_frames[READY_WEAPONS]; /* each weapon's ready frame, by weapon_defs row: -1 not drawn at rest */
extern f32 ready_raise;                 /* 0 below the picture to 1 at the ready pose */
extern int ready_blend;                 /* a swing is easing out of the ready pose */
extern f32 ready_drop;                  /* how far down it goes lowered */
extern f32 ready_sway[3];               /* this game frame's bob */
int ready_in_play(void);
f32 ready_ease(f32 t);
int ready_frame_count(ModelInstance *model, int motion);
void ready_pose_frame(ModelInstance *model, int motion, int frame);
void ready_place(ModelInstance *model, const f32 *shift);
void ready_build(ModelInstance *model, const f32 *wrist, const f32 *elbow, f32 scale);
int ready_anchor_point(ModelInstance *model, int index, f32 *local);
void ready_model_point(ModelInstance *model, const f32 *local, f32 *world);

/* ---- weapon_ready_hand.c ---- */
/* A vertex of a part's data blocks, as program 0x280 reads it (port/platform/vu1_hle_280.c): the block's own words. */
typedef struct {
    u32 *position; /* x, y, z: floats in the part's space (set 0) or its parent's */
    u32 *normal;   /* x, y, z: floats; w's low 16 bits are the strip's ADC, left alone */
    u32 set;       /* ST's w, low 16 bits: 0 the part's own matrix, else its parent's (two-matrix rigid skinning) */
    u32 index;     /* k: its place in the batch's strip */
    u32 count;     /* n: the batch's vertices */
    u32 type;      /* the GIF tag's PRIM type (3 triangles, 4 a strip, 5 a fan) */
} ReadyVertex;

typedef void (*ReadyVertexFn)(ReadyVertex *vertex, void *context);

void ready_hand_read_options(void);
int ready_walk_vertices(u8 *blocks, int count, ReadyVertexFn fn, void *context);
u32 ready_blocks_size(const u8 *blocks, int count);
void ready_curl_begin(ModelInstance *arm);
void ready_curl_end(void);

/* ---- weapon_ready_debug.c: each does nothing without its KF4_READY_* switch ---- */
extern int ready_sweep_frame; /* KF4_READY_SWEEP: the swing's frame shown, sweeping (-1 not sweeping) */
void ready_debug_read_options(void);
void ready_debug_frame_start(int step);
void ready_debug_frame(int step);
void ready_debug_posed(ModelInstance *held, ModelInstance *arm, int count, int step, int frame, const f32 *shift,
                       int swing_frame);
void ready_debug_hand_blocks(const u8 *blocks, u32 size, int count);
void ready_debug_hand_joints(int joined_count, int count, u32 joined, int cut);
void ready_debug_hand_drawn(u8 *blocks, int count);

#endif
