/* player_body.c: PC-only. "Body When Looking Down" (settings.json's mods.player_body, port_player_body(); off by
   default): legs and feet under the player, seen when looking down. The game has no model of the player's body
   (first person draws an arm and the held item), so the body is borrowed: the Expedition Archer's (chr/c0092.chr),
   with everything from the pelvis up hidden.

   - Loaded once, on the first game frame with the setting on, from KF4.DAT into a buffer of its own (the program's
     data has EE addresses, port/platform/ee_address.c, so no game RAM is taken), and set up as Entity_TryActivate
     sets up a character: Model_SetUpSkinned, ModelMotion_LoadFile, its textures.
   - Each game frame (PlayerBody_Update, after Player_UpdateArmModels): placed at the player's feet a little behind
     the eye (60 units), facing where the player faces, and posed by a walk made here (the archer's motions only give the bones'
     offsets, once): game/player_body_walk.h's leg solver puts each ankle on its foot's path, planted on the ground
     while the body goes over it and swung forward between, the cycle moved by the distance walked (a step a
     little shorter than the game's stride, walking and running; in step with its footstep sounds only when a step is
     the stride or half of it) and played backwards when walking back. A foot on the ground always travels the same
     (what the leg reaches); a step's length sets how much of the cycle that takes, so long, slow steps have a moment
     with both feet up. The hidden hips turn toward the way the player goes (side steps, diagonals). Standing: feet side
     by side.
   - Drawn (PlayerBody_Draw, after Entity_DrawAll in GameLoop_DrawFrame's main view) as an opaque entity is.
   - The view goes further down while the setting is on (PlayerBody_LookDownLimit: 85 degrees, not 58), so the feet
     come into it.

   With the setting off nothing is loaded, placed or drawn and the look stops where the PS2's does. For tuning:
   KF4_BODY_FORWARD (units ahead of the eye, -60 by default), KF4_BODY_LOOK (the look down limit in radians, 1.48),
   KF4_BODY_WALK_STEP and KF4_BODY_RUN_STEP (a step in world units, 120 to 300: 210 both; longer is slower) and
   KF4_BODY_LOG=N (every Nth game frame: the walk's state, where the ankles land in the world and on the screen);
   KF4_BODY_HIDE=25,28 hides more parts (to measure what each leg part covers on the screen). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "core/game.h"
#include "gfx/gs.h"
#include "map/map.h"
#include "model/model.h"
#include "player/player.h"
#include "port/cinematic.h"
#include "player_body_walk.h"

int File_Open(char *, int, int);
int File_Read(int, void *, int);
int File_Close(int);
int File_IsLocked(void);
void Model_SetUpSkinned(ModelInstance *, char **, char **);
MotionData *ModelMotion_LoadFile(MotionFile *, ModelChannel **, ModelInstance *, int);
int Motion_SeekKeys(ModelInstance *, int, int);
s32 Motion_StepModel(ModelInstance *, s32, s32);
void ModelMatrix_Build(ModelInstance *, Vector4 *, Vector4 *, f32 *);
void ModelMatrix_BuildPartLocal(ModelInstance *, ModelPart *, ModelPart *);
void Model_MultiplyChildMatrices(ModelPart *);
void Model_DrawSkinned(ModelInstance *);
void ModelTexture_SendForModel(void *);
void LinkedPoint_FindHitsForModel(ModelInstance *);
u32 *Map_GetSlotPacket(int, int);
MapRecordInfo *Map_FindRecordAtInSlot(CameraState *, f32, int);
void Packet_BeginGsRegisters(void);
void Packet_AddGsRegister(int, s64);
void Packet_EndGsRegisters(void);
float Angle_Wrap(float);
int NativeDraw_Skinned(ModelInstance *model, int kind, const void *owner); /* (game/native_draw/nd_entities.c) */

extern PlayerState player_state;
extern GameStatus game_status;
extern MapDrawState map_draw_state;
extern int current_map_slot;
extern f32 world_screen_matrix[16];


