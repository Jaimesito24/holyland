/* weapon_ready.c: PC-only. "Weapon in Hand" (settings.json's mods.weapon_ready, port_weapon_ready(); on by default):
   the right arm and the held weapon stay in view at the lower right, held ready, as in later first-person games. On
   the PS2 they are drawn only while the weapon is in use (PlayerState.item_action_step not 0: a swing, a shot, a
   drawn bow); at rest nothing shows, and a swing's motion starts and ends below the picture.

   The game's own models (player/held_weapon.c: the equipped weapon's item_arm model with its motions, and the
   gauntlets' arm, which copies the weapon's pose) are drawn at rest too, posed at one frame of the weapon's swing
   (its "ready frame", chosen per weapon from where its blade lands on the screen: KF4_READY_SURVEY below), the
   one-handed weapons' forearm and hand turned at the elbow and wrist (leaning right from a fist at the bottom edge),
   and moved by a shift in the eye's frame. Only the drawing changes: WeaponReady_BeginDraw poses and places the two
   models just before Player_DrawArm draws them, and WeaponReady_EndDraw puts back every byte it changed (the parts,
   the model matrices, the weapon's motion channel), so what the game reads (the swing's frames and hits, a shot's
   aim, the bone points, item_action_step) is exactly the PS2's, setting on or off.

   - A swing starts from the ready pose: over its first game frames (READY_BLEND_FRAMES) the drawn pose goes from the
     ready pose to the game's own pose of the swing, part by part, and the shift eases out; from then on the game's
     own pose. The game's timing and hit frames are untouched.
   - After a swing (or a shot), and whenever it comes back into view, the weapon rises from below the picture into
     the ready pose (from as far down as it needs to be out of sight: ready_drop_needed); it is lowered out of view in cutscenes, conversations and scripts (the player has no control),
     on ladders, in the cinematic camera's flight and at death.
   - While walking and running it bobs with the game's strides: side to side, dipping in the middle (KF4_READY_BOB).
   - Whenever the arm is drawn with a weapon (at rest and in swings), the fingers are curled round the weapon: the hand
     is one rigid part with no finger joints, so a copy of its mesh with the fingers bent is drawn instead of the
     game's (ready_curl_begin; the game's own blocks are never written), cut across the fingers so that they bend at
     joints along a curve (ready_joints_add) and lengthened. Only for the hands measured (ready_hands). All in
     weapon_ready_hand.c.

   With the setting off nothing here runs and the pictures are the PS2's. Bare hands are not shown at rest.

   The files: this one (the poses, the raise and lowering, the bob, placing the models and putting them back),
   weapon_ready_hand.c (the fingers), weapon_ready_debug.c (tests and logs: nothing in it acts without its switch) and
   weapon_ready.h (what the three share). The switches (KF4_READY_*, for tuning and tests) are listed where they are
   read: ready_read_options below, ready_hand_read_options and ready_debug_read_options. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libvu0.h>

#include "common.h"
#include "core/game.h"
#include "model/model.h"
#include "player/player.h"
#include "port/cinematic.h"
#include "port/platform.h"
#include "weapon_ready.h"

void ModelMotion_Step(void *);
void ModelMatrix_BuildPartLocal(ModelInstance *, ModelPart *, ModelPart *);
void Model_MultiplyChildMatrices(ModelPart *);
void Vector_Copy(void *, void *);
void Vector_Add(void *, void *, void *);
float PlayerBody_LookDownLimit(void); /* (game/player_body.c: the game's 1.012291 with the body off) */

extern PlayerState player_state;
extern GameStatus game_status;
extern CameraState camera_state;
extern ModelInstance held_item_model;
extern f32 held_item_offsets[4];
extern f32 identity_matrix[16];
extern f32 world_screen_matrix[16];

#define READY_MAX_PARTS 64         /* parts saved for each model (the weapons have far fewer) */
#define READY_BLEND_FRAMES 4.0f    /* game frames a swing takes to go from the ready pose to its own */
#define READY_RAISE_FRAMES 8.0f    /* game frames to bring the weapon up from below the picture */
#define READY_LOWER_FRAMES 6.0f    /* and to take it down out of view */
#define READY_DROP 100.0f          /* lowered: at least this far down in the eye's frame, below the picture (and
                                      further when the weapon needs it: ready_drop_needed) */
