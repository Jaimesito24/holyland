/* player_body_walk.h: PC-only. The maths of "Body When Looking Down"'s walk (game/player_body.c), free of game headers
   so that tests/player_body_walk_test.c can check it. Units are the model's, angles radians.

   A leg is two bones in the plane it bends in: the thigh (hip to knee) and the shin (knee to ankle). A bone's direction
   is measured from straight down toward the back (the model faces -z and its y grows downward; a positive angle about
   x turns a bone's lower end back), and each has a direction at angle 0 ("rest"). The thigh's angle is in the hips'
   frame, the knee's in the thigh's and the foot's in the shin's, all about the same x axis, so they add up. */
#ifndef PLAYER_BODY_WALK_H
#define PLAYER_BODY_WALK_H

#include <math.h>

#define WALK_PI 3.14159265f

typedef struct {
    float thigh;      /* length, in the bending plane */
    float shin;
    float thigh_rest; /* the thigh's direction at angle 0 */
    float shin_rest;  /* the shin's, in the thigh's frame */
} WalkLeg;

typedef struct {
    float thigh; /* angles about x */
    float knee;
    float foot;
} WalkLegAngles;

/* An angle brought into -pi..pi. */
static inline float walk_wrap(float angle) {
    return angle - 2.0f * WALK_PI * floorf((angle + WALK_PI) / (2.0f * WALK_PI));
}

/* Where the ankle is for these angles: how far below the hip (down) and behind it (back; ahead is negative). */
static inline void walk_leg_ankle(const WalkLeg *leg, const WalkLegAngles *angles, float *down, float *back) {
    float thigh = leg->thigh_rest + angles->thigh;
    float shin = leg->shin_rest + angles->thigh + angles->knee;

    *down = leg->thigh * cosf(thigh) + leg->shin * cosf(shin);
    *back = leg->thigh * sinf(thigh) + leg->shin * sinf(shin);
}

/* The angles that put the ankle down below the hip and back behind it, the knee bent forward, and the foot turned to
   foot_pitch (the sum of the three angles: what keeps the foot flat is the caller's). Out of reach (too far, or too
   close for the two bones), the leg points at the place, as long or as short as it can be; returns 0 then, 1 when
   reached. */
static inline int walk_leg_solve(const WalkLeg *leg, float down, float back, float foot_pitch, WalkLegAngles *out) {
    float longest = (leg->thigh + leg->shin) * 0.999f;
    float shortest = fabsf(leg->thigh - leg->shin) * 1.001f + 0.001f;
    float distance = sqrtf(down * down + back * back);
    float toward = atan2f(back, down); /* the line from the hip to the ankle */
    float cosine;
    float bend;
    float lean;
    float thigh;
    int reached = 1;

    if (distance > longest) {
        distance = longest;
        reached = 0;
    } else if (distance < shortest) {
        distance = shortest;
        reached = 0;
    }
    cosine = (distance * distance - leg->thigh * leg->thigh - leg->shin * leg->shin) / (2.0f * leg->thigh * leg->shin);
    cosine = cosine > 1.0f ? 1.0f : cosine < -1.0f ? -1.0f : cosine;
    bend = acosf(cosine);                                                          /* the shin's turn from the thigh */
    lean = atan2f(leg->shin * sinf(bend), leg->thigh + leg->shin * cosf(bend)); /* the thigh ahead of the line */
    thigh = toward - lean;
    out->thigh = thigh - leg->thigh_rest;
    out->knee = bend - leg->shin_rest + leg->thigh_rest;
    out->foot = foot_pitch - out->thigh - out->knee;
    return reached;
}

/* How far below the hip the ankle sits while walking: low enough that the leg reaches `half` ahead and behind (the ends
   of a step on the ground) with its knee a little bent, and no lower than standing (0.97 of the leg's length). */
static inline float walk_leg_height(const WalkLeg *leg, float half) {
    float length = leg->thigh + leg->shin;
    float standing = 0.97f * length;
    float reach = 0.985f * length;
    float stepping = reach * reach - half * half;

    stepping = stepping > 0.0f ? sqrtf(stepping) : 0.0f;
    return stepping < standing ? stepping : standing;
}

/* Where a foot is over the walk's cycle, at phase q (0 to 1; any number, its fraction is used): on the ground while
   q < stance, going back in a straight line from half ahead of its place to half behind it; then in the air, back to
   half ahead, lifted by lift at most (a sine), on a cubic that leaves and meets the ground at the ground's speed. When
   the phase moves on by the distance moved / (2 * half / stance), a foot on the ground stays where it is in the world.
   ahead: ahead of the foot's place; up: above the ground; returns how far up in the swing it is (0 on the ground). */
static inline float walk_foot_path(float q, float stance, float half, float lift, float *ahead, float *up) {
    float u;
    float speed;
    float air;

    q -= floorf(q);
    if (q < stance) {
        *ahead = half - 2.0f * half * q / stance;
        *up = 0.0f;
        return 0.0f;
    }
    u = (q - stance) / (1.0f - stance);
    speed = -2.0f * half * (1.0f - stance) / stance; /* the ground's speed in u */
    *ahead = (2.0f * u * u * u - 3.0f * u * u + 1.0f) * -half + (u * u * u - 2.0f * u * u + u) * speed +
             (-2.0f * u * u * u + 3.0f * u * u) * half + (u * u * u - u * u) * speed;
    air = sinf(WALK_PI * u);
    *up = lift * air;
    return air;
}

/* A phase moved share of the way toward target, the short way round the cycle. */
static inline float walk_phase_toward(float phase, float target, float share) {
    float gap = target - phase;

    gap -= floorf(gap + 0.5f);
    return phase + gap * share;
}

#endif