#define BODY_FILE "chr/c0092.chr" /* the Expedition Archer (PLAN 7.7 step 1: the user's pick) */
#define BODY_SCALE 1.4f           /* its chr.prm record's 140% */
#define BODY_STAND 0              /* its stand motion: posed once, for the bones' offsets */
#define BODY_FIRST_HIDDEN 2       /* parts 2 to 24: pelvis, torso, arms, head and bow; 0 root, 1 hips, 25-30 legs */
#define BODY_LAST_HIDDEN 24
#define BODY_HIPS 1
#define BODY_PELVIS 2
#define BODY_PART_COUNT 31
#define BODY_FORWARD -60.0f       /* how far ahead of the eye it stands (KF4_BODY_FORWARD): well behind, so that looking
                                     down sees the shins and feet from above and in front, the thighs' open tops below
                                     the picture (10 behind looked into the thighs and hid the feet: the user's look) */
#define BODY_MOVING 0.5f          /* moved this far in a game frame: walking */
#define BODY_JUMP 60.0f           /* moved further in one game frame (a teleport, a map's shift): not walking */
#define BODY_STRIDE_DISTANCE 240.0f /* the game's stride, world units: 20 game frames at a full walk of 12 units a
                                       frame, 12.5 at a full run of 19.2 */
#define BODY_WALK_STEP 210.0f     /* a step (KF4_BODY_WALK_STEP): 1.7 steps a second at a full walk (the user's picks,
                                     session 24: 120's 3.2 too fast, 240's 1.5 a little slow; at 240 a foot lands with
                                     each footstep sound, the game's stride being one step) */
#define BODY_RUN_STEP 210.0f      /* running (KF4_BODY_RUN_STEP): 2.7 steps a second at a full run (120: 4.8) */
#define BODY_MIN_STEP 120.0f      /* the steps the switches take */
#define BODY_MAX_STEP 300.0f
#define BODY_HALF 72.0f           /* a foot on the ground goes from this far ahead of its place to this far behind,
                                     world units, whatever the step: the leg reaches it with the hips 7 lower than
                                     120-unit steps had them. Its share of the cycle is BODY_HALF / the step (0.3 at
                                     240: both feet up between; 0.6 at 120) */
#define BODY_LIFT 10.0f           /* how high the ankle goes mid-swing in a full step, model units */
#define BODY_RUN_LIFT 14.0f
#define BODY_WALK_SPEED 12.0f     /* the game's full walk and run, world units a game frame (player_top_speed[0], 1.6
                                     times running): running steps grow between the two */
#define BODY_RUN_SPEED 19.2f
#define BODY_RUN_RATE 0.125f      /* the running share moves by at most this a game frame (8 frames, end to end) */
#define BODY_SWING_TOE 0.15f      /* the toe turned down mid-swing, radians */
#define BODY_TOE_OUT 0.1f         /* each foot turned out, radians (the left leg's way is +y, as its stand's thigh) */
#define BODY_FOOT_FLAT 0.0f       /* the three leg angles' sum that leaves a foot flat (its walk's keys: 0 to 4 deg) */
#define BODY_WEIGHT_UP 0.25f      /* the step grows from standing over 4 game frames */
#define BODY_WEIGHT_DOWN 0.15f    /* and shrinks back over 7 */
#define BODY_TURN_RATE 0.25f      /* the hips turn toward the way walked by at most this, radians a game frame */
#define BODY_TURN_MOST 1.92f      /* (110 degrees) and no further: beyond, the walk goes backwards, turned the other way */
#define BODY_BACK_ON -0.342f      /* backwards when the way walked is more than 110 degrees from ahead (its cosine) */
#define BODY_BACK_OFF -0.087f     /* forwards again under 95: side steps walk forwards, toward the side */
#define BODY_STRIDE_LENGTH 0x1400 /* the game's stride (player_update.c's STRIDE_LENGTH); its footstep sounds at 3/4 */
#define BODY_STRIDE_SOUND 0.75f
#define BODY_LOCK 0.03f           /* the share of the gap to the game's stride the cycle closes each game frame (more
                                     slides the feet while it catches up) */
