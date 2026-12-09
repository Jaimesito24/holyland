/* The L3 run toggle's rules (port/include/port/controls.h: run_toggle_take, run_toggle_report).

     run_toggle_test */
#include <stdio.h>

#include "port/controls.h"

static int failures;

static void check(int ok, const char *what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* one game frame: the presses so far, then whether the game ran */
static void frame(RunToggle *toggle, unsigned int presses, int setting, int running) {
    run_toggle_take(toggle, presses, setting);
    run_toggle_report(toggle, running);
}

int main(void) {
    RunToggle toggle = {0};
    int i;

    frame(&toggle, 0, 1, 0);
    check(!toggle.on, "off until pressed");
    frame(&toggle, 1, 1, 0);
    check(toggle.on, "a press turns it on");
    for (i = 0; i < 100; i++) {
        frame(&toggle, 1, 1, 0);
    }
    check(toggle.on, "pressed standing still, it waits for the player to move");
    for (i = 0; i < 50; i++) {
        frame(&toggle, 1, 1, 1);
    }
    check(toggle.on, "on while running");
    for (i = 0; i < RUN_TOGGLE_IDLE_FRAMES - 1; i++) {
        frame(&toggle, 1, 1, 0);
    }
    check(toggle.on, "a short stop keeps it");
    frame(&toggle, 1, 1, 1);
    for (i = 0; i < RUN_TOGGLE_IDLE_FRAMES - 1; i++) {
        frame(&toggle, 1, 1, 0);
    }
    check(toggle.on, "running again starts the count again");
    frame(&toggle, 1, 1, 0);
    check(!toggle.on, "stopped for RUN_TOGGLE_IDLE_FRAMES frames turns it off");
    frame(&toggle, 2, 1, 1);
    check(toggle.on, "a press turns it on again");
    frame(&toggle, 3, 1, 1);
    check(!toggle.on, "a second press turns it off while running");
    frame(&toggle, 3, 1, 1);
    check(!toggle.on, "it stays off with the run button's running");
    frame(&toggle, 5, 1, 1);
    check(!toggle.on, "two presses in one frame cancel");
    frame(&toggle, 6, 1, 1);
    check(toggle.on, "on before the setting goes off");
    frame(&toggle, 6, 0, 1);
    check(!toggle.on, "the setting off turns it off");
    frame(&toggle, 6, 1, 1);
    check(!toggle.on, "and the setting on again does not bring it back");

    printf("%d failed\n", failures);
    return failures != 0;
}
