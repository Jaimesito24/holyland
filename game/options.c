/* options.c: PC-only. The game's side of its own options in the player menu, and of that menu's Load Game and Quit
   (port/include/port/game_options.h).

   The options are put into game_options, the bytes the game's Options and brightness screens change, and take effect
   as those screens make them. What the player menu keeps goes over them again after a save is read, and once a game
   frame, since a save state brings its own back too.

   Load Game and Quit go through the game's own menu: from play Load Game opens it, and its first page goes on to the
   list of saves; Quit leaves play as that menu's own Quit does (GameStatus.bit9). */
#include <stddef.h>

#include "common.h"
#include "core/game.h"
#include "input/pad.h"
#include "sound/sound.h"
#include "sound/sound_game.h"
#include "port/game_options.h"
#include "port/own_text.h"
#include "port/platform.h"
#include "port/settings.h"

/* The game (or its menu's first page) was there to take what is asked this many vblanks ago at most */
#define HERE_VBLANKS 12
/* What is asked is dropped after this long: 4 s for the game to take it, 10 more for its menu to open */
#define ASK_VBLANKS 240
#define MENU_VBLANKS 600

extern u8 game_options[0x10];
extern GameStatus game_status;
extern u16 forward_button, back_button, turn_right_button, turn_left_button, step_right_button, step_left_button;
extern u16 look_down_button, look_up_button, attack_button, magic_button, action_button, menu_button, shortcut_button;
extern u16 pause_button;

void Input_SetDefaultControls(void);
const char *Quick_WhyNotInPlay(void); /* game/quicksave.c */

/* where in game_options each option is */
static const u8 option_byte[PORT_OPTION_COUNT] = {
    [PORT_OPTION_MUSIC] = 1,      [PORT_OPTION_SOUND] = 2,     [PORT_OPTION_STEREO] = 0,
    [PORT_OPTION_BRIGHTNESS] = 10, [PORT_OPTION_HEAD_BOB] = 5, [PORT_OPTION_VIBRATION] = 6,
    [PORT_OPTION_BARS] = 9,       [PORT_OPTION_MENU_BACKGROUND] = 8,
};

static int playing;
static u64 play_seen, menu_seen, title_seen; /* the vblank play, the menu's first page, a title screen were last there; 0 never */
static PortGameAsk asked;
static u64 asked_until;
static int leaving; /* the menu is fading out to quit */

/* ---- The options ---- */
int port_game_option(PortGameOption option) {
    return game_options[option_byte[option]];
}

/* What is kept into the game's options; with `heard`, the music and the stereo changed at once (a load sets both up
   itself, after its options are read) */
static void apply(int heard) {
    int i;

    if (!port_settings_menu_ready()) {
        return;
    }
    for (i = 0; i < PORT_OPTION_COUNT; i++) {
        int value = port_game_option_kept((PortGameOption)i);

        if (value < 0 || game_options[option_byte[i]] == value) {
            continue;
        }
        game_options[option_byte[i]] = value;
        if (!heard || !Sound_Loaded()) {
            continue;
        }
        if (i == PORT_OPTION_MUSIC) {
            Sound_SetBgmVolume(value);
            Sound_SyncBgmLevel();
            SoundDriver_FlushCommands(); /* (the menu may hold the game paused: game/menu_sounds.c) */
        } else if (i == PORT_OPTION_STEREO) {
            Sound_ApplyStereoOption();
            SoundDriver_FlushCommands();
        }
    }
}

void port_game_option_set(PortGameOption option, int value) {
    port_game_option_keep(option, value);
    port_settings_changed();
    apply(1);
}

void port_game_options_loaded(void) {
    apply(0);
}

void port_game_options_brightness_answered(void) {
    int kept = port_game_option_kept(PORT_OPTION_BRIGHTNESS);
    int value = game_options[option_byte[PORT_OPTION_BRIGHTNESS]];

    if (port_settings_menu_ready() && value != (kept < 0 ? 0x88 : kept)) {
        port_game_option_keep(PORT_OPTION_BRIGHTNESS, value);
        port_settings_changed();
    }
}

/* ---- The buttons ---- */
int port_game_buttons_changed(void) {
    return forward_button != PAD_UP || back_button != PAD_DOWN || turn_right_button != PAD_RIGHT ||
           turn_left_button != PAD_LEFT || step_right_button != PAD_R1 || step_left_button != PAD_L1 ||
           look_down_button != PAD_L2 || look_up_button != PAD_R2 || attack_button != PAD_SQUARE ||
           magic_button != PAD_TRIANGLE || action_button != PAD_CROSS || menu_button != PAD_CIRCLE ||
           shortcut_button != PAD_SELECT || pause_button != PAD_START;
}

void port_game_buttons_reset(void) {
    Input_SetDefaultControls();
}

/* ---- Load Game and Quit ---- */
static int here(u64 seen) {
    return seen != 0 && port_vblank_count() - seen <= HERE_VBLANKS;
}

int port_game_playing(void) {
    return playing;
}

int port_game_escape_opens(void) {
    return here(title_seen) || (here(play_seen) && Quick_WhyNotInPlay() == NULL);
}

const char *port_game_ask_refused(void) {
    if (here(menu_seen)) {
        return NULL;
    }
    if (!here(play_seen)) {
        return OWN_WORD("a menu is open");
    }
    return Quick_WhyNotInPlay();
}

void port_game_ask(PortGameAsk ask) {
    asked = ask;
    asked_until = port_vblank_count() + ASK_VBLANKS;
}

static PortGameAsk ask_waiting(void) {
    if (asked != PORT_ASK_NONE && port_vblank_count() > asked_until) {
        asked = PORT_ASK_NONE;
    }
    return asked;
}

void port_game_options_poll_play(void) {
    playing = 1;
    play_seen = port_vblank_count();
    apply(1);
    if (ask_waiting() == PORT_ASK_NONE || Quick_WhyNotInPlay() != NULL) {
        return;
    }
    if (asked == PORT_ASK_QUIT) {
        asked = PORT_ASK_NONE;
        game_status.bit9 = 1;
    } else {
        game_status.bit2 = TRUE; /* the game's menu opens, as on its button; its first page takes what is asked */
        asked_until = port_vblank_count() + MENU_VBLANKS;
    }
}

void port_game_options_poll_title(void) {
    playing = 0;
    title_seen = port_vblank_count();
    asked = PORT_ASK_NONE;
    leaving = 0;
    apply(1);
}

PortGameAsk port_game_menu_ask(void) {
    PortGameAsk ask = ask_waiting();

    menu_seen = port_vblank_count();
    asked = PORT_ASK_NONE;
    leaving = ask == PORT_ASK_QUIT;
    return ask;
}

void port_game_menu_left(void) {
    if (leaving) {
        leaving = 0;
        game_status.bit9 = 1;
    }
}
