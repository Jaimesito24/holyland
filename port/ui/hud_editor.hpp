// The HUD layout editor (PLAN 7.13; F1 → Interface → Edit HUD Layout), as World of Warcraft's Edit Mode: the game held
// still under it (game/hud_layout.c), each piece of the HUD outlined with its name over the picture (the health and
// magic gauges, the minimap, the quick slots, the enemy health bar, the ailment timers, the hit log, the FPS counter:
// those that are on), dragged with the mouse (snapping to the edges, the margin, the middle and the grid; Shift: free),
// nudged with the arrow keys or the controller, sized, put back in their own places. A panel, which can be dragged by
// its title, names the piece chosen and has its size, Grid, Reset Piece, Reset All, Undo, Cancel and Done. Done (also
// F1 or Return) keeps the layout in settings.json ("hud_layout"); Cancel (Escape) puts back what was there.
//
// The editor opens only in play: the menu's row closes the menu and asks the game to hold (port_hud_edit_request); it
// opens at the end of the game's next frame in play, or a notice says why not (a message open, the game's own menus).
//
// Its document is port/ui/res/hud_editor.rml (look: hud_editor.rcss), in the player menu's context (player_ui.cpp),
// over the menu's; its logic is HudEditModel (hud_edit_model.hpp). All on the game's thread.
#pragma once

#include <memory>

union SDL_Event;

namespace Rml {
class Context;
}

namespace ui {

class HudEditor {
public:
    HudEditor();
    ~HudEditor();
    HudEditor(const HudEditor &) = delete;
    HudEditor &operator=(const HudEditor &) = delete;

    // Once, after Rml::Initialise and the fonts: its document loaded into context, hidden. False if it did not load.
    bool load(Rml::Context &context);
    // (the menu's Edit HUD Layout, the menu closed) asks the game to hold for the editor
    void start();
    // Closed at once, its changes undone, the game let go (the menu cannot be drawn: an editor nobody sees would hold
    // the game and the input)
    void stop();
    // Asking or open: the keyboard, mouse and controller are the editor's, and the menu draws (port_player_ui_visible)
    bool busy() const;
    bool open() const;
    // Each SDL event while busy; pixels_per_unit: the window's pixels for each of SDL's window units. True when it was
    // the editor's (input, and F1), which nothing else may see.
    bool event(const SDL_Event &event, float pixels_per_unit);
    // Each picture while busy, before the context's Update, for a window width x height pixels: the request answered
    // (or given up), the held direction and the stick, the boxes and the panel written where they changed
    void update(int width, int height);

    struct State; // (hud_editor.cpp's own)

private:
    std::unique_ptr<State> state_;
};

} // namespace ui