#define READY_DROP_EDGE 256.0f     /* (below the picture's bottom edge, 224 from the middle, with room for the mesh
                                      past the points measured) */
#define READY_BOB_X 1.6f           /* the walking bob at a full walk, eye's frame: side to side, a step each way */
#define READY_BOB_Y 2.6f           /* and down as it passes the middle (the user: "it just stays still", 2026-12-02) */
#define READY_BOB_RUN 1.5f         /* the bob this much bigger running */
#define READY_FULL_WALK 12.0f      /* world units a game frame at a full walk */
#define READY_STRIDE_LENGTH 0x1400 /* the game's stride (player_update.c's STRIDE_LENGTH) */
#define READY_HIP_LIMIT 1.0122910f /* the game's: looking up, the arm's pitch stops here (held_weapon.c) */

/* The ready poses, one per swing the weapons share (19 swings among weapon_defs' 63 rows with a model): the frame of
   the swing and the shift. Chosen headless (PLAN 7.8) from where each frame's pixels land (frame dumps against the
   setting off) and where the blade's two points land: the weapon in the lower right quarter, nothing in the middle
   of the picture, coming in from the bottom or right edge (so the arm never ends in mid-air), the blade upright where
   the swing has such a frame, a few percent of the picture. The one-handed row is turned at the elbow and the wrist
   as well, after the user's reference picture (PLAN 7.8 round 5, 2026-12-09: the weapon leaning right from a fist at
   the bottom edge, seen from behind the wrist, no forearm in view), its angles solved offline on frame 27's skeleton
   at 16:10, the user's screen (tools/arm_pose.py --aim 30,0,-75,0,0.61,0.97,55 --forearm -0.1,-0.9,0.4: the weapon 30
   degrees right of upright and its top neither toward nor away, the fist seen from 75 degrees round from its fingers
   toward its wrist, the grip at 0.61, 0.97 of the picture and 55 ahead, the forearm rising from below). Frame 27 (the
   swing's follow-through) hangs the upper arm down, so the fist comes that close with every part of both arms still
   in front of the eye (frame 15's upper arm points ahead: the shoulder and the left arm went behind it). */
typedef struct {
    s16 frame;
    s8 shift[3];        /* x right, y down, z ahead, eye's frame */
    s16 wrist[3];       /* degrees the hand turns at the wrist, about its own x, y (its length: a roll), z (ready_turn) */
    s16 elbow[3];       /* and the forearm at the elbow, hand and weapon with it */
    s8 weapons[20];     /* weapon_defs rows, ended by -1 */
} ReadyPose;

/* (bare hands, row 0, are not shown at rest, as on the PS2: the user's choice, 2026-11-28) */
static const ReadyPose ready_poses[] = {
    {27, {5, -2, 7}, {-12, 17, 18}, {-153, -3, -24},
     {1, 2, 5, 6, 7, 11, 12, 13, 36, 37, 39, 41, 43, 47, 48, 49, 50, 51, -1}},     /* one-handed */
    {31, {20, 8, 0}, {0, 0, 0}, {0, 0, 0}, {3, 4, -1}},
    {20, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {8, 9, 10, 38, -1}},                     /* thrusting */
    {24, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {14, 15, 16, 17, 18, -1}},
    {7, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {19, 20, 21, 22, 23, -1}},
    {21, {20, 12, 0}, {0, 0, 0}, {0, 0, 0}, {24, 25, 26, -1}},
    {21, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {27, 28, 29, -1}},
    {18, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {30, -1}},
    {5, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {31, 32, -1}},
    {19, {10, 10, 0}, {0, 0, 0}, {0, 0, 0}, {33, 34, 35, -1}},
    {31, {20, 8, 0}, {0, 0, 0}, {0, 0, 0}, {40, -1}},
    {10, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {42, -1}},
    {11, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {44, -1}},
    {16, {12, 8, 0}, {0, 0, 0}, {0, 0, 0}, {45, 46, -1}},
    {6, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {52, 53, 54, 55, 56, -1}},
    {14, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {57, 58, 59, 62, -1}},                   /* bows */
    {15, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {60, 61, -1}},                           /* crossbows */
};

