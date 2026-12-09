/* weapon_ready_debug.c: PC-only. "Weapon in Hand" (game/weapon_ready.c): what the KF4_READY_* switches for tests and
   logs do, called from the feature at fixed places. Without its switch each of these does nothing, so play and the
   pictures are the same with or without this file's code. The tools that read its logs: tools/arm_pose.py,
   tools/run_ready.sh (in the KingField-Redux folder, not in Holyland). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "core/game.h"
#include "model/model.h"
#include "player/player.h"
#include "port/platform.h"
#include "weapon_ready.h"

void Player_LoadArmModels(void);
int File_IsLocked(void);

extern PlayerState player_state;
extern ModelInstance held_item_model;
extern f32 held_item_offsets[4];
extern f32 world_screen_matrix[16];
extern f32 world_view_matrix[16];
extern GameDefinition *const weapon_name_defs;
extern PlayerItemDef weapon_defs[];

static int ready_log_every;                     /* KF4_READY_LOG */
static int ready_survey;                        /* KF4_READY_SURVEY: 1 to do, 2 done */
static int ready_test_weapon = -1;              /* KF4_READY_WEAPON */
static int ready_sweep_hold;                    /* KF4_READY_SWEEP */
static long ready_sweep_start = 300;            /* KF4_READY_SWEEP_START */
int ready_sweep_frame = -1;                     /* the frame shown, sweeping */

/* The switches for tests and logs, read once (by ready_read_options):
   - KF4_READY_LOG=N: every Nth game frame, the state and where the blade lands on the screen (and the parts, once).
   - KF4_READY_SURVEY=1: once, in play: every weapon's model loaded in turn, every frame of each of its motions posed,
     the blade's two points and the parts' box on the screen printed. It changes the equipped weapon's model for that
     run: a test only.
   - KF4_READY_WEAPON=N: a test only: weapon_defs row N put in the hand once in play.
   - KF4_READY_SWEEP=H: a test only: from vblank KF4_READY_SWEEP_START (300 by default) the pose at rest steps through
     every frame of the swing, H game frames each, logged with the vblank, for frame dumps.
   Read where they act: KF4_READY_HANDLOG=1 (once: the parts, their matrices and the hand's and weapon's vertices; and a
   hash of the game's hand blocks every 100 draws, "CHANGED" if they ever do), KF4_READY_HANDDUMP=FILE (once: the hand
   part's blocks as they are), KF4_READY_HIDE=a3,h5 (parts hidden: here the arm's 3 and the weapon's 5). */
void ready_debug_read_options(void) {
    const char *text;

    if ((text = getenv("KF4_READY_LOG")) != NULL) {
        ready_log_every = atoi(text) > 0 ? atoi(text) : 10;
    }
    if (getenv("KF4_READY_SURVEY") != NULL) {
        ready_survey = 1;
    }
    if ((text = getenv("KF4_READY_WEAPON")) != NULL && atoi(text) >= 0 && atoi(text) < READY_WEAPONS) {
        ready_test_weapon = atoi(text);
    }
    if ((text = getenv("KF4_READY_SWEEP")) != NULL && atoi(text) > 0) {
        ready_sweep_hold = atoi(text);
        if ((text = getenv("KF4_READY_SWEEP_START")) != NULL && atol(text) > 0) {
            ready_sweep_start = atol(text);
        }
    }
}

/* A world point on the screen, by the frame before's camera: x, y with 0, 0 the middle; returns its depth (w), or 0
   (and x, y 0) when it has none. */
static f32 ready_project(const f32 *world, f32 *x, f32 *y) {
    f32 *s = world_screen_matrix;
    f32 sw = s[3] * world[0] + s[7] * world[1] + s[11] * world[2] + s[15];

    if (sw == 0.0f) {
        *x = *y = 0.0f;
        return 0.0f;
    }
    *x = (s[0] * world[0] + s[4] * world[1] + s[8] * world[2] + s[12]) / sw - 2048.0f;
    *y = (s[1] * world[0] + s[5] * world[1] + s[9] * world[2] + s[13]) / sw - 2048.0f;
    return sw;
}

/* A point of the model (its bone anchor `index`: ready_anchor_point) on the screen; returns its depth (w). */
static f32 ready_screen_point(ModelInstance *model, int index, f32 *x, f32 *y) {
    f32 local[3], world[3];

    if (!ready_anchor_point(model, index, local)) {
        *x = *y = 0.0f;
        return 0.0f;
    }
    ready_model_point(model, local, world);
    return ready_project(world, x, y);
}

