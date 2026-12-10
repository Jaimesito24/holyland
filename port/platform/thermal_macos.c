/* macOS: the Mac's thermal pressure, logged as it changes and summed in --stats (port/include/port/platform.h).
   A fanless Mac slows its cores and GPU when hot; a slow spot in play is then told apart from the game's own cost by
   the line printed when the pressure rose. macOS tells the program when it changes (notify(3)), so nothing runs
   between changes. */
#include <dispatch/dispatch.h>
#include <libkern/OSThermalNotification.h>
#include <notify.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

#include "port/platform.h"

#define LEVELS 5 /* nominal, moderate, heavy, trapping, sleeping (OSThermalPressureLevel on macOS) */

static const char *const level_names[LEVELS] = {"nominal", "moderate", "heavy", "trapping", "sleeping"};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int token = NOTIFY_TOKEN_INVALID;
static int level = -1;      /* (under the lock) the pressure now, -1 before the first reading */
static double level_since;  /* (under the lock) when it became that */
static double seconds[LEVELS]; /* (under the lock) time spent at each, until level_since */
static int most;            /* (under the lock) the highest seen */

static void read_level(int changed) {
    uint64_t state = 0;
    int now_level;
    double now = port_wall_seconds();

    if (notify_get_state(token, &state) != NOTIFY_STATUS_OK) {
        return;
    }
    now_level = state < LEVELS ? (int)state : LEVELS - 1;
    pthread_mutex_lock(&lock);
    if (now_level != level) {
        if (level >= 0) {
            seconds[level] += now - level_since;
        }
        if (changed || now_level != 0) {
            fprintf(stderr, "[thermal] the Mac's thermal pressure %s at %.1f s%s%s\n", level_names[now_level], now,
                    level >= 0 ? ", was " : "", level >= 0 ? level_names[level] : "");
        }
        level = now_level;
        level_since = now;
        if (now_level > most) {
            most = now_level;
        }
    }
    pthread_mutex_unlock(&lock);
}

void port_thermal_start(void) {
    if (token != NOTIFY_TOKEN_INVALID) {
        return;
    }
    if (notify_register_dispatch(kOSThermalNotificationPressureLevelName, &token,
                                 dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^(int t) {
                                     (void)t;
                                     read_level(1);
                                 }) != NOTIFY_STATUS_OK) {
        token = NOTIFY_TOKEN_INVALID;
        return;
    }
    read_level(0); /* (printed only when not nominal: a normal start says nothing) */
}

void port_thermal_stats(void) {
    double now = port_wall_seconds(), at[LEVELS];
    int i, now_level, top;

    if (token == NOTIFY_TOKEN_INVALID) {
        return;
    }
    pthread_mutex_lock(&lock);
    for (i = 0; i < LEVELS; i++) {
        at[i] = seconds[i];
    }
    now_level = level;
    if (level >= 0) {
        at[level] += now - level_since;
    }
    top = most;
    pthread_mutex_unlock(&lock);
    if (now_level < 0) {
        return;
    }
    fprintf(stderr, "[stats] the Mac's thermal pressure: nominal %.1f s, moderate %.1f s, heavy %.1f s, trapping %.1f s "
                    "(highest %s)\n", at[0], at[1], at[2], at[3], level_names[top]);
}
