// PLAN 7.13's HUD layout: port/platform/hud_layout.c's arithmetic (the area at each shape, a box placed at each of the
// nine anchors and dropped back, kept inside), its places, its settings.json section read back as written,
// KF4_HUD_SET_AT, the editor's hold; and the editor's logic (port/ui/hud_edit_model.hpp) on stand-in pieces drawn as
// the game draws them: choosing, dragging with snapping and without (Shift) and with the grid, nudges kept inside,
// sizes (the layout's and a setting's), Undo (a run of nudges is one step), Reset, Reset All and Cancel.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "hud_edit_model.hpp"

extern "C" {
#include "cJSON.h"
#include "port/hud_layout.h"
}

// ---- What hud_layout.c reads of the port (port/include/port/host.h, platform.h) ----------------------------------------
static uint64_t vblank = 100;
static int widescreen = 0;
static float squeeze = 1.0f, fraction = 1.0f;

extern "C" int port_widescreen(void) {
    return widescreen;
}
extern "C" float port_widescreen_squeeze(void) {
    return squeeze;
}
extern "C" float port_hud_fraction(void) {
    return fraction;
}
extern "C" uint64_t port_vblank_count(void) {
    return vblank;
}

namespace {

int failures = 0;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

bool near(float a, float b, float tolerance = 0.01f) {
    return std::fabs(a - b) <= tolerance;
}

void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

// ---- hud_layout.c ---------------------------------------------------------------------------------------------------
void test_area() {
    PortHudExtent area = port_hud_extent_of(1.0f, 1.0f); // 4:3
    CHECK(near(area.width, 640.0f) && near(area.left, 0.0f) && near(area.squeeze, 1.0f));
    area = port_hud_extent_of(0.75f, 1.0f); // 16:9, the HUD at the picture's edges
    CHECK(near(area.width, 853.33f));
    area = port_hud_extent_of(0.75f, 0.75f); // 16:9, the HUD in the picture's 4:3 middle
    CHECK(near(area.width, 640.0f) && near(area.left, 80.0f));
    // a 1920 x 1080 picture at 16:9: a HUD pixel is 1080 / 480 across and 1080 / 448 down; the area is the picture
    PortHudToWindow to = port_hud_to_window(port_hud_extent_of(0.75f, 1.0f), 0.0f, 0.0f, 1920.0f, 1080.0f);
    CHECK(near(to.ux, 2.25f) && near(to.uy, 1080.0f / 448.0f) && near(to.x0, 0.0f));
    CHECK(near(853.333f * to.ux, 1920.0f, 0.1f));
    // the HUD in the 4:3 middle of that picture: its left edge 240 pixels in
    to = port_hud_to_window(port_hud_extent_of(0.75f, 0.75f), 0.0f, 0.0f, 1920.0f, 1080.0f);
    CHECK(near(to.x0, 240.0f) && near(640.0f * to.ux, 1440.0f, 0.1f));
    // from the settings: 4:3 without widescreen whatever the squeeze, 768 at 16:10
    squeeze = 0.8333f;
    CHECK(near(port_hud_extent().width, 640.0f));
    widescreen = 1;
    CHECK(near(port_hud_extent().width, 768.0f, 0.1f));
    widescreen = 0;
    squeeze = 1.0f;
}

void test_anchors() {
    const float area = 768.0f, w = 100.0f, h = 40.0f;
    // a box in each third drops to that third's anchor, and is placed back where it was
    const float xs[] = {10.0f, 334.0f, 650.0f}, ys[] = {12.0f, 204.0f, 400.0f};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            PortHudPlace place = {0, 0, 0.0f, 0.0f, 1.0f};
            float x0, y0;
            port_hud_drop_box(&place, area, xs[i], ys[j], w, h);
            CHECK(place.moved == 1 && place.anchor == PORT_HUD_ANCHOR(i, j));
            port_hud_place_box(&place, area, w, h, &x0, &y0);
            CHECK(near(x0, xs[i]) && near(y0, ys[j]));
        }
    }
    // a place in a corner stays in that corner in a wider area: 16 in from the top right at 4:3 and at 16:9
    PortHudPlace top_right = {1, PORT_HUD_ANCHOR(2, 0), -16.0f, 16.0f, 1.0f};
    float x0, y0;
    port_hud_place_box(&top_right, 640.0f, w, h, &x0, &y0);
    CHECK(near(x0, 640.0f - 16.0f - w) && near(y0, 16.0f));
    port_hud_place_box(&top_right, 853.33f, w, h, &x0, &y0);
    CHECK(near(x0, 853.33f - 16.0f - w) && near(y0, 16.0f));
    // kept inside; a box wider than the area centred on it
    PortHudPlace far = {1, PORT_HUD_ANCHOR(0, 0), 900.0f, -50.0f, 1.0f};
    port_hud_place_box(&far, 640.0f, w, h, &x0, &y0);
    CHECK(near(x0, 640.0f - w) && near(y0, 0.0f));
    port_hud_place_box(&far, 640.0f, 700.0f, h, &x0, &y0);
    CHECK(near(x0, -30.0f));
}