#define BODY_LOCK_AGREE 0.05f     /* while the two rates are within this share of each other (steps of 210 against the
                                     stride's 240 differ by 14%: no pull, which would slide the feet all the time) */
#define BODY_GAME_LOOK_LIMIT 1.012291f /* the game's: Player_Move, held_weapon.c, interact.c */
#define BODY_LOOK_LIMIT 1.48f     /* with the setting on (85 degrees; KF4_BODY_LOOK) */
#define BODY_MIN_LOOK_DOWN 0.35f  /* drawn only while looking down this far (20 degrees; 58 is the most): looking higher
                                     it is below the picture anyway, and a trailing foot can come level with the eye,
                                     where Model_DrawSkinned's triangles have no near clipping and smear the screen */
#define BODY_FILE_SIZE 0x80000
#define BODY_GIVE_UP 300          /* game frames of the file not opening (the file layer free) before giving up */

/* the start of a chr/cNNNN.chr file (entity/entity.h's EntityPoolData): offsets from the start of the file */
typedef struct {
    s32 pad00;
    s32 model_offset;  /* 0x04 handed to Model_SetUpSkinned */
    s32 motion_offset; /* 0x08 handed to ModelMotion_LoadFile */
    s32 texture_data;  /* 0x0C becomes ModelInstance.texture_data */
} BodyFileHeader;

static char body_file[BODY_FILE_SIZE] __attribute__((aligned(64)));
static char body_setup[MODEL_PART_AREA_SIZE(0x2000)] __attribute__((aligned(16)));
static char body_channel[sizeof(ModelChannel)] __attribute__((aligned(16)));
static ModelInstance body_model;

static int body_state;            /* 0 not loaded, 1 loaded, -1 gave up */
static int body_open_failures;
static int body_shown;            /* PlayerBody_Draw draws it */
static f32 body_forward = BODY_FORWARD;
static f32 body_look_limit = BODY_LOOK_LIMIT;
static f32 body_walk_step = BODY_WALK_STEP;
static f32 body_run_step = BODY_RUN_STEP;
static int body_log_every;        /* KF4_BODY_LOG */
static f32 body_last[2];          /* the player's x and z the frame before */
static s32 body_last_stride;      /* the game's stride phase the frame before */

/* the legs: thigh, shin and foot parts; their bones (from the archer's stand); each foot's way out */
static const int body_leg_parts[2][3] = {{25, 26, 27}, {28, 29, 30}};
static const f32 body_toe_out[2] = {BODY_TOE_OUT, -BODY_TOE_OUT};
static WalkLeg body_legs[2];
static f32 body_ankle_height;     /* the ankle above the ground, standing (model units) */
static f32 body_hips_to_hip;      /* the hip joints below the hips part (the pelvis's offset and the thigh's) */

/* the walk */
static f32 body_cycle;            /* 0 to 1: the left foot lands at 0, the right at 1/2 */
static f32 body_weight;           /* 0 standing to 1 walking: the step's size */
static f32 body_run;              /* 0 walking to 1 running: the step's length and lift */
static f32 body_turn;             /* the hips' turn toward the way walked (about y) */
static int body_backwards;        /* walking back: the cycle runs backwards */
static f32 body_height;           /* the hip joints above the ankles */

static void body_measure_legs(void);

/* KF4_BODY_LOG: a part's joint, in the world and on the screen (the frame before's camera; 2048, 2048 the middle) */
static void body_debug_point(const char *name, ModelPart *part) {
    f32 *m = (f32 *)body_model.model_matrix;
    f32 *p = (f32 *)part->matrix + 12;
    f32 world[4];
    f32 *s = world_screen_matrix;
    f32 sx, sy, sw;
    int i;

    for (i = 0; i < 3; i++) {
        world[i] = m[0 + i] * p[0] + m[4 + i] * p[1] + m[8 + i] * p[2] + m[12 + i];
    }
    world[3] = 1.0f;
    sx = s[0] * world[0] + s[4] * world[1] + s[8] * world[2] + s[12];
    sy = s[1] * world[0] + s[5] * world[1] + s[9] * world[2] + s[13];
    sw = s[3] * world[0] + s[7] * world[1] + s[11] * world[2] + s[15];
    fprintf(stderr, " %s(%.0f,%.0f,%.0f)->(%.0f,%.0f w%.0f)", name, world[0], world[1], world[2], sx / sw, sy / sw, sw);
}