/* The box the parts' joints make on the screen (frame before's camera; 0, 0 the middle). */
static void ready_screen_box(ModelInstance *model, f32 *box) {
    f32 world[3];
    f32 sx, sy;
    int k;

    box[0] = box[1] = 1e9f;
    box[2] = box[3] = -1e9f;
    for (k = 0; k < model->part_count; k++) {
        ready_model_point(model, (f32 *)model->parts[k].matrix + 12, world);
        if (ready_project(world, &sx, &sy) <= 0.0f) {
            continue;
        }
        box[0] = sx < box[0] ? sx : box[0];
        box[1] = sy < box[1] ? sy : box[1];
        box[2] = sx > box[2] ? sx : box[2];
        box[3] = sy > box[3] ? sy : box[3];
    }
}

/* KF4_READY_SURVEY: every weapon's model in turn, every frame of each of its motions, placed as at rest (no shift),
   the blade's two points (0 base, 1 tip) and the parts' box on the screen. A test only: it reloads the held model. */
static void ready_run_survey(void) {
    static const f32 no_shift[3] = {0.0f, 0.0f, 0.0f};
    int weapon = player_state.weapon;
    ModelInstance *model = &held_item_model;
    f32 bx, by, tx, ty, bw, tw;
    f32 box[4];
    int w, m, f, count;

    fprintf(stderr, "[ready-survey] start: weapon %d, offsets %.0f %.0f %.0f, look %.3f\n", weapon,
            held_item_offsets[0], held_item_offsets[1], held_item_offsets[2], player_state.rotation.x);
    for (w = 0; w < READY_WEAPONS; w++) {
        player_state.weapon = (u8)w;
        Player_LoadArmModels();
        fprintf(stderr, "[ready-survey] weapon %d file %d handler %d menu_motion %d offsets %d %d %d hit %d-%d parts %d "
                        "motions %d name \"%.24s\"\n",
                w, weapon_name_defs[w].model_file_number, weapon_defs[w].action_handler_index,
                weapon_defs[w].equip_menu_motion, weapon_defs[w].held_offset_x, weapon_defs[w].held_offset_y,
                weapon_defs[w].held_offset_z, weapon_defs[w].draw_ready_frame, weapon_defs[w].draw_last_frame,
                model->part_count, MODEL_CHANNEL(model) != NULL ? MODEL_CHANNEL(model)->limit : 0,
                (const char *)&weapon_name_defs[w]);
        if (model->part_count == 0 || MODEL_CHANNEL(model) == NULL || !MODEL_UNK100_BITS(model)->has_motion) {
            continue;
        }
        for (m = 0; m < MODEL_CHANNEL(model)->limit && m < 4; m++) {
            count = ready_frame_count(model, m);
            for (f = 0; f <= count; f++) {
                ready_pose_frame(model, m, f);
                ready_place(model, no_shift);
                ready_build(model, no_shift, no_shift, 0.0f);
                bw = ready_screen_point(model, 0, &bx, &by);
                tw = ready_screen_point(model, 1, &tx, &ty);
                ready_screen_box(model, box);
                fprintf(stderr,
                        "[ready-survey] w %d m %d f %d/%d base %.0f %.0f %.0f tip %.0f %.0f %.0f box %.0f %.0f %.0f %.0f\n",
                        w, m, f, count, bx, by, bw, tx, ty, tw, box[0], box[1], box[2], box[3]);
            }
        }
    }
    player_state.weapon = (u8)weapon;
    Player_LoadArmModels();
    fprintf(stderr, "[ready-survey] done\n");
}

/* KF4_READY_HANDLOG: every vertex of the arm's forearm-and-hand part, once (to find the fingers) */
static void ready_log_vertex(ReadyVertex *vertex, void *context) {
    f32 p[3], n[3];

    memcpy(p, vertex->position, sizeof(p));
    memcpy(n, vertex->normal, sizeof(n));
    fprintf(stderr, "[ready-hand] v %s k %u/%u type %u adc %u set %u p %.3f %.3f %.3f n %.3f %.3f %.3f\n",
            (const char *)context, vertex->index, vertex->count, vertex->type, (vertex->normal[3] >> 15) & 1,
            vertex->set, p[0], p[1], p[2], n[0], n[1], n[2]);
}