void test_places() {
    port_hud_reset_all();
    CHECK(!port_hud_any_moved());
    unsigned before = port_hud_changes();
    PortHudPlace place = {0, PORT_HUD_ANCHOR(1, 2), 0.0f, -16.0f, 9.0f};
    port_hud_set_place(PORT_HUD_ENEMY_BAR, place);
    PortHudPlace got = port_hud_place(PORT_HUD_ENEMY_BAR);
    CHECK(got.moved == 1 && got.anchor == PORT_HUD_ANCHOR(1, 2) && near(got.y, -16.0f));
    CHECK(near(got.scale, PORT_HUD_SCALE_MAX)); // (its size kept within the layout's sizes)
    port_hud_set_place(PORT_HUD_MINIMAP, place);
    CHECK(near(port_hud_place(PORT_HUD_MINIMAP).scale, 1.0f)); // (its size is its own setting's)
    CHECK(port_hud_changes() == before + 2 && port_hud_any_moved());
    port_hud_reset(PORT_HUD_ENEMY_BAR);
    got = port_hud_place(PORT_HUD_ENEMY_BAR);
    CHECK(!got.moved && near(got.scale, 1.0f));
    port_hud_reset_all();
    CHECK(!port_hud_any_moved());
    CHECK(std::strcmp(port_hud_piece_key(PORT_HUD_FPS), "fps_counter") == 0 && *port_hud_piece_name(99) == '\0');
}

void test_settings() {
    port_hud_reset_all();
    PortHudPlace gauges = {1, PORT_HUD_ANCHOR(2, 0), -16.04f, 16.0f, 1.25f};
    PortHudPlace fps = {1, PORT_HUD_ANCHOR(0, 2), 16.0f, -16.0f, 1.0f};
    port_hud_set_place(PORT_HUD_GAUGES, gauges);
    port_hud_set_place(PORT_HUD_FPS, fps);
    cJSON *section = cJSON_CreateObject();
    cJSON_AddItemToObject(section, "minimap", cJSON_CreateString("left from before"));
    port_hud_layout_settings_write(section);
    char *text = cJSON_PrintUnformatted(section);
    CHECK(std::strstr(text, "\"gauges\":{\"anchor\":\"top right\",\"x\":-16,\"y\":16,\"scale\":1.25}") != nullptr);
    CHECK(std::strstr(text, "\"fps_counter\":{\"anchor\":\"bottom left\",\"x\":16,\"y\":-16}") != nullptr);
    CHECK(std::strstr(text, "minimap") == nullptr); // (a piece in its own place is not written; an old entry goes)
    cJSON_free(text);
    port_hud_reset_all();
    port_hud_layout_settings_read(section);
    PortHudPlace got = port_hud_place(PORT_HUD_GAUGES);
    CHECK(got.moved && got.anchor == PORT_HUD_ANCHOR(2, 0) && near(got.x, -16.0f) && near(got.scale, 1.25f));
    CHECK(port_hud_place(PORT_HUD_FPS).moved && !port_hud_place(PORT_HUD_MINIMAP).moved);
    // an entry it cannot read leaves that piece in its own place; no section, every piece
    cJSON *bad = cJSON_Parse("{\"gauges\": {\"anchor\": \"upper left\", \"x\": 1, \"y\": 2},"
                             " \"timers\": {\"anchor\": \"left\", \"x\": 3}}");
    port_hud_layout_settings_read(bad);
    CHECK(!port_hud_place(PORT_HUD_GAUGES).moved && !port_hud_place(PORT_HUD_TIMERS).moved);
    port_hud_set_place(PORT_HUD_GAUGES, gauges);
    port_hud_layout_settings_read(nullptr);
    CHECK(!port_hud_any_moved());
    cJSON_Delete(section);
    cJSON_Delete(bad);
}