/* Reads the file and sets the model up; 1 when done, 0 to try again next frame, -1 to give up. */
static int body_load(void) {
    BodyFileHeader *data = (BodyFileHeader *)body_file;
    char *cursor;
    char *memory;
    int handle;
    int size;
    int i;

    if (File_IsLocked()) {
        return 0; /* (a character's file is being read in the background) */
    }
    handle = File_Open(BODY_FILE, 0, 1);
    if (handle < 0) {
        return ++body_open_failures < BODY_GIVE_UP ? 0 : -1;
    }
    memset(body_file, 0, sizeof(body_file));
    size = File_Read(handle, body_file, sizeof(body_file));
    File_Close(handle);
    if (size <= (int)sizeof(BodyFileHeader) || size >= (int)sizeof(body_file) || data->model_offset <= 0 ||
        data->motion_offset <= 0 || data->texture_data <= 0 || data->model_offset >= size ||
        data->motion_offset >= size || data->texture_data >= size) {
        fprintf(stderr, "[body] %s: %d bytes, not a character file of this size\n", BODY_FILE, size);
        return -1;
    }
    memset(&body_model, 0, sizeof(body_model));
    memset(body_setup, 0, sizeof(body_setup));
    cursor = body_file + data->model_offset;
    memory = body_setup;
    Model_SetUpSkinned(&body_model, &cursor, &memory);
    cursor = body_file + data->motion_offset;
    memory = body_channel;
    ModelMotion_LoadFile((MotionFile *)cursor, (ModelChannel **)&memory, &body_model, 1);
    if (body_model.part_count != BODY_PART_COUNT || MODEL_CHANNEL(&body_model)->limit <= BODY_STAND) {
        fprintf(stderr, "[body] %s: %d parts, %d motions, not the archer's\n", BODY_FILE, body_model.part_count,
                MODEL_CHANNEL(&body_model)->limit);
        memset(&body_model, 0, sizeof(body_model));
        return -1;
    }
    body_model.texture_data = (sptr)(body_file + data->texture_data);
    body_model.texture_slot = 0;
    body_model.scale_x = body_model.scale_y = body_model.scale_z = BODY_SCALE;
    body_model.scale_w = 1.0f;
    body_model.radius = 100.0f;
    for (i = BODY_FIRST_HIDDEN; i <= BODY_LAST_HIDDEN; i++) {
        MODEL_PART_FLAG_BITS(&body_model.parts[i])->bit40 = TRUE;
    }
    if (getenv("KF4_BODY_HIDE") != NULL) { /* (for tuning) */
        char *next = getenv("KF4_BODY_HIDE");

        while (*next != '\0') {
            i = (int)strtol(next, &next, 10);
            if (i > 0 && i < BODY_PART_COUNT) {
                MODEL_PART_FLAG_BITS(&body_model.parts[i])->bit40 = TRUE;
            }
            next += *next == ',';
            if (*next != '\0' && (*next < '0' || *next > '9')) {
                break;
            }
        }
    }
    body_measure_legs();
    body_last[0] = player_state.position.x;
    body_last[1] = player_state.position.z;
    body_last_stride = player_state.stride_phase;
    body_cycle = body_weight = body_turn = body_run = 0.0f;
    body_backwards = FALSE;
    if (getenv("KF4_BODY_FORWARD") != NULL) {
        body_forward = (f32)atof(getenv("KF4_BODY_FORWARD"));
    }
    if (getenv("KF4_BODY_WALK_STEP") != NULL && atof(getenv("KF4_BODY_WALK_STEP")) >= BODY_MIN_STEP &&
        atof(getenv("KF4_BODY_WALK_STEP")) <= BODY_MAX_STEP) {
        body_walk_step = (f32)atof(getenv("KF4_BODY_WALK_STEP"));
    }
    if (getenv("KF4_BODY_RUN_STEP") != NULL && atof(getenv("KF4_BODY_RUN_STEP")) >= BODY_MIN_STEP &&
        atof(getenv("KF4_BODY_RUN_STEP")) <= BODY_MAX_STEP) {
        body_run_step = (f32)atof(getenv("KF4_BODY_RUN_STEP"));
    }
    if (getenv("KF4_BODY_LOG") != NULL) {
        body_log_every = atoi(getenv("KF4_BODY_LOG")) > 0 ? atoi(getenv("KF4_BODY_LOG")) : 10;
    }
    fprintf(stderr,
            "[body] %s: %d bytes, %d parts, %d motions; legs %.1f + %.1f, ankle %.1f up, hips %.1f; %.0f ahead, look "
            "down to %.2f, steps %.0f walking, %.0f running\n",
            BODY_FILE, size, body_model.part_count, MODEL_CHANNEL(&body_model)->limit, body_legs[0].thigh,
            body_legs[0].shin, body_ankle_height, body_hips_to_hip, body_forward, body_look_limit, body_walk_step,
            body_run_step);
    return 1;
}