static void ready_log_hand(ModelInstance *held, ModelInstance *arm) {
    static int logged;
    int i, k;

    if (logged || getenv("KF4_READY_HANDLOG") == NULL || player_state.item_action_step != 0 || ready_raise < 1.0f) {
        return; /* (once, at rest and all the way up) */
    }
    logged = TRUE;
    for (k = 0; k < 2; k++) {
        ModelInstance *model = k ? arm : held;

        for (i = 0; i < model->part_count; i++) {
            ModelPart *part = &model->parts[i];
            u8 *blocks = EE_PTR(u8 *, part->data_addr);

            f32 *m = (f32 *)part->matrix;

            fprintf(stderr, "[ready-hand] %s part %d at %.3f %.3f %.3f child %d sibling %d blocks %d bytes %u matrix",
                    k ? "arm" : "held", i, part->position[0], part->position[1], part->position[2],
                    part->child ? (int)(part->child - model->parts) : -1,
                    part->sibling ? (int)(part->sibling - model->parts) : -1, (int)part->data_count,
                    blocks != NULL ? ready_blocks_size(blocks, part->data_count) : 0);
            for (int e = 0; e < 16; e++) {
                fprintf(stderr, " %.5f", m[e]);
            }
            fprintf(stderr, "\n");
        }
    }
    {
        const f32 *matrices[3] = {(const f32 *)arm->model_matrix, world_view_matrix, world_screen_matrix};
        static const char *const names[3] = {"model", "view", "screen"};
        int e;

        for (k = 0; k < 3; k++) {
            fprintf(stderr, "[ready-hand] %s", names[k]);
            for (e = 0; e < 16; e++) {
                fprintf(stderr, " %.6g", matrices[k][e]);
            }
            fprintf(stderr, "\n");
        }
    }
    for (k = 0; k < 2; k++) {
        ModelInstance *model = k ? arm : held;

        for (i = 0; i < model->part_count; i++) {
            ModelPart *part = &model->parts[i];
            char name[8];

            if (part->data_addr == 0 || part->data_count == 0) {
                continue;
            }
            snprintf(name, sizeof(name), "%c%d", k ? 'a' : 'h', i);
            fprintf(stderr, "[ready-hand] vertices %s %d\n", name,
                    ready_walk_vertices(EE_PTR(u8 *, part->data_addr), part->data_count, ready_log_vertex, name));
        }
    }
}

/* Each game frame, setting on or off (WeaponReady_Update, `step` its item_action_step): KF4_READY_WEAPON's weapon put
   in the hand, and KF4_READY_LOG's line of what the game reads of the weapon (to compare the setting on and off). */
void ready_debug_frame_start(int step) {
    if (ready_test_weapon >= 0 && ready_in_play() && step == 0 && !File_IsLocked()) {
        /* (a test, setting on or off: the same weapon in both runs) */
        fprintf(stderr, "[ready] test: weapon %d in hand (was %d)\n", ready_test_weapon, player_state.weapon);
        player_state.weapon = (u8)ready_test_weapon;
        Player_LoadArmModels();
        ready_test_weapon = -1;
    }
    if (ready_log_every > 0 && MODEL_CHANNEL(&held_item_model) != NULL && held_item_model.bone_positions != NULL) {
        /* (setting on or off: what the game reads of the weapon, to compare the two) */
        ModelChannel *channel = MODEL_CHANNEL(&held_item_model);
        Vector4 *bones = held_item_model.bone_positions;

        fprintf(stderr, "[ready] game weapon %d step %d motion %d frame %d fixed %d blend %u bones %.3f %.3f %.3f %.3f %.3f %.3f"
                " stride %d bob %.2f %.2f\n",
                player_state.weapon, step, channel->motion_index, channel->frame, channel->frame_fixed,
                channel->blend_left, bones[0].x, bones[0].y, bones[0].z, bones[1].x, bones[1].y, bones[1].z,
                player_state.stride_phase, ready_sway[0], ready_sway[1]);
    }
}

/* Each game frame with the setting on (WeaponReady_Update): KF4_READY_SURVEY once, KF4_READY_SWEEP's frame. */
void ready_debug_frame(int step) {
    if (ready_survey == 1 && ready_in_play() && step == 0 && !File_IsLocked()) {
        ready_survey = 2;
        ready_run_survey();
    }
    if (ready_sweep_hold > 0 && (long)port_vblank_count() >= ready_sweep_start) {
        static int frames;
        int count = ready_frame_count(&held_item_model, READY_SWING);
        int frame = count > 0 ? frames++ / ready_sweep_hold : -1;

        if (frame > count) {
            ready_sweep_hold = 0; /* (done: the ready frame again) */
            frame = -1;
        }
        if (frame != ready_sweep_frame) {
            fprintf(stderr, "[ready-sweep] vblank %llu weapon %d frame %d/%d\n",
                    (unsigned long long)port_vblank_count(), player_state.weapon, frame, count);
        }
        ready_sweep_frame = frame;
    }
}

/* After the two models are posed and placed (ready_begin_pose): KF4_READY_HANDLOG's parts and vertices (once),
   KF4_READY_HIDE's parts hidden, KF4_READY_LOG's parts (once) and its line every Nth draw. `frame` is the ready frame,
   `swing_frame` the frame of the game's own pose. */
