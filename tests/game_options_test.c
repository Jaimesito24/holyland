/* The game's own options as settings.json keeps them (port/platform/game_options.c): nothing kept until chosen, whole
   steps inside the game's own limits, and what is written read back alike.

     game_options_test */
#include <stdio.h>

#include "cJSON.h"
#include "port/game_options.h"

static int failed, checked;

static void check(const char *what, int ok) {
    checked++;
    failed += !ok;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

static int none_kept(void) {
    for (int i = 0; i < PORT_OPTION_COUNT; i++) {
        if (port_game_option_kept((PortGameOption)i) != -1) {
            return 0;
        }
    }
    return 1;
}

int main(void) {
    cJSON *game = cJSON_CreateObject();

    check("nothing kept at first", none_kept());
    cJSON_AddStringToObject(game, "language", "fr");
    port_game_options_settings_write(game);
    check("nothing kept writes nothing", cJSON_GetArraySize(game) == 1);

    port_game_option_keep(PORT_OPTION_MUSIC, 0);
    check("a volume of 0 is kept, not taken for none", port_game_option_kept(PORT_OPTION_MUSIC) == 0);
    port_game_option_keep(PORT_OPTION_SOUND, 999);
    check("a volume past the top: the top", port_game_option_kept(PORT_OPTION_SOUND) == 128);
    port_game_option_keep(PORT_OPTION_BRIGHTNESS, 0x8B);
    check("between two steps: the lower", port_game_option_kept(PORT_OPTION_BRIGHTNESS) == 0x88);
    port_game_option_keep(PORT_OPTION_BRIGHTNESS, 3);
    check("a brightness under the lowest: the lowest", port_game_option_kept(PORT_OPTION_BRIGHTNESS) == 0x20);
    port_game_option_keep(PORT_OPTION_HEAD_BOB, 0);
    port_game_option_keep(PORT_OPTION_MENU_BACKGROUND, 2);

    port_game_options_settings_write(game);
    port_game_options_settings_write(game);
    check("written once each, the language kept", cJSON_GetArraySize(game) == 6 &&
                                                      cJSON_GetObjectItemCaseSensitive(game, "language") != NULL);
    for (int i = 0; i < PORT_OPTION_COUNT; i++) {
        port_game_option_keep((PortGameOption)i, -1);
    }
    check("forgotten", none_kept());
    port_game_options_settings_read(game);
    check("read back alike", port_game_option_kept(PORT_OPTION_MUSIC) == 0 &&
                                 port_game_option_kept(PORT_OPTION_SOUND) == 128 &&
                                 port_game_option_kept(PORT_OPTION_BRIGHTNESS) == 0x20 &&
                                 port_game_option_kept(PORT_OPTION_HEAD_BOB) == 0 &&
                                 port_game_option_kept(PORT_OPTION_MENU_BACKGROUND) == 2 &&
                                 port_game_option_kept(PORT_OPTION_STEREO) == -1);
    port_game_options_settings_read(NULL);
    check("no \"game\" in the file: nothing kept", none_kept());
    cJSON_Delete(game);
    printf("%d of %d checks failed\n", failed, checked);
    return failed != 0;
}