/* The parts' matrices from their angles and offsets, under the model's matrix (built from its place first). */
static void body_build_matrices(void) {
    ModelPart *part;
    int i;

    ModelMatrix_Build(&body_model, &body_model.position, &body_model.rotation, &body_model.scale_x);
    for (i = 0, part = body_model.parts; i < body_model.part_count; i++, part++) {
        ModelMatrix_BuildPartLocal(&body_model, part, part);
    }
    for (i = 0, part = body_model.parts; i < body_model.part_count; i++, part++) {
        Model_MultiplyChildMatrices(part);
    }
}

/* Once, at load: the archer's stand (first frame) gives every part its offset and scale; the legs' bones and where the
   ankle stands are read from it. The walk sets only angles (and the hips' height) after this. */
static void body_measure_legs(void) {
    ModelChannel *channel = MODEL_CHANNEL(&body_model);
    ModelPart *root = body_model.root_part;
    int k;

    channel->motion_index = BODY_STAND;
    channel->frame_fixed = 0;
    channel->frame = 0;
    channel->blend_left = 0;
    Motion_SeekKeys(&body_model, BODY_STAND, 0);
    Motion_StepModel(&body_model, 0, 0);
    root->position[0] = root->position[1] = root->position[2] = 0.0f;
    root->rotation_x = root->rotation_y = root->rotation_z = 0.0f;
    memset(&body_model.position, 0, sizeof(body_model.position));
    memset(&body_model.rotation, 0, sizeof(body_model.rotation));
    body_build_matrices();
    /* (part matrices are in the model's frame, unscaled: y grows downward from the feet) */
    body_ankle_height = -((f32 *)body_model.parts[body_leg_parts[0][2]].matrix)[13];
    body_hips_to_hip = body_model.parts[BODY_PELVIS].position[1] + body_model.parts[body_leg_parts[0][0]].position[1];
    for (k = 0; k < 2; k++) {
        f32 *knee = body_model.parts[body_leg_parts[k][1]].position;  /* the knee, in the thigh's frame */
        f32 *ankle = body_model.parts[body_leg_parts[k][2]].position; /* the ankle, in the shin's */

        body_legs[k].thigh = sqrtf(knee[1] * knee[1] + knee[2] * knee[2]);
        body_legs[k].shin = sqrtf(ankle[1] * ankle[1] + ankle[2] * ankle[2]);
        body_legs[k].thigh_rest = atan2f(knee[2], knee[1]);
        body_legs[k].shin_rest = atan2f(ankle[2], ankle[1]);
    }
    if (body_ankle_height < 0.0f || body_ankle_height > 40.0f) {
        body_ankle_height = 15.0f; /* (the archer's) */
    }
    body_height = walk_leg_height(&body_legs[0], 0.0f);
}

