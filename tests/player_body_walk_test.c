/* "Body When Looking Down"'s walk maths (game/player_body_walk.h): the leg solver, the foot's path, the phase.

     player_body_walk_test */
#include <math.h>
#include <stdio.h>

#include "../game/player_body_walk.h"

static int failures;

static void check(int ok, const char *what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

int main(void) {
    /* the Expedition Archer's legs (chr/c0092.chr), as game/player_body.c reads them */
    WalkLeg leg = {43.32f, 47.70f, atan2f(-2.67f, 43.24f), atan2f(3.32f, 47.58f)};
    const float stance = 0.5f;
    const float half = 42.9f;  /* a step of 120 world units at the body's scale of 1.4, half of it on the ground */
    const float cycle = 2.0f * half / stance;
    const float height = walk_leg_height(&leg, half);
    WalkLegAngles angles;
    float down, back, ahead, up, worst, before, start, air;
    int i, reached, missed, jumps;

    /* the solver puts the ankle where it is asked, the knee bent forward, the foot at the pitch asked */
    missed = 0;
    for (i = 0; i <= 34; i++) {
        float want_back = -half + 2.5f * (float)i;
        float want_down = height - 10.0f * (float)(i % 3);

        reached = walk_leg_solve(&leg, want_down, want_back, 0.1f, &angles);
        walk_leg_ankle(&leg, &angles, &down, &back);
        if (!reached || fabsf(down - want_down) > 0.01f || fabsf(back - want_back) > 0.01f ||
            angles.knee + leg.shin_rest - leg.thigh_rest < 0.0f ||
            fabsf(angles.thigh + angles.knee + angles.foot - 0.1f) > 1e-5f) {
            missed++;
        }
    }
    check(missed == 0, "the solver reaches every place within the step, knee forward, foot at its pitch");
    reached = walk_leg_solve(&leg, 200.0f, 0.0f, 0.0f, &angles);
    walk_leg_ankle(&leg, &angles, &down, &back);
    check(!reached && down > 90.0f && down < leg.thigh + leg.shin && fabsf(back) < 0.01f,
          "out of reach: straight toward the place, as long as the leg");
    reached = walk_leg_solve(&leg, 0.0f, 0.0f, 0.0f, &angles);
    check(!reached && angles.thigh == angles.thigh && angles.knee == angles.knee, "at the hip: no NaN");

    /* the walking height lets the leg reach both ends of a step on the ground, and is no taller than standing */
    check(sqrtf(height * height + half * half) < (leg.thigh + leg.shin) * 0.999f, "a step's ends are within reach");
    check(walk_leg_height(&leg, 0.0f) == 0.97f * (leg.thigh + leg.shin), "standing: 0.97 of the leg");
    check(height < walk_leg_height(&leg, 0.0f) && height > 60.0f, "lower while walking, not a crouch");

    /* a foot on the ground stays put while the phase moves with the distance (the body going forward) */
    worst = 0.0f;
    walk_foot_path(0.0f, stance, half, 10.0f, &start, &up);
    for (i = 1; i <= 100; i++) {
        float travelled = cycle * stance * (float)i / 101.0f;

        walk_foot_path(travelled / cycle, stance, half, 10.0f, &ahead, &up);
        worst = fmaxf(worst, fabsf((travelled + ahead) - start) + fabsf(up));
    }
    check(worst < 0.001f, "planted: on the ground, the foot's place in the world does not move");

    /* no jumps anywhere round the cycle, and the ground's speed where the foot leaves and meets it */
    jumps = 0;
    walk_foot_path(0.0f, stance, half, 10.0f, &before, &up);
    for (i = 1; i <= 2000; i++) {
        walk_foot_path((float)i / 2000.0f, stance, half, 10.0f, &ahead, &up);
        if (fabsf(ahead - before) > 0.3f || up < 0.0f || up > 10.0f) {
            jumps++;
        }
        before = ahead;
    }
    check(jumps == 0, "the path has no jumps over a whole cycle");
    walk_foot_path(stance + 0.0001f, stance, half, 10.0f, &ahead, &up);
    walk_foot_path(stance - 0.0001f, stance, half, 10.0f, &before, &up);
    check(fabsf((ahead - before) / 0.0002f + 2.0f * half / stance) < 0.5f, "leaves the ground at the ground's speed");
    walk_foot_path(0.9999f, stance, half, 10.0f, &before, &up);
    walk_foot_path(1.0001f, stance, half, 10.0f, &ahead, &up);
    check(fabsf((ahead - before) / 0.0002f + 2.0f * half / stance) < 0.5f, "meets it at the ground's speed");
    air = walk_foot_path(stance + (1.0f - stance) * 0.5f, stance, half, 10.0f, &ahead, &up);
    check(fabsf(up - 10.0f) < 0.001f && fabsf(air - 1.0f) < 0.001f && fabsf(ahead) < 0.001f,
          "highest halfway through the swing, passing the foot's place");
    walk_foot_path(-0.25f, stance, half, 10.0f, &before, &up);
    walk_foot_path(0.75f, stance, half, 10.0f, &ahead, &up);
    check(fabsf(ahead - before) < 0.001f, "any phase: its fraction is used");

    /* the two feet half a cycle apart: one on the ground at every moment */
    missed = 0;
    for (i = 0; i < 100; i++) {
        float q = (float)i / 100.0f;
        float up_other;

        walk_foot_path(q, stance, half, 10.0f, &ahead, &up);
        walk_foot_path(q + 0.5f, stance, half, 10.0f, &before, &up_other);
        missed += up > 0.0f && up_other > 0.0f;
    }
    check(missed == 0, "always a foot on the ground");

    /* game/player_body.c's steps: a foot on the ground travels 72 world units ahead to behind its place whatever the
       step, for BODY_HALF / step of the cycle; 240 (walking and running): 0.3, both feet up between */
    {
        const float run_stance = 72.0f / 240.0f;
        const float run_half = 72.0f / 1.4f;
        const float run_cycle = 2.0f * run_half / run_stance;
        const float run_height = walk_leg_height(&leg, run_half);
        int both_up = 0;

        check(sqrtf(run_height * run_height + run_half * run_half) < (leg.thigh + leg.shin) * 0.999f &&
                  run_height > 70.0f && height - run_height < 6.0f,
              "240: a step's ends within reach, the hips a little lower than 120-unit steps had them");
        worst = 0.0f;
        walk_foot_path(0.0f, run_stance, run_half, 14.0f, &start, &up);
        for (i = 1; i <= 100; i++) {
            float travelled = run_cycle * run_stance * (float)i / 101.0f;

            walk_foot_path(travelled / run_cycle, run_stance, run_half, 14.0f, &ahead, &up);
            worst = fmaxf(worst, fabsf((travelled + ahead) - start) + fabsf(up));
        }
        check(worst < 0.001f, "240: planted on the ground");
        jumps = 0;
        walk_foot_path(0.0f, run_stance, run_half, 14.0f, &before, &up);
        for (i = 1; i <= 2000; i++) {
            float up_other;

            walk_foot_path((float)i / 2000.0f, run_stance, run_half, 14.0f, &ahead, &up);
            if (fabsf(ahead - before) > 0.5f || up < 0.0f || up > 14.0f) {
                jumps++;
            }
            before = ahead;
            walk_foot_path((float)i / 2000.0f + 0.5f, run_stance, run_half, 14.0f, &ahead, &up_other);
            both_up += up > 0.0f && up_other > 0.0f;
        }
        check(jumps == 0, "240: the path has no jumps");
        check(both_up > 2000 * 35 / 100 && both_up < 2000 * 45 / 100, "240: both feet up for 0.4 of the cycle");
        /* 120 (KF4_BODY_WALK_STEP's shortest): on the ground for 0.6 of the cycle, always a foot down */
        both_up = 0;
        for (i = 0; i < 2000; i++) {
            float up_other;

            walk_foot_path((float)i / 2000.0f, 0.6f, run_half, 10.0f, &ahead, &up);
            walk_foot_path((float)i / 2000.0f + 0.5f, 0.6f, run_half, 10.0f, &before, &up_other);
            both_up += up > 0.0f && up_other > 0.0f;
        }
        check(both_up == 0, "120: always a foot on the ground");
    }

    /* the phase nudged the short way round */
    check(fabsf(walk_phase_toward(0.95f, 0.05f, 0.5f) - 1.0f) < 1e-5f, "toward: the short way across 0");
    check(fabsf(walk_phase_toward(0.2f, 0.4f, 0.25f) - 0.25f) < 1e-5f, "toward: a share of the gap");
    /* (running pulls toward either half of the cycle, as game/player_body.c does: doubled, then halved) */
    check(fabsf(0.5f * walk_phase_toward(2.0f * 0.6f, 0.4f, 0.5f) - 0.65f) < 1e-5f, "toward: the nearer half");
    check(fabsf(walk_wrap(3.0f * WALK_PI / 2.0f) + WALK_PI / 2.0f) < 1e-5f, "wrap: into -pi..pi");

    printf("%d failed\n", failures);
    return failures != 0;
}