void test_set_at() {
    port_hud_reset_all();
    set_env("KF4_HUD_SET_AT", "200:enemy_bar:bottom:0:-16:1.5,250:bad,300:minimap:top_left:16:100");
    vblank = 150;
    port_hud_test_poll();
    CHECK(!port_hud_any_moved());
    vblank = 260;
    port_hud_test_poll();
    PortHudPlace bar = port_hud_place(PORT_HUD_ENEMY_BAR);
    CHECK(bar.moved && bar.anchor == PORT_HUD_ANCHOR(1, 2) && near(bar.y, -16.0f) && near(bar.scale, 1.5f));
    CHECK(!port_hud_place(PORT_HUD_MINIMAP).moved);
    vblank = 300;
    port_hud_test_poll();
    PortHudPlace minimap = port_hud_place(PORT_HUD_MINIMAP);
    CHECK(minimap.moved && minimap.anchor == PORT_HUD_ANCHOR(0, 0) && near(minimap.y, 100.0f));
    vblank = 100;
    port_hud_reset_all();
}

void test_editing_and_drawn() {
    CHECK(!port_hud_editing() && !port_hud_edit_requested());
    port_hud_edit_request();
    CHECK(port_hud_edit_requested());
    port_hud_edit_refuse("a message is open");
    CHECK(!port_hud_edit_requested());
    const char *why = port_hud_edit_refused();
    CHECK(why != nullptr && std::strcmp(why, "a message is open") == 0);
    CHECK(port_hud_edit_refused() == nullptr); // (taken)
    port_hud_edit_request();
    port_hud_edit_begin();
    CHECK(port_hud_editing() && !port_hud_edit_requested());
    port_hud_edit_end();
    CHECK(!port_hud_editing());

    float box[4];
    CHECK(port_hud_drawn_box(PORT_HUD_HIT_LOG, box) == 0); // (never drawn)
    vblank = 123;
    port_hud_drawn(PORT_HUD_HIT_LOG, 1.0f, 2.0f, 3.0f, 4.0f);
    CHECK(port_hud_drawn_box(PORT_HUD_HIT_LOG, box) == 123 && near(box[0], 1.0f) && near(box[3], 4.0f));
    vblank = 100;
}

// ---- The editor's logic ---------------------------------------------------------------------------------------------
// Pieces as the game draws them: in their own place until moved, then where the layout puts them, the layout's size
// for the gauges and the enemy bar, the minimap's and the quick slots' from their settings
class GamePieces final : public ui::HudLayoutAccess {
public:
    struct Piece {
        float w, h, x, y; // its size at 100%, its own place's top left
    };
    float area_width = 640.0f;
    float minimap_percent = 25.0f, slots_percent = 100.0f;
    bool off[PORT_HUD_PIECE_COUNT] = {};
    Piece pieces[PORT_HUD_PIECE_COUNT] = {
        {218.0f, 90.0f, 16.0f, 16.0f},   // the gauges
        {0.0f, 0.0f, 504.0f, 72.0f},     // the minimap (its size its percent of the picture)
        {150.0f, 110.0f, 16.0f, 322.0f}, // the quick slots
        {200.0f, 24.0f, 220.0f, 16.0f},  // the enemy bar
        {120.0f, 60.0f, 504.0f, 200.0f}, // the timers
        {220.0f, 120.0f, 8.0f, 320.0f},  // the hit log
        {30.0f, 16.0f, 594.0f, 14.0f},   // the FPS counter
    };

    PortHudPlace place(int piece) const override {
        return port_hud_place(piece);
    }
    void set_place(int piece, const PortHudPlace &place) override {
        port_hud_set_place(piece, place);
    }
    void reset(int piece) override {
        port_hud_reset(piece);
    }
    bool drawn(int piece, ui::HudBox &box) const override {
        if (off[piece]) {
            return false;
        }
        Piece p = pieces[piece];
        float w = p.w, h = p.h;
        if (piece == PORT_HUD_MINIMAP) {
            w = 480.0f * minimap_percent / 100.0f;
            h = 448.0f * minimap_percent / 100.0f;
        } else if (piece == PORT_HUD_QUICK_SLOTS) {
            w *= slots_percent / 100.0f;
            h *= slots_percent / 100.0f;
        }
        PortHudPlace place = port_hud_place(piece);
        if (place.moved) {
            w *= place.scale;
            h *= place.scale;
            port_hud_place_box(&place, area_width, w, h, &box.x, &box.y);
        } else {
            box.x = p.x;
            box.y = p.y;
        }
        box.w = w;
        box.h = h;
        return true;
    }
    bool own_size(int piece, ui::HudSizeRange &range) const override {
        if (piece == PORT_HUD_MINIMAP) {
            range = {10.0f, 45.0f, 1.0f};
            return true;
        }
        if (piece == PORT_HUD_QUICK_SLOTS) {
            range = {40.0f, 100.0f, 5.0f};
            return true;
        }
        return false;
    }
    float get_own_size(int piece) const override {
        return piece == PORT_HUD_MINIMAP ? minimap_percent : slots_percent;
    }
    void set_own_size(int piece, float percent) override {
        (piece == PORT_HUD_MINIMAP ? minimap_percent : slots_percent) = percent;
    }
};