/* A step's length (world units), walking to running, and a foot's share of the cycle on the ground: what keeps it
   planted while it travels BODY_HALF ahead to behind (game/player_body_walk.h's walk_foot_path). */
static f32 body_step(void) {
    return body_walk_step + (body_run_step - body_walk_step) * body_run;
}

static f32 body_stance(void) {
    return BODY_HALF / body_step();
}

/* The walk's state, a game frame on: moved (world x, z) since the frame before, distance its length. */
static void body_walk(const f32 *moved, f32 distance) {
    int moving = distance > BODY_MOVING && distance < BODY_JUMP;
    s32 stride_step = player_state.stride_phase - body_last_stride;
    f32 heading = player_state.rotation.y;
    f32 stride_rate;
    f32 sound;
    f32 run;
    f32 local_x;
    f32 local_z;
    f32 ahead;
    f32 want;
    f32 turn;
    f32 rate;

    body_last_stride = player_state.stride_phase;
    if (stride_step < 0) {
        stride_step += BODY_STRIDE_LENGTH;
    }
    /* running (the game's flag, which makes its stride and speed 1.6 times): longer steps, by the speed */
    run = 0.0f;
    if (moving && PLAYER_STATUS(&player_state)->bit35) {
        run = (distance - BODY_WALK_SPEED) / (BODY_RUN_SPEED - BODY_WALK_SPEED);
        run = run < 0.0f ? 0.0f : run > 1.0f ? 1.0f : run;
    }
    run -= body_run;
    body_run += run > BODY_RUN_RATE ? BODY_RUN_RATE : run < -BODY_RUN_RATE ? -BODY_RUN_RATE : run;
    if (!moving) {
        body_weight = body_weight > BODY_WEIGHT_DOWN ? body_weight - BODY_WEIGHT_DOWN : 0.0f;
        want = 0.0f; /* (the hips turn back to ahead) */
        if (body_weight == 0.0f) {
            body_backwards = FALSE; /* (the next walk chooses afresh) */
        }
    } else {
        /* the way walked in the model's frame: it faces -z, turned by the heading and a half turn (Player_Move turns
           +z by the heading; libvu0's turn about y takes x to (cos, -sin) and z to (sin, cos)) */
        local_x = -moved[0] * cosf(heading) + moved[1] * sinf(heading);
        local_z = -moved[0] * sinf(heading) - moved[1] * cosf(heading);
        ahead = -local_z / distance;
        if (body_backwards ? ahead > BODY_BACK_OFF : ahead < BODY_BACK_ON) {
            body_backwards = !body_backwards;
        }
        /* the hips' turn that walks ahead (or back) along it: ahead, -z, turned by a about y is (-sin a, -cos a) */
        want = body_backwards ? atan2f(local_x, local_z) : atan2f(-local_x, -local_z);
        want = want > BODY_TURN_MOST ? BODY_TURN_MOST : want < -BODY_TURN_MOST ? -BODY_TURN_MOST : want;
        rate = distance / (2.0f * body_step());
        if (body_weight == 0.0f && !body_backwards) {
            /* from standing (feet side by side: no jump to see), in step with the game's stride at once */
            body_cycle = (f32)player_state.stride_phase / BODY_STRIDE_LENGTH - BODY_STRIDE_SOUND;
            body_cycle *= body_step() > 0.75f * BODY_STRIDE_DISTANCE ? 0.5f : 1.0f;
        }
        body_cycle += body_backwards ? -rate : rate;
        /* in step with the game's stride while both go at the same rate: a step to a stride, a foot down at each
           footstep (left and right in turn: the cycle's two halves); or, with steps of 120, two to a stride, the left
           foot down at its footstep */
        stride_rate = (f32)stride_step / BODY_STRIDE_LENGTH;
        sound = (f32)player_state.stride_phase / BODY_STRIDE_LENGTH - BODY_STRIDE_SOUND;
        if (!body_backwards && stride_step > 0) {
            if (fabsf(rate - stride_rate) < BODY_LOCK_AGREE * rate) {
                body_cycle = walk_phase_toward(body_cycle, sound, BODY_LOCK);
            } else if (fabsf(rate - 0.5f * stride_rate) < BODY_LOCK_AGREE * rate) {
                body_cycle = 0.5f * walk_phase_toward(2.0f * body_cycle, sound, BODY_LOCK);
            }
        }
        body_cycle -= floorf(body_cycle);
        body_weight = body_weight < 1.0f - BODY_WEIGHT_UP ? body_weight + BODY_WEIGHT_UP : 1.0f;
    }
    turn = walk_wrap(want - body_turn);
    body_turn += turn > BODY_TURN_RATE ? BODY_TURN_RATE : turn < -BODY_TURN_RATE ? -BODY_TURN_RATE : turn;
}