/* each weapon's ready frame and shift, by weapon_defs row (from ready_poses): frame -1 not drawn at rest */
s16 ready_frames[READY_WEAPONS];
static f32 ready_shifts[READY_WEAPONS][3];
static f32 ready_wrists[READY_WEAPONS][3];      /* radians */
static f32 ready_elbows[READY_WEAPONS][3];      /* radians */
static int ready_frames_set;
static f32 ready_shift_override[3];             /* KF4_READY_SHIFT */
static int ready_shift_overridden;
static f32 ready_wrist_override[3];             /* KF4_READY_WRIST (KF4_READY_ROLL: its y alone), radians */
static int ready_wrist_overridden;
static f32 ready_elbow_override[3];             /* KF4_READY_ELBOW, radians */
static int ready_elbow_overridden;
static int ready_frame_override = -1;           /* KF4_READY_FRAME */

/* the state, a game frame at a time (WeaponReady_Update) */
f32 ready_raise;                 /* 0 below the picture to 1 at the ready pose */
f32 ready_drop = READY_DROP;     /* how far down it goes lowered (ready_drop_needed, at the last draw at rest) */
static int ready_last_step = -1; /* item_action_step the game frame before */
static int ready_last_weapon = -1;
int ready_blend;                 /* a swing is easing out of the ready pose */
static int ready_blend_frames;   /* game frames since it started */
static f32 ready_from[3];        /* the shift it started from */
static f32 ready_walk;           /* 0 standing to 1 at a full walk: the bob's size */
static f32 ready_run;            /* 0 walking to 1 running: the bob's size too */
static f32 ready_cycle;          /* the walk cycle, two of the game's strides (one a footstep): 0 to 4 pi */
static int ready_last_stride = -1; /* the game's stride_phase the frame before */
static f32 ready_bob_scale = 1.0f; /* KF4_READY_BOB: the bob's size (1 as chosen, 0 none) */
f32 ready_sway[3];               /* this game frame's bob */
static f32 ready_last[2];        /* the player's x and z the frame before */

/* what WeaponReady_BeginDraw changed, put back by WeaponReady_EndDraw */
static ModelInstance *saved_held;
static ModelInstance *saved_arm;
static int saved_held_count;
static int saved_arm_count;
static ModelPart saved_held_parts[READY_MAX_PARTS];
static ModelPart saved_arm_parts[READY_MAX_PARTS];
static char saved_held_matrix[0x40] __attribute__((aligned(16)));
static char saved_arm_matrix[0x40] __attribute__((aligned(16)));
static Vector4 saved_held_rotation;
static Vector4 saved_arm_rotation;
static ModelChannel saved_channel;

/* Each weapon's pose from ready_poses, and the switches, read once (environment variables, for trying poses without
   a rebuild; each applies to every weapon):
   - KF4_READY_FRAME=N: one ready frame.
   - KF4_READY_SHIFT=x,y,z: one shift (eye's frame: x right, y down, z ahead).
   - KF4_READY_WRIST=x,y,z and KF4_READY_ELBOW=x,y,z: degrees, one turn of the hand at the wrist and of the forearm at
     the elbow, about the part's own axes; KF4_READY_ROLL=degrees: the wrist's y alone, a roll.
   - KF4_READY_BOB=scale: the walking bob's size (1 as chosen, 0 none).
   The fingers' switches: ready_hand_read_options (weapon_ready_hand.c); the tests' and logs': ready_debug_read_options
   (weapon_ready_debug.c). */