void test_editor_choosing() {
    port_hud_reset_all();
    GamePieces game;
    game.off[PORT_HUD_GAUGES] = true;
    ui::HudEditModel model(game);
    model.begin(640.0f);
    CHECK(model.chosen() == PORT_HUD_MINIMAP); // (the first piece shown)
    model.choose_next(1);
    CHECK(model.chosen() == PORT_HUD_QUICK_SLOTS);
    model.choose_next(-1);
    model.choose_next(-1);
    CHECK(model.chosen() == PORT_HUD_FPS); // (round the end, past the piece that is off)
    model.choose(PORT_HUD_GAUGES);
    CHECK(model.chosen() == -1);
    // the pointer: the smallest piece under it, the chosen one first
    game.pieces[PORT_HUD_FPS] = {30.0f, 16.0f, 520.0f, 80.0f}; // (inside the minimap: 504 to 624, 72 to 184)
    CHECK(model.piece_at(530.0f, 85.0f) == PORT_HUD_FPS);
    model.choose(PORT_HUD_MINIMAP);
    CHECK(model.piece_at(530.0f, 85.0f) == PORT_HUD_MINIMAP);
    model.press(300.0f, 300.0f); // nothing there: none chosen
    CHECK(model.chosen() == -1 && !model.dragging());
}

void test_editor_drag() {
    port_hud_reset_all();
    GamePieces game;
    ui::HudEditModel model(game);
    model.begin(640.0f);
    // the gauges (16, 16, 218 x 90), held 84 and 34 into them
    model.press(100.0f, 50.0f);
    CHECK(model.chosen() == PORT_HUD_GAUGES && model.dragging());
    model.drag(100.0f, 50.0f, false);
    CHECK(!port_hud_place(PORT_HUD_GAUGES).moved && !model.can_undo()); // (not moved: nothing changes)
    // to 410, 176: 4 from the right margin's place (406) and 3 from the middle's (179), so snapped to both
    model.drag(84.0f + 410.0f, 34.0f + 176.0f, false);
    ui::HudBox b = model.box(PORT_HUD_GAUGES);
    CHECK(near(b.x, 406.0f) && near(b.y, 179.0f));
    CHECK(near(model.guide_x(), 624.0f) && near(model.guide_y(), 224.0f));
    PortHudPlace p = port_hud_place(PORT_HUD_GAUGES);
    CHECK(p.moved && p.anchor == PORT_HUD_ANCHOR(2, 1) && near(p.x, -16.0f) && near(p.y, 0.0f));
    // Shift: free
    model.drag(84.0f + 410.0f, 34.0f + 176.0f, true);
    b = model.box(PORT_HUD_GAUGES);
    CHECK(near(b.x, 410.0f) && near(b.y, 176.0f) && model.guide_x() < 0.0f && model.guide_y() < 0.0f);
    // kept inside: dragged far past the bottom left
    model.drag(-500.0f, 900.0f, true);
    b = model.box(PORT_HUD_GAUGES);
    CHECK(near(b.x, 0.0f) && near(b.y, 358.0f));
    model.release();
    CHECK(!model.dragging());
    b = model.box(PORT_HUD_GAUGES); // (drawn where the layout put it)
    CHECK(near(b.x, 0.0f) && near(b.y, 358.0f));
    // with the grid: to 130, 330, its left 2 from a grid line (128), its bottom 4 from one (416)
    model.set_grid(true);
    model.press(10.0f, 400.0f); // (the gauges, chosen, over the hit log)
    CHECK(model.chosen() == PORT_HUD_GAUGES);
    model.drag(10.0f + 130.0f, 42.0f + 330.0f, false);
    b = model.box(PORT_HUD_GAUGES);
    CHECK(near(b.x, 128.0f) && near(b.y, 326.0f) && near(model.guide_x(), 128.0f) && near(model.guide_y(), 416.0f));
    model.release();
    // two drags, two steps back
    model.undo();
    b = model.box(PORT_HUD_GAUGES);
    CHECK(near(b.x, 0.0f) && near(b.y, 358.0f));
    model.undo();
    CHECK(!port_hud_place(PORT_HUD_GAUGES).moved && !model.can_undo());
}