/* The legs posed for the walk's state: the hips' height and turn, then each leg on its foot's path. */
static void body_pose(void) {
    f32 stance = body_stance();
    f32 half = BODY_HALF / BODY_SCALE * body_weight; /* model units */
    f32 lift = (BODY_LIFT + (BODY_RUN_LIFT - BODY_LIFT) * body_run) * body_weight;
    ModelPart *hips = &body_model.parts[BODY_HIPS];
    ModelPart *pelvis = &body_model.parts[BODY_PELVIS];
    ModelPart *root = body_model.root_part;
    WalkLegAngles angles;
    ModelPart *part;
    f32 ahead;
    f32 up;
    f32 air;
    int k;

    /* the root's travel and turn left out (as Entity_RebuildModelMatrices); the hips low enough for the step */
    root->position[0] = root->position[1] = root->position[2] = 0.0f;
    root->rotation_x = root->rotation_y = root->rotation_z = 0.0f;
    body_height = walk_leg_height(&body_legs[0], half);
    hips->position[0] = hips->position[2] = 0.0f;
    hips->position[1] = -(body_ankle_height + body_height) - body_hips_to_hip;
    hips->rotation_x = hips->rotation_y = hips->rotation_z = 0.0f;
    pelvis->rotation_x = pelvis->rotation_z = 0.0f;
    pelvis->rotation_y = body_turn;
    for (k = 0; k < 2; k++) {
        air = walk_foot_path(body_cycle + 0.5f * (f32)k, stance, half, lift, &ahead, &up);
        walk_leg_solve(&body_legs[k], body_height - up, -ahead, BODY_FOOT_FLAT + BODY_SWING_TOE * air * body_weight,
                       &angles);
        part = &body_model.parts[body_leg_parts[k][0]];
        part->rotation_x = angles.thigh;
        part->rotation_y = part->rotation_z = 0.0f;
        part = &body_model.parts[body_leg_parts[k][1]];
        part->rotation_x = angles.knee;
        part->rotation_y = part->rotation_z = 0.0f;
        part = &body_model.parts[body_leg_parts[k][2]];
        part->rotation_x = angles.foot;
        part->rotation_y = body_toe_out[k];
        part->rotation_z = 0.0f;
    }
}

/* With the setting on, the view goes further down than the game's 58 degrees (Player_Move, held_weapon.c and
   interact.c hold the look within it): the feet come into it. The game's limit, the same float, with it off. */
float PlayerBody_LookDownLimit(void) {
    static int read;

    if (!read) {
        read = TRUE;
        if (getenv("KF4_BODY_LOOK") != NULL && atof(getenv("KF4_BODY_LOOK")) > BODY_GAME_LOOK_LIMIT &&
            atof(getenv("KF4_BODY_LOOK")) < 1.55) {
            body_look_limit = (f32)atof(getenv("KF4_BODY_LOOK"));
        }
    }
    return port_player_body() && body_state >= 0 ? body_look_limit : BODY_GAME_LOOK_LIMIT;
}