static void ready_read_options(void) {
    const char *text;
    int i;

    if (ready_frames_set) {
        return;
    }
    ready_frames_set = TRUE;
    for (i = 0; i < READY_WEAPONS; i++) {
        ready_frames[i] = -1;
    }
    for (i = 0; i < (int)(sizeof(ready_poses) / sizeof(ready_poses[0])); i++) {
        const s8 *weapon;

        for (weapon = ready_poses[i].weapons; *weapon >= 0; weapon++) {
            int k;

            ready_frames[*weapon] = ready_poses[i].frame;
            for (k = 0; k < 3; k++) {
                ready_shifts[*weapon][k] = ready_poses[i].shift[k];
                ready_wrists[*weapon][k] = (f32)ready_poses[i].wrist[k] * READY_DEG;
                ready_elbows[*weapon][k] = (f32)ready_poses[i].elbow[k] * READY_DEG;
            }
        }
    }
    ready_hand_read_options();
    if ((text = getenv("KF4_READY_BOB")) != NULL) {
        ready_bob_scale = (f32)atof(text);
    }
    if ((text = getenv("KF4_READY_ROLL")) != NULL) {
        ready_wrist_override[1] = (f32)atof(text) * READY_DEG;
        ready_wrist_overridden = TRUE;
    }
    for (i = 0; i < 2; i++) {
        f32 angles[3];
        f32 *to = i ? ready_elbow_override : ready_wrist_override;

        if ((text = getenv(i ? "KF4_READY_ELBOW" : "KF4_READY_WRIST")) != NULL &&
            sscanf(text, "%f,%f,%f", &angles[0], &angles[1], &angles[2]) == 3) {
            to[0] = angles[0] * READY_DEG;
            to[1] = angles[1] * READY_DEG;
            to[2] = angles[2] * READY_DEG;
            *(i ? &ready_elbow_overridden : &ready_wrist_overridden) = TRUE;
        }
    }
    if ((text = getenv("KF4_READY_FRAME")) != NULL && atoi(text) >= 0) {
        ready_frame_override = atoi(text);
    }
    if ((text = getenv("KF4_READY_SHIFT")) != NULL &&
        sscanf(text, "%f,%f,%f", &ready_shift_override[0], &ready_shift_override[1], &ready_shift_override[2]) == 3) {
        ready_shift_overridden = TRUE;
    }
    ready_debug_read_options();
}

static int ready_frame_of(int weapon) {
    if (ready_sweep_frame >= 0) {
        return ready_sweep_frame;
    }
    if (ready_frame_override >= 0) {
        return ready_frame_override;
    }
    return weapon >= 0 && weapon < READY_WEAPONS ? ready_frames[weapon] : -1;
}

/* the frame count of one of the model's motions */
int ready_frame_count(ModelInstance *model, int motion) {
    ModelChannel *channel = MODEL_CHANNEL(model);

    if (channel == NULL || motion >= channel->limit || channel->tables[motion] == NULL) {
        return 0;
    }
    return ((ModelTableHeader *)channel->tables[motion] - 1)->frame_count;
}

/* an angle's difference brought within half a turn */
static f32 ready_wrap(f32 angle) {
    while (angle > 3.1415927f) {
        angle -= 6.2831853f;
    }
    while (angle < -3.1415927f) {
        angle += 6.2831853f;
    }
    return angle;
}

/* smoothstep: 0 to 1, flat at both ends */
f32 ready_ease(f32 t) {
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return t * t * (3.0f - 2.0f * t);
}

/* Poses the model's parts at one frame of one motion, as ModelMotion_Step does (it moves the channel on: the
   caller puts the channel back). */
void ready_pose_frame(ModelInstance *model, int motion, int frame) {
    ModelChannel *channel = MODEL_CHANNEL(model);
    int i;

    channel->motion_index = motion;
    channel->frame = (s16)frame;
    channel->frame_fixed = frame << 8;
    channel->blend_left = 0;
    for (i = 0; i < model->part_count; i++) {
        model->parts[i].level = 0;
    }
    ModelMotion_Step(model);
}