void test_editor_keys() {
    port_hud_reset_all();
    GamePieces game;
    ui::HudEditModel model(game);
    model.begin(640.0f);
    model.choose(PORT_HUD_ENEMY_BAR); // 220, 16, 200 x 24
    model.nudge(1.0f, 0.0f);
    model.nudge(1.0f, 0.0f);
    model.nudge(0.0f, -1.0f);
    ui::HudBox b = model.box(PORT_HUD_ENEMY_BAR);
    CHECK(port_hud_place(PORT_HUD_ENEMY_BAR).moved && near(b.x, 222.0f) && near(b.y, 15.0f));
    // past the top: kept inside, and back down at the first nudge (no dead space beyond the edge)
    for (int i = 0; i < 40; i++) {
        model.nudge(0.0f, -1.0f);
    }
    CHECK(near(model.box(PORT_HUD_ENEMY_BAR).y, 0.0f));
    model.nudge(0.0f, 1.0f);
    CHECK(near(model.box(PORT_HUD_ENEMY_BAR).y, 1.0f));
    // a run of nudges is one step back
    model.undo();
    CHECK(!port_hud_place(PORT_HUD_ENEMY_BAR).moved && !model.can_undo());
    // the layout's size, from its own place, about its nearest anchor (the top middle: it grows down and both ways)
    model.resize(2);
    PortHudPlace p = port_hud_place(PORT_HUD_ENEMY_BAR);
    b = model.box(PORT_HUD_ENEMY_BAR);
    CHECK(p.moved && near(p.scale, 1.1f) && near(model.size(PORT_HUD_ENEMY_BAR), 110.0f));
    CHECK(near(b.w, 220.0f) && near(b.x + b.w * 0.5f, 320.0f) && near(b.y, 16.0f));
    model.resize(100);
    CHECK(near(model.size(PORT_HUD_ENEMY_BAR), 200.0f));
    // a setting's size: the minimap's percent of the picture
    model.choose(PORT_HUD_MINIMAP);
    model.resize(-3);
    CHECK(near(game.minimap_percent, 22.0f) && near(model.size(PORT_HUD_MINIMAP), 22.0f));
    model.resize(-100);
    CHECK(near(game.minimap_percent, 10.0f));
    CHECK(!model.sizable(PORT_HUD_TIMERS) && model.sizable(PORT_HUD_QUICK_SLOTS) && model.sizable(PORT_HUD_GAUGES));
    // Reset: back in its own place; Reset All: every piece; Cancel: everything as at the start, the setting too
    model.choose(PORT_HUD_ENEMY_BAR);
    model.reset_chosen();
    CHECK(!port_hud_place(PORT_HUD_ENEMY_BAR).moved);
    model.undo();
    CHECK(port_hud_place(PORT_HUD_ENEMY_BAR).moved && near(model.size(PORT_HUD_ENEMY_BAR), 200.0f));
    model.reset_all();
    CHECK(!port_hud_any_moved());
    model.cancel();
    CHECK(!port_hud_any_moved() && near(game.minimap_percent, 25.0f) && !model.can_undo());
    // a wider area (16:10): a piece moved to a corner stays in it
    model.choose(PORT_HUD_FPS);
    for (int i = 0; i < 30; i++) {
        model.nudge(1.0f, 0.0f); // (to the right edge: anchored at the top right)
    }
    game.area_width = 768.0f;
    model.set_area_width(768.0f);
    b = model.box(PORT_HUD_FPS);
    CHECK(near(b.x + b.w, 768.0f));
    port_hud_reset_all();
}

} // namespace

int main() {
    test_area();
    test_anchors();
    test_places();
    test_settings();
    test_set_at();
    test_editing_and_drawn();
    test_editor_choosing();
    test_editor_drag();
    test_editor_keys();
    if (failures != 0) {
        std::printf("hud_layout_test: %d failed\n", failures);
        return 1;
    }
    std::printf("hud_layout_test: all passed\n");
    return 0;
}