/* Each game frame: loads the body when the setting is first on, then moves its walk on, places it and poses it. */
void PlayerBody_Update(void) {
    MapDrawRecord *record;
    f32 facing[2];
    f32 moved[2];
    f32 distance;

    body_shown = FALSE;
    if (!port_player_body() || body_state < 0) {
        return;
    }
    if (body_state == 0) {
        body_state = body_load();
        if (body_state <= 0) {
            if (body_state < 0) {
                fprintf(stderr, "[body] not shown: %s did not load\n", BODY_FILE);
            }
            return;
        }
    }
    facing[0] = sinf(player_state.rotation.y); /* (the player faces +z turned by its heading: Player_Move) */
    facing[1] = cosf(player_state.rotation.y);
    moved[0] = player_state.position.x - body_last[0];
    moved[1] = player_state.position.z - body_last[1];
    body_last[0] = player_state.position.x;
    body_last[1] = player_state.position.z;
    distance = sqrtf(moved[0] * moved[0] + moved[1] * moved[1]);
    if (!game_status.paused) {
        body_walk(moved, distance);
    }

    /* at the player's feet, a little behind the eye, facing the same way (a model faces -z) */
    body_model.position.x = player_state.position.x + facing[0] * body_forward;
    body_model.position.y = player_state.position.y;
    body_model.position.z = player_state.position.z + facing[1] * body_forward;
    body_model.position.w = 1.0f;
    body_model.rotation.x = 0.0f;
    body_model.rotation.y = Angle_Wrap(player_state.rotation.y + 3.1415927f);
    body_model.rotation.z = 0.0f;
    body_pose();
    body_build_matrices();

    /* lit and fogged as the map record under the player is */
    record = (MapDrawRecord *)Map_FindRecordAtInSlot((CameraState *)&player_state, 100.0f, current_map_slot);
    if (record != NULL) {
        body_model.light_block = (sptr)&map_draw_state.light_blocks[current_map_slot][record->light_block_index];
        body_model.fog_block = &map_draw_state.fog_blocks[current_map_slot][record->fog_block_index];
    } else {
        body_model.light_block = (sptr)&map_draw_state.current_light_block;
        body_model.fog_block = &map_draw_state.current_fog_block;
    }
    body_model.texture_packet_3 = (sptr)Map_GetSlotPacket(current_map_slot, 3);
    body_model.texture_packet_5 = (sptr)Map_GetSlotPacket(current_map_slot, 5);
    /* (looking down is a negative rotation.x) */
    body_shown = player_state.rotation.x <= -BODY_MIN_LOOK_DOWN && player_state.death_timer == 0 &&
                 !port_cinematic_flying();
    if (body_log_every > 0) {
        static int frames;

        if (frames++ % body_log_every == 0) {
            fprintf(stderr,
                    "[body] frame %d look %.3f heading %.3f moved %.2f cycle %.3f weight %.2f run %.2f turn %.2f "
                    "back %d height %.1f stride %d shown %d",
                    frames, player_state.rotation.x, player_state.rotation.y, distance, body_cycle, body_weight,
                    body_run, body_turn, body_backwards, body_height, player_state.stride_phase, body_shown);
            body_debug_point("ankleL", &body_model.parts[body_leg_parts[0][2]]);
            body_debug_point("ankleR", &body_model.parts[body_leg_parts[1][2]]);
            body_debug_point("hipL", &body_model.parts[body_leg_parts[0][0]]);
            fprintf(stderr, "\n");
        }
    }
}

/* In the main view, after the entities: the body, as Entity_DrawAll draws an opaque entity. */
void PlayerBody_Draw(void) {
    if (!body_shown || !port_player_body()) {
        return;
    }
    Packet_BeginGsRegisters();
    Packet_AddGsRegister(GS_REG_ALPHA_1, 0x44);
    Packet_AddGsRegister(GS_REG_ALPHA_2, 9);
    Packet_AddGsRegister(GS_REG_TEST_1, 0x5000D);
    Packet_AddGsRegister(GS_REG_TEST_2, 0x5000D);
    Packet_EndGsRegisters();
    LinkedPoint_FindHitsForModel(&body_model);
    ModelTexture_SendForModel(&body_model);
    if (!port_native_draw(PORT_ND_SKINNED) || !NativeDraw_Skinned(&body_model, 5, &body_model)) { /* 5: RD_KIND_ENTITY */
        Model_DrawSkinned(&body_model);
    }
}