/* The held item's matrix as Player_UpdateArmModels builds it, with a shift added to its offsets (eye's frame). */
void ready_place(ModelInstance *model, const f32 *shift) {
    f32 matrix[16] __attribute__((aligned(16)));
    f32 offsets[4] __attribute__((aligned(16)));
    f32 position[4] __attribute__((aligned(16)));
    f32 pitch;
    f32 limit = PlayerBody_LookDownLimit();

    offsets[0] = held_item_offsets[0] + shift[0];
    offsets[1] = held_item_offsets[1] + shift[1];
    offsets[2] = held_item_offsets[2] + shift[2];
    offsets[3] = held_item_offsets[3];
    sceVu0RotMatrixY(matrix, identity_matrix, 3.1415927f);
    sceVu0TransMatrix(matrix, matrix, offsets);
    pitch = player_state.rotation.x - player_state.view_tilt_pitch;
    if (pitch > READY_HIP_LIMIT) {
        pitch = READY_HIP_LIMIT;
    } else if (pitch < -limit) {
        pitch = -limit;
    }
    sceVu0RotMatrixX(matrix, matrix, pitch);
    sceVu0RotMatrixY(matrix, matrix, player_state.rotation.y);
    Vector_Copy(position, &player_state);
    position[1] = position[1] - 220.0f + player_state.head_bob_offset + player_state.landing_dip_offset;
    Vector_Add(position, position, camera_state.script_shake_offset);
    Vector_Add(position, position, camera_state.entity_shake_offset);
    position[1] += camera_state.height_offset;
    sceVu0TransMatrix((f32 *)model->model_matrix, matrix, position);
    Vector_Copy(&model->rotation, &player_state.rotation);
}

/* A part's local matrix times turns about its own x, then y (its bone's way), then z: by `scale` times the angles
   (radians), so the part, and its children with it, turns at its joint. */
static void ready_turn(f32 *m, const f32 *angles, f32 scale) {
    int axis, i;

    for (axis = 0; axis < 3; axis++) {
        /* the two columns the turn mixes: about x, y and z; z, x and y */
        f32 *a = m + 4 * ((axis + 1) % 3);
        f32 *b = m + 4 * ((axis + 2) % 3);
        f32 c = cosf(angles[axis] * scale), s = sinf(angles[axis] * scale);

        if (angles[axis] == 0.0f || scale == 0.0f) {
            continue;
        }
        for (i = 0; i < 3; i++) {
            f32 x = a[i];
            f32 y = b[i];

            a[i] = c * x + s * y;
            b[i] = c * y - s * x;
        }
    }
}

/* The parts' matrices from their pose, as Player_UpdateArmModels builds them; the forearm turned at the elbow and the
   hand at the wrist first (by `scale` times the angles, radians: the weapon, on the hand's child part, turns with
   them). */
void ready_build(ModelInstance *model, const f32 *wrist, const f32 *elbow, f32 scale) {
    ModelPart *part;
    int i;

    for (i = 0, part = model->parts; i < model->part_count; i++, part++) {
        ModelMatrix_BuildPartLocal(model, part, part);
    }
    if (READY_FOREARM < model->part_count) {
        ready_turn((f32 *)model->parts[READY_ELBOW].matrix, elbow, scale);
        ready_turn((f32 *)model->parts[READY_FOREARM].matrix, wrist, scale);
    }
    if (model->model_flags & 1) {
        for (i = 0, part = model->parts; i < model->part_count; i++, part++) {
            Model_MultiplyChildMatrices(part);
        }
    }
}

/* The arm takes the weapon's pose and place, as in Player_UpdateArmModels (which copies the larger part count). */
static void ready_copy_to_arm(ModelInstance *held, ModelInstance *arm, int count) {
    ModelPart *part = held->parts;
    ModelPart *arm_part = arm->parts;
    int i;

    Vector_Copy(&arm->rotation, &player_state.rotation);
    *(ModelMatrix *)arm->model_matrix = *(ModelMatrix *)held->model_matrix;
    for (i = 0; i < count; i++, part++, arm_part++) {
        Vector_Copy(arm_part->position, part->position);
        Vector_Copy(&arm_part->rotation_x, &part->rotation_x);
        Vector_Copy(arm_part->scale, part->scale);
        *(ModelMatrix *)arm_part->matrix = *(ModelMatrix *)part->matrix;
    }
}

/* A point of the model anchored to a part (its bone anchor `index`: 0 the blade's base, 1 its tip) in the model's
   space, as Model_UpdateSkinnedBonePoints places it, without writing the model's bone positions: 0 if it has none. */
