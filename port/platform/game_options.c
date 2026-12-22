/* The game's own options as settings.json keeps them, and the player menu in place of the game's settings screens
   (port/include/port/game_options.h). The game's side is game/options.c. */
#include <stdio.h>
#include <stdlib.h>

#include "cJSON.h"
#include "port/game_options.h"
#include "port/player_ui.h"
#include "port/settings.h"

static const struct {
    const char *name; /* in settings.json's "game" */
    int low, high, step;
} options[PORT_OPTION_COUNT] = {
    [PORT_OPTION_MUSIC] = {"music_volume", 0, 128, 4},
    [PORT_OPTION_SOUND] = {"sound_volume", 0, 128, 4},
    [PORT_OPTION_STEREO] = {"stereo", 0, 1, 1},
    [PORT_OPTION_BRIGHTNESS] = {"brightness", 0x20, 0xFC, 4},
    [PORT_OPTION_HEAD_BOB] = {"head_bob", 0, 1, 1},
    [PORT_OPTION_VIBRATION] = {"vibration", 0, 1, 1},
    [PORT_OPTION_BARS] = {"health_and_magic_bars", 0, 1, 1},
    [PORT_OPTION_MENU_BACKGROUND] = {"menu_background", 0, 2, 1},
};

/* each option's value plus one, so that 0 is one never chosen */
static int kept[PORT_OPTION_COUNT];

int port_game_option_kept(PortGameOption option) {
    return kept[option] - 1;
}

void port_game_option_keep(PortGameOption option, int value) {
    int low = options[option].low, high = options[option].high, step = options[option].step;

    if (value < 0) {
        kept[option] = 0;
        return;
    }
    value = value < low ? low : value > high ? high : value;
    /* (whole steps only: the game's own screen, which another copy of the game may show, steps by them and does not
       stop at the end from between two) */
    kept[option] = low + (value - low) / step * step + 1;
}

void port_game_options_settings_read(const void *game) {
    for (int i = 0; i < PORT_OPTION_COUNT; i++) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive((const cJSON *)game, options[i].name);

        port_game_option_keep((PortGameOption)i, cJSON_IsNumber(item) ? item->valueint : -1);
    }
}

void port_game_options_settings_write(void *game) {
    for (int i = 0; i < PORT_OPTION_COUNT; i++) {
        cJSON_DeleteItemFromObjectCaseSensitive((cJSON *)game, options[i].name);
        if (kept[i] != 0) {
            cJSON_AddNumberToObject((cJSON *)game, options[i].name, kept[i] - 1);
        }
    }
}

/* ---- The player menu as the settings screen ---- */
static int testing(void) {
    static int on = -1;

    if (on < 0) {
        const char *text = getenv("KF4_SETTINGS_MENU");
        on = text != NULL && atoi(text) != 0;
    }
    return on;
}

int port_settings_menu_ready(void) {
    return port_player_ui_ready() || testing();
}

int port_settings_menu_open(const char *tab_id) {
    if (port_player_ui_open_at(tab_id)) {
        return 1;
    }
    if (testing()) {
        fprintf(stderr, "[options] the settings menu would open on \"%s\"\n", tab_id);
        return 1;
    }
    return 0;
}
