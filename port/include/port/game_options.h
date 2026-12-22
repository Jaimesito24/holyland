/* The game's own options in the player menu (F1), which stands in for the game's System Config: what that screen's
   Options, button setup and brightness pages set are rows of the player menu (port/ui/game_option_rows.hpp), and its
   Load and Quit are rows of the General tab.

   The options are bytes of the game's option block (game_options, save/save_state.c), kept in every save. One chosen
   in the player menu is also kept in settings.json's "game" (port/platform/game_options.c) and put back after a load,
   so it holds for every save; one never chosen there stays as the save has it.

   Without the player menu (a scripted run, the developers' renderer and presenter) none of this is in effect:
   the game's own screens are there, and the options are the save's alone. KF4_SETTINGS_MENU=1 stands in for the
   player menu in a test without a window: what would open it is logged instead. */
#ifndef PORT_GAME_OPTIONS_H
#define PORT_GAME_OPTIONS_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PORT_OPTION_MUSIC,           /* 0 to 128 in steps of 4 (64) */
    PORT_OPTION_SOUND,           /* the sound effects, the same */
    PORT_OPTION_STEREO,          /* 1 stereo, 0 mono (1) */
    PORT_OPTION_BRIGHTNESS,      /* the picture times this / 128: 0x20 to 0xFC in steps of 4 (0x88) */
    PORT_OPTION_HEAD_BOB,        /* 0 or 1 (1) */
    PORT_OPTION_VIBRATION,       /* 0 or 1 (1) */
    PORT_OPTION_BARS,            /* the health and magic gauges: 0 or 1 (1) */
    PORT_OPTION_MENU_BACKGROUND, /* 0 to 2 (0) */
    PORT_OPTION_COUNT
} PortGameOption;

/* What the player menu asks of the game */
typedef enum {
    PORT_ASK_NONE,
    PORT_ASK_LOAD, /* the game's list of the save points' saves */
    PORT_ASK_QUIT, /* back to the title screen */
} PortGameAsk;

/* ---- What settings.json keeps (port/platform/game_options.c) ---- */
/* The option as chosen in the player menu, or -1: never chosen */
int port_game_option_kept(PortGameOption option);
/* Keeps it, clamped and on a whole step; -1 forgets it */
void port_game_option_keep(PortGameOption option, int value);
void port_game_options_settings_read(const void *game); /* settings.json's "game" (a cJSON *) */
void port_game_options_settings_write(void *game);

/* ---- The player menu as the settings screen (port/platform/game_options.c) ---- */
/* 1 when the player menu stands in for the game's settings screens */
int port_settings_menu_ready(void);
/* Opens it on the tab of that id at the next vblank. 0 when it does not stand in: the game's own screen, then */
int port_settings_menu_open(const char *tab_id);

/* ---- The game's side (game/options.c; the game's thread) ---- */
/* The option now */
int port_game_option(PortGameOption option);
/* (the player menu) chosen: kept, and in effect at once */
void port_game_option_set(PortGameOption option, int value);
/* 1 when a button does something else than at first: the save's buttons were changed on the game's own screen */
int port_game_buttons_changed(void);
void port_game_buttons_reset(void);
/* 1 while a game is played, its menus included; 0 on the title screen */
int port_game_playing(void);
/* 1 where Escape opens the player menu: in play with the player in control, and on the title screens. 0 where it is the
   game's Back: its menus, a message, an event */
int port_game_escape_opens(void);
/* Why the game cannot load or quit now, in English (port_own_text), or NULL when it can: in play, or on the first page
   of the game's menu */
const char *port_game_ask_refused(void);
/* Taken by the game within a few seconds, or dropped */
void port_game_ask(PortGameAsk ask);

/* (game/quicksave.c) once a game frame in play, and once a frame on the title screens */
void port_game_options_poll_play(void);
void port_game_options_poll_title(void);
/* (core/game_loop.c, patched) a save was read into the game: what is kept goes over its options */
void port_game_options_loaded(void);
/* (main.c, patched) a new game's brightness picture was answered: kept, when it changed something */
void port_game_options_brightness_answered(void);
/* (ui/menu_screens.c, patched: the main page of the game's menu, once a frame while it takes input) what the player
   menu asked for, now the page's to do */
PortGameAsk port_game_menu_ask(void);
/* (the same page, once it has faded out to end the menu) leaves the game when that is what was asked */
void port_game_menu_left(void);

#ifdef __cplusplus
}
#endif

#endif