int ready_anchor_point(ModelInstance *model, int index, f32 *local) {
    BoneAnchor *anchor = model->bone_anchors != NULL ? &model->bone_anchors[index] : NULL;
    f32 *p;
    int i;

    if (anchor == NULL || anchor->bone == 0xFF || anchor->bone >= model->part_count) {
        return 0;
    }
    p = (f32 *)model->parts[anchor->bone].matrix;
    for (i = 0; i < 3; i++) {
        local[i] = p[0 + i] * anchor->offset[0] + p[4 + i] * anchor->offset[1] + p[8 + i] * anchor->offset[2] + p[12 + i];
    }
    return 1;
}

/* A point of the model's space in the world, by its model matrix. */
void ready_model_point(ModelInstance *model, const f32 *local, f32 *world) {
    f32 *m = (f32 *)model->model_matrix;
    int i;

    for (i = 0; i < 3; i++) {
        world[i] = m[0 + i] * local[0] + m[4 + i] * local[1] + m[8 + i] * local[2] + m[12 + i];
    }
}

/* How far down (eye's frame) the posed and placed model must go for the picture not to show it: the blade's two
   points and every joint below the bottom edge with some room (by the frame before's camera) in every picture it is
   drawn lowered, the last going down (raise 1 / READY_LOWER_FRAMES) the highest; and at least READY_DROP. Long weapons
   held upright need much more than a club. */
static f32 ready_drop_needed(ModelInstance *model) {
    f32 *s = world_screen_matrix;
    f32 *m = (f32 *)model->model_matrix;
    f32 edge = 2048.0f + READY_DROP_EDGE;
    f32 need = READY_DROP;
    /* the drop's way: the model matrix's y column, the eye's down (ready_place); a point's screen y and w per unit */
    f32 b = s[1] * m[4] + s[5] * m[5] + s[9] * m[6];
    f32 e = s[3] * m[4] + s[7] * m[5] + s[11] * m[6];
    int k;

    for (k = -2; k < model->part_count; k++) {
        f32 local[3], world[3];
        f32 a, c, d;
        f32 *p;

        if (k < 0) {
            if (!ready_anchor_point(model, k + 2, local)) {
                continue;
            }
        } else {
            p = (f32 *)model->parts[k].matrix;
            local[0] = p[12];
            local[1] = p[13];
            local[2] = p[14];
        }
        ready_model_point(model, local, world);
        a = s[1] * world[0] + s[5] * world[1] + s[9] * world[2] + s[13];
        c = s[3] * world[0] + s[7] * world[1] + s[11] * world[2] + s[15];
        /* (a + d b) / (c + d e) >= edge, with w (c + d e) > 0: d (b - edge e) >= edge c - a */
        if (c <= 0.0f || b - edge * e <= 0.0f) {
            continue;
        }
        d = (edge * c - a) / (b - edge * e) / (1.0f - ready_ease(1.0f / READY_LOWER_FRAMES));
        need = d > need ? d : need;
    }
    return need;
}

/* Whether the player is in play, with the weapon in hand: lowered out of view otherwise. */
int ready_in_play(void) {
    return game_status.player_control != 0 && !(game_status.update_hold_flags & 1) && player_state.death_timer == 0 &&
           game_status.camera_mode == 0 && !port_cinematic_flying() && !PLAYER_STATUS_BITS(&player_state)->bit36;
}

/* the shift the weapon is drawn at, at rest */
static void ready_rest_shift(f32 *shift) {
    f32 down = ready_drop * (1.0f - ready_ease(ready_raise));
    int weapon = player_state.weapon < READY_WEAPONS ? player_state.weapon : 0;
    int i;

    for (i = 0; i < 3; i++) {
        shift[i] = (ready_shift_overridden ? ready_shift_override[i] : ready_shifts[weapon][i]) + ready_sway[i];
    }
    shift[1] += down;
}