void ready_debug_posed(ModelInstance *held, ModelInstance *arm, int count, int step, int frame, const f32 *shift,
                       int swing_frame) {
    int i;

    ready_log_hand(held, arm);
    if (getenv("KF4_READY_HIDE") != NULL) { /* (a test: hide parts, "a3,h5": the arm's 3, the weapon's 5) */
        const char *next = getenv("KF4_READY_HIDE");

        while (*next == 'a' || *next == 'h') {
            ModelInstance *which = *next == 'a' ? arm : held;
            int k = (int)strtol(next + 1, (char **)&next, 10);

            if (k >= 0 && k < which->part_count) {
                MODEL_PART_FLAG_BITS(&which->parts[k])->bit40 = TRUE;
            }
            next += *next == ',';
        }
    }
    if (ready_log_every > 0) {
        static int parts_logged;

        if (!parts_logged) {
            parts_logged = TRUE;
            for (i = 0; i < count; i++) {
                ModelInstance *models[2] = {held, arm};
                int k;

                for (k = 0; k < 2; k++) {
                    ModelPart *part = &models[k]->parts[i];
                    f32 *m = (f32 *)part->matrix;

                    if (i >= models[k]->part_count) {
                        continue;
                    }
                    fprintf(stderr, "[ready] part %s%d blocks %d child %d sibling %d at %.1f %.1f %.1f rot %.2f %.2f %.2f "
                                    "joint %.1f %.1f %.1f\n",
                            k ? "a" : "h", i, (int)part->data_count,
                            part->child ? (int)(part->child - models[k]->parts) : -1,
                            part->sibling ? (int)(part->sibling - models[k]->parts) : -1, part->position[0],
                            part->position[1], part->position[2], part->rotation_x, part->rotation_y, part->rotation_z,
                            m[12], m[13], m[14]);
                }
            }
        }
    }
    if (ready_log_every > 0) {
        static int frames;

        if (frames++ % ready_log_every == 0) {
            f32 bx, by, tx, ty;

            ready_screen_point(held, 0, &bx, &by);
            ready_screen_point(held, 1, &tx, &ty);
            fprintf(stderr,
                    "[ready] draw step %d raise %.2f blend %d swing_frame %d ready_frame %d shift %.1f %.1f %.1f "
                    "base %.0f %.0f tip %.0f %.0f look %.3f drop %.0f vblank %llu\n",
                    step, ready_raise, ready_blend, swing_frame, frame, shift[0], shift[1], shift[2], bx, by,
                    tx, ty, player_state.rotation.x, ready_drop, (unsigned long long)port_vblank_count());
        }
    }
}

/* From ready_curl_begin, before it copies the hand part's blocks: KF4_READY_HANDLOG's hash of them (a test: the game's
   own blocks never change) and KF4_READY_HANDDUMP (them as they are, once). */
void ready_debug_hand_blocks(const u8 *blocks, u32 size, int count) {
    if (getenv("KF4_READY_HANDLOG") != NULL) { /* (a test: the game's own blocks never change) */
        static u64 first;
        static long frames;
        u64 hash = 0xCBF29CE484222325ull;
        u32 k;

        for (k = 0; k < size; k++) {
            hash = (hash ^ blocks[k]) * 0x100000001B3ull;
        }
        if (first == 0 || hash != first || ++frames % 100 == 0) {
            fprintf(stderr, "[ready-hand] game blocks %016llx%s (draw %ld)\n", (unsigned long long)hash,
                    first != 0 && hash != first ? " CHANGED" : "", frames);
        }
        first = first == 0 ? hash : first;
    }
    {
        static int dumped;
        const char *path = getenv("KF4_READY_HANDDUMP"); /* (a test: the hand part's blocks as they are, once) */
        FILE *f;

        if (!dumped && path != NULL && (f = fopen(path, "wb")) != NULL) {
            dumped = TRUE;
            fwrite(blocks, 1, size, f);
            fclose(f);
            fprintf(stderr, "[ready-hand] %u bytes of %d blocks written to %s\n", size, count, path);
        }
    }
}

/* KF4_READY_HANDLOG: what the joints added to the curled copy, once (ready_curl_begin). */
void ready_debug_hand_joints(int joined_count, int count, u32 joined, int cut) {
    static int told;

    if (!told && getenv("KF4_READY_HANDLOG") != NULL) {
        told = TRUE;
        fprintf(stderr, "[ready-hand] joints: %d blocks (was %d), %u bytes, %d triangles cut\n", joined_count, count,
                joined, cut);
    }
}

/* KF4_READY_HANDLOG: the hand as it is drawn, curled and jointed, once (ready_curl_begin). */
void ready_debug_hand_drawn(u8 *blocks, int count) {
    if (getenv("KF4_READY_HANDLOG") != NULL) { /* (a test: the hand as it is drawn, curled and jointed, once) */
        static int logged;

        if (!logged) {
            logged = TRUE;
            fprintf(stderr, "[ready-hand] vertices c3 %d\n",
                    ready_walk_vertices(blocks, count, ready_log_vertex, "c3"));
        }
    }
}
