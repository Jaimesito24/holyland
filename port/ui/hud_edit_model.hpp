// The HUD layout editor's logic (PLAN 7.13; port/ui/hud_editor.hpp shows it and gives it the input): the pieces' boxes
// in the HUD area, the piece chosen, dragging with snapping, nudges, sizes, Reset, Undo, and Cancel's way back to the
// layout as it was when the editor opened. In HUD pixels (port/include/port/hud_layout.h), through HudLayoutAccess, so
// that tests/hud_layout_test.cpp drives it without the game.
#pragma once

#include <array>
#include <vector>

extern "C" {
#include "port/hud_layout.h"
}

namespace ui {

struct HudBox {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f; // top left and size, HUD pixels in the area
};

// A size, in percent: a piece's own setting's (the minimap's percent of the picture, the quick slots' size), or the
// layout's (the gauges', the enemy bar's: 100 the game's)
struct HudSizeRange {
    float min = 0.0f, max = 0.0f, step = 0.0f;
};

// What the model reads and changes: the game's layout and settings (hud_editor.cpp), or a test's stand-in
class HudLayoutAccess {
public:
    virtual ~HudLayoutAccess() = default;
    virtual PortHudPlace place(int piece) const = 0;
    virtual void set_place(int piece, const PortHudPlace &place) = 0;
    virtual void reset(int piece) = 0;
    // the box the piece was drawn in lately; false when it was not (it is off, or the game does not draw it now)
    virtual bool drawn(int piece, HudBox &box) const = 0;
    // a size kept in a setting of its own: its range (percent); false for none
    virtual bool own_size(int piece, HudSizeRange &range) const = 0;
    virtual float get_own_size(int piece) const = 0;
    virtual void set_own_size(int piece, float percent) = 0;
};

class HudEditModel {
public:
    static constexpr float SNAP = 6.0f;  // HUD pixels: an edge or a middle this near a line goes to it
    static constexpr float GRID = 32.0f; // the grid's spacing, HUD pixels
    static constexpr HudSizeRange LAYOUT_SIZES = {PORT_HUD_SCALE_MIN * 100.0f, PORT_HUD_SCALE_MAX * 100.0f, 5.0f};

    explicit HudEditModel(HudLayoutAccess &layout);

    // The editor opens: the layout kept for Cancel, Undo emptied, the first piece shown chosen
    void begin(float area_width);
    // The HUD area's width now (the window can change shape while the editor is open)
    void set_area_width(float width);
    float area_width() const;

    // ---- The pieces
    bool shown(int piece) const;
    HudBox box(int piece) const; // where it shows now (while dragged: where the drag has it)
    int chosen() const;          // -1: none
    void choose(int piece);
    void choose_next(int step); // the next (1) or the previous (-1) piece shown
    // The piece shown at x, y: the chosen one first, else the smallest there (a box inside a bigger one stays in
    // reach); -1 for none
    int piece_at(float x, float y) const;

    // ---- The pointer (HUD pixels)
    void press(float x, float y);           // on a piece: chosen and held; elsewhere: none chosen
    void drag(float x, float y, bool free); // the held piece follows, snapped unless free
    void release();
    bool dragging() const;
    // the lines the held piece snapped to, across (x) and down (y), or -1
    float guide_x() const;
    float guide_y() const;

    // ---- The keys and the panel's buttons (on the chosen piece)
    void nudge(float dx, float dy);
    bool sizable(int piece) const;
    float size(int piece) const; // percent (sizable pieces)
    void resize(int steps);      // by steps of the size's range
    void reset_chosen();         // back to its own place (and the layout's size), its own setting's size kept
    void reset_all();
    bool can_undo() const;
    void undo();
    void cancel(); // everything as it was at begin
    bool grid() const;
    void set_grid(bool on);

private:
    struct Snapshot {
        std::array<PortHudPlace, PORT_HUD_PIECE_COUNT> places{};
        std::array<float, PORT_HUD_PIECE_COUNT> sizes{};
    };
    enum class Change { none, drag, nudge, resize, reset, reset_all };

    Snapshot take() const;
    void restore(const Snapshot &snapshot);
    // an undo step before a change: one for each drag; a run of nudges or of size steps on one piece is one
    void remember(Change change, int piece);
    // the place of a box (its anchor the nearest of the nine), the piece's layout size kept
    PortHudPlace place_of(int piece, const HudBox &box) const;
    bool size_range(int piece, HudSizeRange &range) const;
    float snap(float at, float size, float room, bool free, float &guide) const;

    HudLayoutAccess &layout_;
    float area_width_ = PORT_HUD_WIDTH_43;
    int chosen_ = -1;
    bool held_ = false;
    bool moved_ = false; // the held piece moved since it was pressed
    float grab_x_ = 0.0f, grab_y_ = 0.0f;
    HudBox drag_box_;
    float guide_x_ = -1.0f, guide_y_ = -1.0f;
    bool grid_ = false;
    Snapshot start_;
    std::vector<Snapshot> undo_;
    Change last_change_ = Change::none;
    int last_piece_ = -1;
};

} // namespace ui