/* Each game frame, after Player_UpdateArmModels: the raise, the swing's start and end, the sway. */
void WeaponReady_Update(void) {
    int step = player_state.item_action_step;
    f32 moved[2];
    f32 distance;
    f32 target;
    f32 phase;

    ready_read_options();
    ready_debug_frame_start(step); /* (KF4_READY_WEAPON, KF4_READY_LOG: setting on or off) */
    if (!port_weapon_ready()) {
        ready_raise = 0.0f;
        ready_blend = FALSE;
        ready_last_step = -1;
        return;
    }
    ready_debug_frame(step); /* (KF4_READY_SURVEY, KF4_READY_SWEEP) */
    if (game_status.paused) {
        return;
    }
    moved[0] = player_state.position.x - ready_last[0];
    moved[1] = player_state.position.z - ready_last[1];
    ready_last[0] = player_state.position.x;
    ready_last[1] = player_state.position.z;
    distance = sqrtf(moved[0] * moved[0] + moved[1] * moved[1]);
    if (player_state.weapon != ready_last_weapon) {
        ready_last_weapon = player_state.weapon;
        ready_raise = 0.0f; /* (a new weapon comes up from below) */
    }
    if (step != 0 && ready_last_step == 0) {
        /* a swing or a shot starts: it eases out of where the weapon was held */
        ready_blend = ready_raise > 0.0f && ready_frame_of(player_state.weapon) > 0;
        ready_blend_frames = 0;
        ready_rest_shift(ready_from);
    } else if (step == 0 && ready_last_step > 0) {
        ready_raise = 0.0f; /* (it ended below the picture: back up from there) */
        ready_blend = FALSE;
    } else if (ready_blend && ++ready_blend_frames >= READY_BLEND_FRAMES) {
        ready_blend = FALSE; /* (the game's own pose from here) */
    }
    target = step == 0 && ready_in_play() ? 1.0f : 0.0f;
    if (ready_raise < target) {
        ready_raise = ready_raise + 1.0f / READY_RAISE_FRAMES < target ? ready_raise + 1.0f / READY_RAISE_FRAMES
                                                                      : target;
    } else if (ready_raise > target) {
        ready_raise = ready_raise - 1.0f / READY_LOWER_FRAMES > target ? ready_raise - 1.0f / READY_LOWER_FRAMES
                                                                      : target;
    }
    /* the bob with the game's strides while walking: side to side a step each way, lowest as it passes the middle and
       up at each side (a pendulum's U, as first-person games swing a weapon), so the hand moves on the screen (placed
       at the eye, the game's head bob moves it with the view) */
    target = distance < 60.0f ? distance / READY_FULL_WALK : 0.0f;
    target = target > 1.0f ? 1.0f : target;
    ready_walk += (target - ready_walk) * 0.2f;
    ready_run += ((PLAYER_STATUS_BITS(&player_state)->bit35 ? 1.0f : 0.0f) - ready_run) * 0.2f;
    if (ready_last_stride >= 0) {
        int stepped = player_state.stride_phase - ready_last_stride;

        if (stepped < 0) {
            stepped += READY_STRIDE_LENGTH; /* (a stride ended: from 0 again) */
        }
        if (stepped < READY_STRIDE_LENGTH / 2) {
            ready_cycle = fmodf(ready_cycle + (f32)stepped / READY_STRIDE_LENGTH * 6.2831853f, 12.566371f);
        }
    }
    ready_last_stride = player_state.stride_phase;
    phase = ready_bob_scale * ready_walk * (1.0f + (READY_BOB_RUN - 1.0f) * ready_run);
    ready_sway[0] = READY_BOB_X * phase * cosf(0.5f * ready_cycle);
    ready_sway[1] = READY_BOB_Y * phase * 0.5f * (1.0f - cosf(ready_cycle));
    ready_sway[2] = 0.0f;
    ready_last_step = step;
}

