// The game's own options as the player menu's rows (port/include/port/game_options.h): what each row of
// settings_rows.cpp reads, sets and says. The rows themselves stand there, each in the tab it belongs to.
#pragma once

#include <cstdio>

#include "settings_rows.hpp"

extern "C" {
#include "port/game_options.h"
#include "port/own_text.h"
#include "port/platform.h"
#include "port/player_ui.h"
}

namespace ui {

template <PortGameOption option> int get_game_option() {
    return port_game_option(option);
}
template <PortGameOption option> void set_game_option(int value) {
    port_game_option_set(option, value);
}

// The volumes: how full the game's own bar is (128 steps)
inline const NumberRange game_volume_range = {0, 128, 4};
inline void describe_game_volume(int value, char *out, size_t size) {
    std::snprintf(out, size, "%d%%", (value * 100 + 64) / 128);
}

// The brightness against the game's own (0x88)
inline const NumberRange game_brightness_range = {0x20, 0xFC, 4};
inline void describe_game_brightness(int value, char *out, size_t size) {
    std::snprintf(out, size, value == 0x88 ? port_own_text("%d%% (Original)") : "%d%%", (value * 100 + 0x44) / 0x88);
}

// The game's button setup, when the save has another than the first
inline bool game_buttons_changed() {
    return port_game_buttons_changed() != 0;
}
inline void reset_game_buttons() {
    port_game_buttons_reset();
}

// ---- Load Game and Quit to Title Screen ----
inline bool game_playing() {
    return port_game_playing() != 0;
}
// "Not now: a message is open.", or nullptr
inline const char *game_ask_note() {
    static char text[256];
    const char *why = port_game_ask_refused();
    if (why == nullptr) {
        return nullptr;
    }
    std::snprintf(text, sizeof(text), port_own_text("Not now: %s."), port_own_text(why));
    return text;
}
inline void ask_game(PortGameAsk ask) {
    port_game_ask(ask);
    port_player_ui_close();
}
inline void load_game() {
    if (port_game_ask_refused() == nullptr) {
        ask_game(PORT_ASK_LOAD);
    }
}

// Quit takes a second press within this many seconds
constexpr double QUIT_AGAIN_S = 6.0;
inline double quit_pressed_at = -QUIT_AGAIN_S;
inline bool quit_pressed() {
    return port_wall_seconds() - quit_pressed_at < QUIT_AGAIN_S;
}
inline void quit_game() {
    if (port_game_ask_refused() != nullptr) {
        return;
    }
    if (!quit_pressed()) {
        quit_pressed_at = port_wall_seconds();
        return;
    }
    quit_pressed_at = -QUIT_AGAIN_S;
    ask_game(PORT_ASK_QUIT);
}
inline const char *quit_note() {
    const char *why = game_ask_note();
    return why != nullptr ? why : quit_pressed() ? port_own_text("Press again to quit.") : nullptr;
}

} // namespace ui