/* The two models posed and placed at the ready pose (at rest, or easing into a swing): 1 if it did, else 0. */
static int ready_begin_pose(ModelInstance *held, ModelInstance *arm) {
    int step = player_state.item_action_step;
    int frame = ready_frame_of(player_state.weapon);
    f32 shift[3];
    f32 t;
    int count;
    int i;

    saved_held = NULL;
    if (!port_weapon_ready() || held->part_count == 0 || held->parts == NULL || MODEL_CHANNEL(held) == NULL ||
        !MODEL_UNK100_BITS(held)->has_motion || frame < 0 || frame > ready_frame_count(held, READY_SWING)) {
        return 0;
    }
    if (step == 0) {
        if (ready_raise <= 0.0f) {
            return 0;
        }
        ready_rest_shift(shift);
        t = 0.0f;
    } else {
        if (!ready_blend) {
            return 0;
        }
        t = ready_ease((f32)ready_blend_frames / READY_BLEND_FRAMES); /* (0: the ready pose, 1: the game's) */
        for (i = 0; i < 3; i++) {
            shift[i] = ready_from[i] * (1.0f - t);
        }
    }
    count = held->part_count > arm->part_count ? held->part_count : arm->part_count;
    if (count > READY_MAX_PARTS || arm->parts == NULL) {
        return 0;
    }
    saved_held = held;
    saved_arm = arm;
    saved_held_count = held->part_count;
    saved_arm_count = count;
    memcpy(saved_held_parts, held->parts, sizeof(ModelPart) * saved_held_count);
    memcpy(saved_arm_parts, arm->parts, sizeof(ModelPart) * saved_arm_count);
    memcpy(saved_held_matrix, held->model_matrix, sizeof(saved_held_matrix));
    memcpy(saved_arm_matrix, arm->model_matrix, sizeof(saved_arm_matrix));
    saved_held_rotation = held->rotation;
    saved_arm_rotation = arm->rotation;
    saved_channel = *MODEL_CHANNEL(held);

    ready_pose_frame(held, READY_SWING, frame);
    if (t > 0.0f) {
        /* easing into the swing: from the ready pose toward the game's pose of this frame (saved above) */
        for (i = 0; i < saved_held_count; i++) {
            ModelPart *part = &held->parts[i];
            ModelPart *game = &saved_held_parts[i];
            int k;

            for (k = 0; k < 3; k++) {
                part->position[k] += (game->position[k] - part->position[k]) * t;
                part->scale[k] += (game->scale[k] - part->scale[k]) * t;
            }
            part->rotation_x += ready_wrap(game->rotation_x - part->rotation_x) * t;
            part->rotation_y += ready_wrap(game->rotation_y - part->rotation_y) * t;
            part->rotation_z += ready_wrap(game->rotation_z - part->rotation_z) * t;
        }
    }
    ready_build(held, ready_wrist_overridden ? ready_wrist_override : ready_wrists[player_state.weapon],
                ready_elbow_overridden ? ready_elbow_override : ready_elbows[player_state.weapon], 1.0f - t);
    if (step == 0) {
        /* how far it must go down to be out of the picture, measured at the pose without the lowering */
        f32 lowered = 1.0f - ready_ease(ready_raise);

        shift[1] -= ready_drop * lowered;
        ready_place(held, shift);
        ready_drop = ready_drop_needed(held);
        shift[1] += ready_drop * lowered;
    }
    ready_place(held, shift);
    ready_copy_to_arm(held, arm, count);
    ready_debug_posed(held, arm, count, step, frame, shift, saved_channel.frame);
    return 1;
}

/* Before Player_DrawArm draws: poses and places the two models at the ready pose (at rest, or easing into a swing);
   1 if it did (they are to be drawn, and WeaponReady_EndDraw puts them back), else 0 (the game's own state). Whenever
   the arm is drawn with the setting on, its fingers are curled round the weapon (ready_curl_begin). */
int WeaponReady_BeginDraw(ModelInstance *held, ModelInstance *arm) {
    int ready = ready_begin_pose(held, arm);

    if (port_weapon_ready() && (ready || player_state.item_action_step != 0)) {
        ready_curl_begin(arm);
    }
    return ready;
}

/* After Player_DrawArm drew: the two models back as the game left them. */
void WeaponReady_EndDraw(void) {
    ready_curl_end();
    if (saved_held == NULL) {
        return;
    }
    memcpy(saved_held->parts, saved_held_parts, sizeof(ModelPart) * saved_held_count);
    memcpy(saved_arm->parts, saved_arm_parts, sizeof(ModelPart) * saved_arm_count);
    memcpy(saved_held->model_matrix, saved_held_matrix, sizeof(saved_held_matrix));
    memcpy(saved_arm->model_matrix, saved_arm_matrix, sizeof(saved_arm_matrix));
    saved_held->rotation = saved_held_rotation;
    saved_arm->rotation = saved_arm_rotation;
    *MODEL_CHANNEL(saved_held) = saved_channel;
    saved_held = NULL;
}
