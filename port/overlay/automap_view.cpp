// The automap mod's drawing (port/include/port/automap.h, docs/port/AUTOMAP.md): a corner minimap while
// playing and the full map on the Map key (M), drawn with Dear ImGui over the game's picture, in the look of
// the KF3 port's automap (kfii-recomp, patches/Map/AutomapView*.cs): walkable floors filled and shaded by
// their height against the player's (lower is darker), a light band where they meet walls, water blue, lava
// orange, poison green, the void hatched grey, markers with icons, and a label for the marker under the mouse.
//
// The full map holds the game while it is open (port_automap_holds_game) and takes the mouse: the wheel
// zooms toward the cursor, a left drag moves, a right click fits the map again. The map key or Escape closes
// it. Everything here runs on the game's thread, inside the overlay's ImGui frame.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "imgui.h"

#include "port/own_text.h"

extern "C" {
#include "port/automap.h"
#include "port/controls.h"
#include "port/host.h"
#include "port/hud_layout.h"
#include "port/hud_fade.h"
#include "port/platform.h"
#include "port/player_ui.h"
}

#include "automap_view.h"
#include "stats_menus.h"

namespace {

// ---- Looks ---------------------------------------------------------------------------------------------
ImU32 col(int r, int g, int b, float a = 1.0f) {
    a = a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a;
    return IM_COL32(r, g, b, (int)(a * 255.0f + 0.5f));
}

ImU32 fade(ImU32 c, float alpha) {
    if (alpha >= 0.999f)
        return c;
    return (c & 0x00FFFFFFu) | ((ImU32)((float)(c >> 24) * alpha) << 24);
}

// The map is drawn like a map on parchment (asked 2026-12-02): the blank sheet a darker parchment, the floors a lighter
// one (floor_colour), walls and edges in sepia ink, water, lava, poison and acid as washes, the void a dark wash hatched
// in ink. Mid tones: the minimap sits over a dark game.
struct Palette {
    ImU32 wall = col(46, 32, 22), water = col(84, 122, 150), fire = col(176, 72, 36);
    ImU32 poison = col(102, 132, 60), hurt = col(136, 80, 126);
    ImU32 death = col(74, 58, 44), hatch = col(36, 25, 17, 0.9f), sheet = col(104, 88, 64);
    ImU32 door = col(190, 120, 50), locked = col(210, 60, 50), chest = col(230, 170, 60), found_door = col(90, 200, 140);
    ImU32 person = col(255, 60, 170), outline = col(0, 0, 0, 0.8f), save = col(80, 220, 230);
    ImU32 exit = col(250, 250, 255), secret = col(170, 90, 220), item = col(250, 220, 90);
    ImU32 enemy = col(235, 50, 50), barrel = col(150, 95, 50), barrel_rim = col(225, 190, 140);
    ImU32 bone = col(225, 220, 200), stone = col(170, 170, 175), trap = col(220, 50, 40);
    ImU32 lever = col(120, 190, 240), pedestal = col(240, 200, 80), passage = col(205, 150, 255);
    ImU32 text = col(240, 230, 210), frame = col(200, 180, 130);
};
const Palette palette;

// the automap's words in the game's own Mincho, as in the player menu (already among the overlay's fonts, for the stats
// mod: stats_menus_font), else ImGui's own
ImFont *map_font() {
    ImFont *f = stats_menus_font();
    return f != nullptr ? f : ImGui::GetFont();
}

// Screen up is the world's +z, as on the game's own picture maps (the Caretaker's Map puts the player at
// y = 273 - z * k: MapViewer_LocateOnCaretakersMap); the King's Map turns with the player instead.
const float ZSIGN = -1.0f;

// ---- State --------------------------------------------------------------------------------------------
bool full_was_open;
bool shot_open;           // KF4_OVERLAY_SHOT's map
int shown_browsed = -1;   // the map the full map showed last (port_automap_browsing), to fit it again when it changes
std::vector<std::string> test_browse; // KF4_AUTOMAP_BROWSE: a step for each test picture of the full map
size_t test_browse_next;
bool test_browse_read;

// the markers drawn: the player's map's, or the browsed map's on the full map
const PortAutomapMarker *shown_list;
int shown_count;
float zoom = 1.0f;        // the full map's zoom (1 fits what has been seen)
float centre_x, centre_z; // its centre, in world units
bool centred;             // moved by the player from the fitted centre
bool test_hover_read;
bool test_hover;
float test_hover_x, test_hover_z;

// The levels. Passages at different heights overlap on a plan seen from above; the level shown (the
// player's, his slice) is drawn in full, the others greyed and darkened the further they are from its
// height, and the slice's edges cast a dark shadow onto the levels beside and under it, so that a passage
// running under another does not look joined to it. A slice is the floor connected to the player's: from
// the layers under his feet to the layers of the cells beside them within a step of CLIMB (as the reveal's
// rays walk the floor), staying within SLICE_BAND of his height; walls bound it. On the full map PgUp and
// PgDn (or Shift with the wheel) show the levels above and below, Home his own again.
const int CLIMB = 150;      // the most the floor rises or falls from cell to cell within a level
const int SLICE_BAND = 700; // and at most this far from the level's height

int view_level;      // the full map's level: 0 the player's, n levels above (+) or below (-) it
int view_level_y;    // its height, worked out when view_level changes
long long view_level_seed; // and the cell its slice grows from
bool view_level_set; // view_level_y is worked out
bool test_level_read;
int test_level;      // KF4_AUTOMAP_LEVEL: the level the test picture of the full map shows
float test_zoom;     // KF4_AUTOMAP_ZOOM=zoom[,x,z]: the test picture's zoom, centred on the player or on x, z (1 or
                     // less: fitted)
float test_zoom_x, test_zoom_z;
bool test_zoom_at;

// the colours of the cells, kept while nothing they depend on changes
struct Cache {
    unsigned version = ~0u;
    int map = -1;
    int band = 0x7FFFFFFF;
    int reveal = -1;
    long long seed = -2;        // the player's cell the slice grew from (-1: from the height alone)
    std::vector<ImU32> colours; // 0: nothing drawn
    std::vector<uint8_t> chasm; // cells hatched as the void
    std::vector<uint8_t> open;  // cells drawn as floor (for the edges)
    std::vector<uint8_t> fog;   // cells not drawn that hold a floor not seen yet: the fog's frontier, no edge
    std::vector<uint8_t> level; // 1: what the cell shows is of the slice
    std::vector<int16_t> shown_y; // the height of what the cell shows (NO_Y: nothing)
    std::vector<uint8_t> cross_x; // where the outline crosses from the cell's centre to the next in x, 0 to 255
    std::vector<uint8_t> cross_z; // and in z (smooth_outlines; only where their colours differ)
    int x0, z0, x1, z1;         // what is drawn, in cells (x1 < x0: nothing)
    int py = 0;                 // the height of the level shown
    unsigned walls = 0;         // hidden_walls_key of the markers it was made with
} cache;

// ---- The cells ------------------------------------------------------------------------------------------
int chosen_layer(const PortAutomapPlan *p, int i, int j, int py) {
    const PortAutomapLayer *l = &p->layers[((size_t)j * p->width + i) * PORT_AUTOMAP_LAYERS];
    int last = -1;

    for (int n = 0; n < PORT_AUTOMAP_LAYERS && l[n].y != PORT_AUTOMAP_NO_Y; n++) {
        if (l[n].flags & PORT_AUTOMAP_FAR)
            continue;
        if (l[n].y >= py - 400)
            return n;
        last = n;
    }
    return last;
}

bool layer_visible(const PortAutomapPlan *p, size_t cell, int n) {
    return port_automap.reveal || (p->seen[cell] & (1u << n));
}

// a floor: parchment, darker the lower it is than the player (and a little lighter higher), in 9 steps
ImU32 floor_colour(int y, int py) {
    int d = y - py; // positive is lower
    int step = (int)std::lround((double)d / 350.0);
    step = step < -4 ? -4 : step > 4 ? 4 : step;
    int k = step > 0 ? -step * 13 : -step * 8;
    return col(184 + k, 164 + k, 124 + k);
}

// a colour of another level than the one shown: faded toward the sheet, like pencil, the more the further it is; a
// hazard (water, lava, poison) keeps more of its colour, to be told apart still
ImU32 other_level(ImU32 c, int dy, bool hazard) {
    float k = dy < 700 ? 0.42f : dy < 1400 ? 0.34f : 0.26f;
    if (hazard)
        k = k + 0.2f;
    float r = (float)(c & 0xFF), g = (float)((c >> 8) & 0xFF), b = (float)((c >> 16) & 0xFF);
    float grey = (r + g + b) / 3.0f;
    r = grey + (r - grey) * 0.6f;
    g = grey + (g - grey) * 0.6f;
    b = grey + (b - grey) * 0.6f;
    float sr = 104.0f, sg = 88.0f, sb = 64.0f; // (the sheet)
    return IM_COL32((int)(sr + (r - sr) * k), (int)(sg + (g - sg) * k), (int)(sb + (b - sb) * k), (int)(c >> 24));
}

// the slice at height y: the layers connected to the seeds (the layers within CLIMB of y in the seed cell
// and the cells around it; with no seed cell, or none there, every such layer of the map) without climbing
// more than CLIMB from cell to cell or leaving SLICE_BAND of y; a wall or the void is reached, not crossed
std::vector<uint8_t> slice_of(const PortAutomapPlan *p, long long seed_cell, int y) {
    size_t cells = (size_t)p->width * p->height;
    std::vector<uint8_t> in(cells * PORT_AUTOMAP_LAYERS, 0);
    std::vector<uint32_t> todo;
    auto passable = [](const PortAutomapLayer &l) { return !(l.flags & PORT_AUTOMAP_WALL) && l.kind != PORT_AUTOMAP_DEATH; };
    auto seed = [&](size_t cell) {
        const PortAutomapLayer *l = &p->layers[cell * PORT_AUTOMAP_LAYERS];
        for (int n = 0; n < PORT_AUTOMAP_LAYERS && l[n].y != PORT_AUTOMAP_NO_Y; n++)
            if (!(l[n].flags & PORT_AUTOMAP_FAR) && passable(l[n]) && std::abs(l[n].y - y) <= CLIMB) {
                in[cell * PORT_AUTOMAP_LAYERS + n] = 1;
                todo.push_back((uint32_t)(cell * PORT_AUTOMAP_LAYERS + n));
            }
    };
    if (seed_cell >= 0) {
        int si = (int)(seed_cell % p->width), sj = (int)(seed_cell / p->width);
        for (int dj = -1; dj <= 1; dj++)
            for (int di = -1; di <= 1; di++)
                if (si + di >= 0 && sj + dj >= 0 && si + di < p->width && sj + dj < p->height)
                    seed((size_t)(sj + dj) * p->width + si + di);
    }
    if (todo.empty())
        for (size_t cell = 0; cell < cells; cell++)
            seed(cell);
    const int di[4] = {1, -1, 0, 0}, dj[4] = {0, 0, 1, -1};
    while (!todo.empty()) {
        uint32_t node = todo.back();
        todo.pop_back();
        const PortAutomapLayer &l = p->layers[node];
        if (!passable(l))
            continue;
        size_t cell = node / PORT_AUTOMAP_LAYERS;
        int i = (int)(cell % p->width), j = (int)(cell / p->width);
        for (int k = 0; k < 4; k++) {
            int ii = i + di[k], jj = j + dj[k];
            if (ii < 0 || jj < 0 || ii >= p->width || jj >= p->height)
                continue;
            size_t o = (size_t)jj * p->width + ii;
            const PortAutomapLayer *m = &p->layers[o * PORT_AUTOMAP_LAYERS];
            for (int n = 0; n < PORT_AUTOMAP_LAYERS && m[n].y != PORT_AUTOMAP_NO_Y; n++) {
                size_t to = o * PORT_AUTOMAP_LAYERS + n;
                if (in[to] || (m[n].flags & PORT_AUTOMAP_FAR) || std::abs(m[n].y - l.y) > CLIMB || std::abs(m[n].y - y) > SLICE_BAND)
                    continue;
                in[to] = 1;
                todo.push_back((uint32_t)to);
            }
        }
    }
    return in;
}

// A hidden door not found yet (a PORT_AUTOMAP_MARK_WALL marker, along its leaf): its doorway, the recess before
// and behind it and the frame round it, is drawn as the plain wall beside it is, cell for cell, so that nothing
// shows where it is. A cell is the doorway's when the floor plan has no room at its distance from the leaf a
// little beyond both ends of the leaf (the wall goes on there, room_at); it takes the look of the cell at the
// same distance from the leaf beyond the nearer end
const float HIDDEN_FRAME = 1.0f, HIDDEN_BEYOND = 2.5f, HIDDEN_DEPTH = 4.0f; // in cells

bool plan_floor_at(const PortAutomapPlan *p, float x, float z, int y) {
    int i = (int)std::floor((x - p->x0) / PORT_AUTOMAP_CELL), j = (int)std::floor((z - p->z0) / PORT_AUTOMAP_CELL);
    if (i < 0 || j < 0 || i >= p->width || j >= p->height)
        return false;
    const PortAutomapLayer *l = &p->layers[((size_t)j * p->width + i) * PORT_AUTOMAP_LAYERS];
    for (int n = 0; n < PORT_AUTOMAP_LAYERS && l[n].y != PORT_AUTOMAP_NO_Y; n++)
        if (std::abs(l[n].y - y) <= 200 && !(l[n].flags & PORT_AUTOMAP_WALL) && l[n].kind != PORT_AUTOMAP_DEATH)
            return true;
    return false;
}

// a room's floor at (x, z): plan floor there that runs on for HIDDEN_ROOM cells along (nx, nz) (both ways when
// both), not a strip inside a wall (a hollow wall's floor between its two faces)
const int HIDDEN_ROOM = 3;

bool room_at(const PortAutomapPlan *p, float x, float z, float nx, float nz, int y, bool both) {
    const float C = PORT_AUTOMAP_CELL;
    int run = 0;
    for (int way = 0; way < (both ? 2 : 1); way++) {
        float sx = way ? -nx : nx, sz = way ? -nz : nz;
        for (int k = way; k < HIDDEN_ROOM && plan_floor_at(p, x + sx * k * C, z + sz * k * C, y); k++)
            run++;
    }
    return run >= HIDDEN_ROOM;
}

unsigned hidden_walls_key() {
    unsigned key = 2166136261u;
    for (int k = 0; k < shown_count; k++)
        if (shown_list[k].flags & PORT_AUTOMAP_MARK_WALL)
            key = (key ^ (unsigned)(int)(shown_list[k].x * 7.0f + shown_list[k].z * 13.0f + shown_list[k].y)) * 16777619u;
    return key;
}

void hide_doorways(const PortAutomapPlan *p) {
    const float C = PORT_AUTOMAP_CELL;
    for (int k = 0; k < shown_count; k++) {
        const PortAutomapMarker &m = shown_list[k];
        if (!(m.flags & PORT_AUTOMAP_MARK_WALL) || m.length <= 0.0f)
            continue;
        float dx = std::cos(m.angle), dz = std::sin(m.angle), nx = -dz, nz = dx, length = m.length;
        float reach = length + (HIDDEN_FRAME + HIDDEN_DEPTH) * C;
        int i0 = (int)std::floor((m.x - reach - p->x0) / C), i1 = (int)std::floor((m.x + reach - p->x0) / C);
        int j0 = (int)std::floor((m.z - reach - p->z0) / C), j1 = (int)std::floor((m.z + reach - p->z0) / C);
        for (int j = std::max(j0, 0); j <= j1 && j < p->height; j++)
            for (int i = std::max(i0, 0); i <= i1 && i < p->width; i++) {
                float cx = p->x0 + (i + 0.5f) * C - m.x, cz = p->z0 + (j + 0.5f) * C - m.z;
                float t = cx * dx + cz * dz, s = cx * nx + cz * nz;
                if (t < -HIDDEN_FRAME * C || t > length + HIDDEN_FRAME * C || std::fabs(s) > HIDDEN_DEPTH * C)
                    continue;
                float ta = -HIDDEN_BEYOND * C, tb = length + HIDDEN_BEYOND * C;
                float ox = s >= 0.0f ? nx : -nx, oz = s >= 0.0f ? nz : -nz;
                bool both = std::fabs(s) < C * 0.5f;
                if (room_at(p, m.x + dx * ta + nx * s, m.z + dz * ta + nz * s, ox, oz, (int)m.y, both) ||
                    room_at(p, m.x + dx * tb + nx * s, m.z + dz * tb + nz * s, ox, oz, (int)m.y, both))
                    continue; // a room's floor along the wall there: not the doorway
                float ts = t < length * 0.5f ? ta : tb;
                int si = (int)std::floor((m.x + dx * ts + nx * s - p->x0) / C), sj = (int)std::floor((m.z + dz * ts + nz * s - p->z0) / C);
                if (si < 0 || sj < 0 || si >= p->width || sj >= p->height)
                    continue;
                size_t to = (size_t)j * p->width + i, from = (size_t)sj * p->width + si;
                cache.colours[to] = cache.colours[from];
                cache.chasm[to] = cache.chasm[from];
                cache.open[to] = cache.open[from];
                cache.fog[to] = cache.fog[from];
                cache.level[to] = cache.level[from];
                cache.shown_y[to] = cache.shown_y[from];
            }
    }
}

void rebuild_cache(const PortAutomapPlan *p, int py, long long seed_cell) {
    size_t cells = (size_t)p->width * p->height;
    cache.colours.assign(cells, 0);
    cache.chasm.assign(cells, 0);
    cache.open.assign(cells, 0);
    cache.fog.assign(cells, 0);
    cache.level.assign(cells, 0);
    cache.shown_y.assign(cells, PORT_AUTOMAP_NO_Y);
    cache.x0 = p->width;
    cache.z0 = p->height;
    cache.x1 = cache.z1 = -1;
    cache.py = py;
    std::vector<uint8_t> slice = slice_of(p, seed_cell, py);
    std::vector<int8_t> shown(cells, -1);
    for (int j = 0; j < p->height; j++) {
        for (int i = 0; i < p->width; i++) {
            size_t cell = (size_t)j * p->width + i;
            const PortAutomapLayer *l = &p->layers[cell * PORT_AUTOMAP_LAYERS];
            // the cell's layer of the slice, if it has one that has been seen
            int n = -1, best_d = 0x7FFFFFFF;
            for (int m = 0; m < PORT_AUTOMAP_LAYERS && l[m].y != PORT_AUTOMAP_NO_Y; m++)
                if (slice[cell * PORT_AUTOMAP_LAYERS + m] && layer_visible(p, cell, m) && std::abs(l[m].y - py) < best_d) {
                    n = m;
                    best_d = std::abs(l[m].y - py);
                }
            if (n >= 0) {
                shown[cell] = (int8_t)n;
                cache.level[cell] = 1;
                continue;
            }
            n = chosen_layer(p, i, j, py);
            if (n < 0)
                continue;
            if (!layer_visible(p, cell, n)) {
                // another layer of the cell that has been seen, nearest the height shown
                int best = -1;
                for (int m = 0; m < PORT_AUTOMAP_LAYERS && l[m].y != PORT_AUTOMAP_NO_Y; m++) {
                    if ((l[m].flags & PORT_AUTOMAP_FAR) || !layer_visible(p, cell, m))
                        continue;
                    int d = std::abs(l[m].y - py);
                    if (d < best_d) {
                        best = m;
                        best_d = d;
                    }
                }
                n = best;
            }
            if (n >= 0)
                shown[cell] = (int8_t)n;
        }
    }
    for (int j = 0; j < p->height; j++) {
        for (int i = 0; i < p->width; i++) {
            size_t cell = (size_t)j * p->width + i;
            ImU32 c = 0;
            int ly = PORT_AUTOMAP_NO_Y;
            bool hazard = false;
            if (shown[cell] >= 0) {
                const PortAutomapLayer &l = p->layers[cell * PORT_AUTOMAP_LAYERS + shown[cell]];
                ly = l.y;
                hazard = l.kind != PORT_AUTOMAP_FLOOR && l.kind != PORT_AUTOMAP_DEATH && !(l.flags & PORT_AUTOMAP_WALL);
                switch (l.kind) {
                case PORT_AUTOMAP_WATER: c = palette.water; break;
                case PORT_AUTOMAP_POISON: c = palette.poison; break;
                case PORT_AUTOMAP_FIRE: c = palette.fire; break;
                case PORT_AUTOMAP_HURT: c = palette.hurt; break;
                case PORT_AUTOMAP_DEATH: c = palette.death; cache.chasm[cell] = 1; break;
                default: c = floor_colour(l.y, py); break;
                }
                if ((l.flags & PORT_AUTOMAP_WALL) && l.kind != PORT_AUTOMAP_DEATH)
                    c = palette.wall;
                else
                    cache.open[cell] = 1;
            } else if (p->solid_top[cell * PORT_AUTOMAP_SOLIDS] != PORT_AUTOMAP_NO_Y) {
                // rock with no floor: a wall beside a floor that is shown (of the slice, when one is)
                bool near = false, near_slice = false;
                for (int dj = -1; dj <= 1; dj++)
                    for (int di = -1; di <= 1; di++) {
                        int ii = i + di, jj = j + dj;
                        if (ii < 0 || jj < 0 || ii >= p->width || jj >= p->height)
                            continue;
                        size_t o = (size_t)jj * p->width + ii;
                        if (shown[o] < 0)
                            continue;
                        const PortAutomapLayer &l = p->layers[o * PORT_AUTOMAP_LAYERS + shown[o]];
                        bool rock = false;
                        for (int k = 0; k < PORT_AUTOMAP_SOLIDS && p->solid_top[cell * PORT_AUTOMAP_SOLIDS + k] != PORT_AUTOMAP_NO_Y; k++)
                            rock = rock || (p->solid_top[cell * PORT_AUTOMAP_SOLIDS + k] < l.y - 40 &&
                                            p->solid_bottom[cell * PORT_AUTOMAP_SOLIDS + k] > l.y - 1500);
                        if (l.kind != PORT_AUTOMAP_DEATH && rock) {
                            near = true;
                            if (cache.level[o] && !near_slice) {
                                near_slice = true;
                                ly = l.y;
                            } else if (!near_slice) {
                                ly = l.y;
                            }
                        }
                    }
                if (near) {
                    c = palette.wall;
                    cache.level[cell] = near_slice ? 1 : 0;
                }
            }
            if (c == 0)
                for (int n = 0; n < PORT_AUTOMAP_LAYERS; n++) {
                    const PortAutomapLayer &l = p->layers[cell * PORT_AUTOMAP_LAYERS + n];
                    if (l.y == PORT_AUTOMAP_NO_Y)
                        break;
                    if (!(l.flags & PORT_AUTOMAP_FAR) && !layer_visible(p, cell, n)) {
                        cache.fog[cell] = 1;
                        break;
                    }
                }
            if (c != 0 && !cache.level[cell])
                c = other_level(c, ly == PORT_AUTOMAP_NO_Y ? 1000 : std::abs(ly - py), hazard);
            cache.colours[cell] = c;
            cache.shown_y[cell] = (int16_t)ly;
            if (c != 0) {
                cache.x0 = i < cache.x0 ? i : cache.x0;
                cache.x1 = i > cache.x1 ? i : cache.x1;
                cache.z0 = j < cache.z0 ? j : cache.z0;
                cache.z1 = j > cache.z1 ? j : cache.z1;
            }
        }
    }
    hide_doorways(p);
}

// ---- Smooth outlines (asked 2026-12-02) ----------------------------------------------------------------------------
// Marching squares on the cells' colours, so that stair-steps read as straight or curved lines. The squares are the ones
// between four cells' centres. A square of one colour is filled whole (in runs); in another, each side between two
// colours is crossed by the outline at a point between the two centres, and each colour fills the part of the square
// from its corners to the crossings beside them and the crossings' middle. Where colour X meets Y, the crossing is where
// X's share of the cells around (weighted 1 2 1 / 2 4 2 / 1 2 1) less Y's share is zero, from one centre to the other:
// a straight side stays on the cells' line, a staircase of cells leans into a slope, a ragged cave wall into a curve;
// it is kept between 0.15 and 0.85 of the way. Where two colours meet only at a corner (a saddle), the higher ranked goes
// through and the other's two corners are cut off at the sides' middles: walls, then floors (and water, lava), then the
// void, then nothing; the level shown before the others; then by colour, so both sides agree.
uint64_t cut_rank(const PortAutomapPlan *p, int i, int j) {
    if (i < 0 || j < 0 || i >= p->width || j >= p->height)
        return 0;
    size_t c = (size_t)j * p->width + i;
    if (cache.colours[c] == 0)
        return 0;
    unsigned kind = cache.chasm[c] ? 1 : cache.open[c] ? 2 : 3;
    return ((uint64_t)(kind * 2 + cache.level[c]) << 32) | cache.colours[c];
}

ImU32 colour_of(const PortAutomapPlan *p, int i, int j) {
    return i >= 0 && j >= 0 && i < p->width && j < p->height ? cache.colours[(size_t)j * p->width + i] : 0;
}

// colour x's share of the cells round (i, j), weighted, less colour y's
float share(const PortAutomapPlan *p, int i, int j, ImU32 x, ImU32 y) {
    static const int w[3] = {1, 2, 1};
    int sum = 0;
    for (int dj = -1; dj <= 1; dj++)
        for (int di = -1; di <= 1; di++) {
            ImU32 c = colour_of(p, i + di, j + dj);
            sum += c == x ? w[di + 1] * w[dj + 1] : c == y ? -w[di + 1] * w[dj + 1] : 0;
        }
    return (float)sum / 16.0f;
}

// how far from cell (i, j)'s centre toward cell (i + di, j + dj)'s the outline crosses, of the way
float crossing(const PortAutomapPlan *p, int i, int j, int di, int dj) {
    ImU32 x = colour_of(p, i, j), y = colour_of(p, i + di, j + dj);
    float gp = share(p, i, j, x, y), gq = share(p, i + di, j + dj, x, y), t = 0.5f;
    if (gp > 0.0f && gq < 0.0f)
        t = gp / (gp - gq);
    return t < 0.15f ? 0.15f : t > 0.85f ? 0.85f : t;
}

void smooth_outlines(const PortAutomapPlan *p) {
    size_t cells = (size_t)p->width * p->height;
    cache.cross_x.assign(cells, 128);
    cache.cross_z.assign(cells, 128);
    for (int j = cache.z0 - 1; j <= cache.z1 + 1 && cache.x1 >= cache.x0; j++)
        for (int i = cache.x0 - 1; i <= cache.x1 + 1; i++) {
            if (i < 0 || j < 0 || i >= p->width || j >= p->height)
                continue;
            size_t c = (size_t)j * p->width + i;
            if (colour_of(p, i, j) != colour_of(p, i + 1, j))
                cache.cross_x[c] = (uint8_t)(crossing(p, i, j, 1, 0) * 255.0f + 0.5f);
            if (colour_of(p, i, j) != colour_of(p, i, j + 1))
                cache.cross_z[c] = (uint8_t)(crossing(p, i, j, 0, 1) * 255.0f + 0.5f);
        }
}

// the level n steps up (n > 0) or down (n < 0) from the slice at y grown from seed_cell: each step the
// nearest floor seen in that direction, not of the slice before, whose own slice is more than a scrap
// (LEVEL_CELLS layers not shown before), and its cell, the next slice's seed; where there is none, as far
// as it got
const int LEVEL_CELLS = 60;

int level_height(const PortAutomapPlan *p, int y, long long &seed_cell, int n) {
    size_t cells = (size_t)p->width * p->height;
    while (n != 0) {
        std::vector<uint8_t> shown = slice_of(p, seed_cell, y);
        // the floors in that direction, nearest first
        std::vector<std::pair<int, uint32_t>> candidates;
        for (size_t cell = 0; cell < cells; cell++) {
            const PortAutomapLayer *l = &p->layers[cell * PORT_AUTOMAP_LAYERS];
            for (int m = 0; m < PORT_AUTOMAP_LAYERS && l[m].y != PORT_AUTOMAP_NO_Y; m++) {
                if ((l[m].flags & (PORT_AUTOMAP_FAR | PORT_AUTOMAP_WALL)) || l[m].kind == PORT_AUTOMAP_DEATH ||
                    shown[cell * PORT_AUTOMAP_LAYERS + m] || !layer_visible(p, cell, m))
                    continue;
                int d = n > 0 ? y - l[m].y : l[m].y - y; // up is a smaller y
                if (d > CLIMB)
                    candidates.push_back(std::make_pair(d, (uint32_t)(cell * PORT_AUTOMAP_LAYERS + m)));
            }
        }
        std::sort(candidates.begin(), candidates.end());
        std::vector<uint8_t> tried(shown.size(), 0);
        bool found = false;
        for (const auto &c : candidates) {
            if (tried[c.second])
                continue;
            long long cell = c.second / PORT_AUTOMAP_LAYERS;
            int cy = p->layers[c.second].y;
            std::vector<uint8_t> next = slice_of(p, cell, cy);
            int fresh = 0;
            for (size_t k = 0; k < next.size(); k++)
                if (next[k]) {
                    tried[k] = 1;
                    fresh += !shown[k];
                }
            if (fresh >= LEVEL_CELLS) {
                y = cy;
                seed_cell = cell;
                found = true;
                break;
            }
        }
        if (!found)
            break;
        n += n > 0 ? -1 : 1;
    }
    return y;
}

// the plan, with the cells' colours made again when what they depend on has changed: the minimap always
// shows the player's level, the full map the level picked (view_level)
const PortAutomapPlan *current_plan(const PortAutomapPlan *p, const PortAutomapPlayer &player, bool full) {
    if (p == nullptr)
        return nullptr;
    int py = (int)player.y;
    long long seed = -1;
    int pi = (int)std::floor((player.x - p->x0) / PORT_AUTOMAP_CELL), pj = (int)std::floor((player.z - p->z0) / PORT_AUTOMAP_CELL);
    if (pi >= 0 && pj >= 0 && pi < p->width && pj < p->height)
        seed = (long long)pj * p->width + pi;
    if (full && view_level != 0) {
        if (!view_level_set) {
            view_level_seed = seed;
            view_level_y = level_height(p, py, view_level_seed, view_level);
            view_level_set = true;
        }
        py = view_level_y;
        seed = view_level_seed;
    }
    int band = (int)std::floor((float)py / 100.0f);
    // a move to another cell of the slice shown, at the same height, keeps the slice
    bool same_slice = cache.seed == seed || (seed >= 0 && cache.seed >= 0 && (size_t)seed < cache.level.size() && cache.level[seed]);
    unsigned walls = hidden_walls_key();
    if (cache.version != p->version || cache.map != p->map || cache.band != band || cache.reveal != port_automap.reveal ||
        !same_slice || cache.walls != walls) {
        rebuild_cache(p, py, seed);
        smooth_outlines(p);
        cache.walls = walls;
        cache.version = p->version;
        cache.map = p->map;
        cache.band = band;
        cache.reveal = port_automap.reveal;
        cache.seed = seed;
    }
    return p;
}

// a world point on the screen: cx, cz at o, s pixels a world unit
struct View {
    ImVec2 o;
    float cx, cz, s;
    ImVec2 at(float x, float z) const { return ImVec2(o.x + (x - cx) * s, o.y + (z - cz) * s * ZSIGN); }
    float world_x(float sx) const { return cx + (sx - o.x) / s; }
    float world_z(float sy) const { return cz + (sy - o.y) / (s * ZSIGN); }
};

ImVec2 cell_corner(const View &v, const PortAutomapPlan *p, int i, int j) {
    return v.at(p->x0 + (float)i * PORT_AUTOMAP_CELL, p->z0 + (float)j * PORT_AUTOMAP_CELL);
}

// shadow: how far (in pixels) the slice's edges darken the other levels beside them
void draw_cells(ImDrawList *dl, const PortAutomapPlan *p, const View &v, ImVec2 c0, ImVec2 c1, float alpha, float shadow) {
    // the cells in the clip rectangle
    float wx0 = v.world_x(c0.x), wx1 = v.world_x(c1.x);
    float wz0 = v.world_z(c0.y), wz1 = v.world_z(c1.y);
    if (wx0 > wx1)
        std::swap(wx0, wx1);
    if (wz0 > wz1)
        std::swap(wz0, wz1);
    int i0 = (int)std::floor((wx0 - p->x0) / PORT_AUTOMAP_CELL) - 1, i1 = (int)std::ceil((wx1 - p->x0) / PORT_AUTOMAP_CELL) + 1;
    int j0 = (int)std::floor((wz0 - p->z0) / PORT_AUTOMAP_CELL) - 1, j1 = (int)std::ceil((wz1 - p->z0) / PORT_AUTOMAP_CELL) + 1;
    i0 = i0 < 0 ? 0 : i0;
    j0 = j0 < 0 ? 0 : j0;
    i1 = i1 >= p->width ? p->width - 1 : i1;
    j1 = j1 >= p->height ? p->height - 1 : j1;
    float px = v.s * PORT_AUTOMAP_CELL; // a cell's side in pixels
    // a place on the plan, in cells (fractions too: a cell's centre is i + 1/2, j + 1/2), on the screen
    auto at = [&](float i, float j) { return v.at(p->x0 + i * PORT_AUTOMAP_CELL, p->z0 + j * PORT_AUTOMAP_CELL); };
    auto inside = [&](int i, int j) { return i >= 0 && j >= 0 && i < p->width && j < p->height; };
    auto drawn = [&](int i, int j) { return inside(i, j) && cache.colours[(size_t)j * p->width + i] != 0; };
    auto in_slice = [&](int i, int j) { return drawn(i, j) && cache.level[(size_t)j * p->width + i]; };
    // a step between the levels: not where a slope merely leaves the slice's band
    auto step = [&](int ai, int aj, int bi, int bj) {
        int ya = cache.shown_y[(size_t)aj * p->width + ai], yb = cache.shown_y[(size_t)bj * p->width + bi];
        return ya == PORT_AUTOMAP_NO_Y || yb == PORT_AUTOMAP_NO_Y || std::abs(ya - yb) > CLIMB;
    };
    // an edge drawn between two cells: the floor against nothing at all (no floor, no wall), and the slice's floor
    // against another level's
    auto open = [&](int i, int j) { return inside(i, j) && cache.open[(size_t)j * p->width + i]; };
    auto edge_between = [&](int ai, int aj, int bi, int bj) {
        return (open(ai, aj) && !drawn(bi, bj)) || (open(bi, bj) && !drawn(ai, aj)) ||
               (open(ai, aj) && in_slice(ai, aj) && drawn(bi, bj) && !in_slice(bi, bj) && step(ai, aj, bi, bj)) ||
               (open(bi, bj) && in_slice(bi, bj) && drawn(ai, aj) && !in_slice(ai, aj) && step(ai, aj, bi, bj));
    };
    // where the outline crosses from cell (ai, aj)'s centre to the next cell (bi, bj)'s (smooth_outlines), of the way
    auto cross = [&](int ai, int aj, int bi, int bj) -> float {
        int li = std::min(ai, bi), lj = std::min(aj, bj); // (the lower cell holds it)
        float t = !inside(li, lj) ? crossing(p, li, lj, bi - ai > 0 || ai - bi > 0 ? 1 : 0, bj - aj > 0 || aj - bj > 0 ? 1 : 0)
                  : (ai != bi ? cache.cross_x : cache.cross_z)[(size_t)lj * p->width + li] / 255.0f;
        return (ai < bi || aj < bj) ? t : 1.0f - t;
    };
    static std::vector<ImVec4> edges; // the outline's pieces with an edge, drawn over the fills
    edges.clear();

    // the fills, square by square between the cells' centres: (gi, gj) is the corner the four cells share, the square's
    // middle; its corners in order round it: the cells (gi - 1, gj - 1), (gi, gj - 1), (gi, gj), (gi - 1, gj).
    // Unsmoothed, so no seams between the pieces.
    ImDrawListFlags flags = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    const int ci[4] = {-1, 0, 0, -1}, cj[4] = {-1, -1, 0, 0};
    for (int gj = j0; gj <= j1 + 1; gj++) {
        float run = 0.0f;
        ImU32 run_col = 0;
        auto flush = [&](float to) {
            if (run_col != 0) {
                ImVec2 a = at(run, (float)gj - 0.5f), b = at(to, (float)gj + 0.5f);
                dl->AddRectFilled(ImVec2(std::fmin(a.x, b.x), std::fmin(a.y, b.y)), ImVec2(std::fmax(a.x, b.x), std::fmax(a.y, b.y)),
                                  fade(run_col, alpha));
            }
            run_col = 0;
        };
        for (int gi = i0; gi <= i1 + 1; gi++) {
            int ki[4], kj[4];
            ImU32 l[4];
            for (int k = 0; k < 4; k++) {
                ki[k] = gi + ci[k];
                kj[k] = gj + cj[k];
                l[k] = colour_of(p, ki[k], kj[k]);
            }
            if (l[0] == l[1] && l[1] == l[2] && l[2] == l[3]) { // one colour: a run
                if (l[0] != run_col) {
                    flush((float)gi - 0.5f);
                    run_col = l[0];
                    run = (float)gi - 0.5f;
                }
                continue;
            }
            flush((float)gi - 0.5f);
            ImVec2 corner[4], x[4];
            bool saddle = l[0] == l[2] && l[1] == l[3];
            for (int k = 0; k < 4; k++)
                corner[k] = at((float)ki[k] + 0.5f, (float)kj[k] + 0.5f);
            for (int k = 0; k < 4; k++) {
                int n = (k + 1) & 3;
                if (l[k] == l[n])
                    continue;
                float t = saddle ? 0.5f : cross(ki[k], kj[k], ki[n], kj[n]);
                x[k] = ImVec2(corner[k].x + (corner[n].x - corner[k].x) * t, corner[k].y + (corner[n].y - corner[k].y) * t);
            }
            if (saddle) {
                // the higher ranked colour goes through the middle; the other's two corners are cut off
                int low = cut_rank(p, ki[0], kj[0]) > cut_rank(p, ki[1], kj[1]) ? 1 : 0;
                ImVec2 mid = at((float)gi, (float)gj);
                for (int k = low; k < 4; k += 2) {
                    int before = (k + 3) & 3, after = (k + 1) & 3;
                    if (l[k] != 0)
                        dl->AddTriangleFilled(x[before], corner[k], x[k], fade(l[k], alpha));
                    if (l[after] != 0) { // the high colour, from the middle: its corner and the cuts beside it
                        dl->AddTriangleFilled(mid, x[k], corner[after], fade(l[after], alpha));
                        dl->AddTriangleFilled(mid, corner[after], x[after], fade(l[after], alpha));
                    }
                    if (l[after] != 0 || l[k] != 0)
                        dl->AddTriangleFilled(mid, x[before], x[k], fade(l[after], alpha));
                    if (edge_between(ki[k], kj[k], ki[after], kj[after]))
                        edges.push_back(ImVec4(x[before].x, x[before].y, x[k].x, x[k].y));
                }
                continue;
            }
            // each colour from the crossings' middle: the square's sides piece by piece, corner to crossing to corner
            ImVec2 z(0.0f, 0.0f);
            int m = 0;
            for (int k = 0; k < 4; k++)
                if (l[k] != l[(k + 1) & 3]) {
                    z = ImVec2(z.x + x[k].x, z.y + x[k].y);
                    m++;
                }
            z = ImVec2(z.x / (float)m, z.y / (float)m);
            for (int k = 0; k < 4; k++) {
                int n = (k + 1) & 3;
                if (l[k] == l[n]) {
                    if (l[k] != 0)
                        dl->AddTriangleFilled(z, corner[k], corner[n], fade(l[k], alpha));
                    continue;
                }
                if (l[k] != 0)
                    dl->AddTriangleFilled(z, corner[k], x[k], fade(l[k], alpha));
                if (l[n] != 0)
                    dl->AddTriangleFilled(z, x[k], corner[n], fade(l[n], alpha));
                if (edge_between(ki[k], kj[k], ki[n], kj[n]))
                    edges.push_back(ImVec4(x[k].x, x[k].y, z.x, z.y));
            }
        }
        flush((float)i1 + 1.5f);
    }
    dl->Flags = flags;
    // the void, hatched once a cell is big enough to show it
    if (px >= 4.0f)
        for (int j = j0; j <= j1; j++)
            for (int i = i0; i <= i1; i++) {
                size_t c = (size_t)j * p->width + i;
                if (cache.chasm[c] && ((i + j) & 3) == 0) {
                    ImVec2 a = cell_corner(v, p, i, j), b = cell_corner(v, p, i + 1, j + 1);
                    dl->AddLine(a, b, fade(palette.hatch, alpha * (cache.level[c] ? 1.0f : 0.45f)), std::fmax(1.0f, px * 0.25f));
                }
            }
    const int di[4] = {1, -1, 0, 0}, dj[4] = {0, 0, 1, -1};
    // the slice's shadow on the other levels: a dark band out from each edge where a cell of the slice
    // meets a cell of another level
    if (shadow > 0.0f) {
        ImU32 dark = col(0, 0, 0, 0.85f * alpha), clear = col(0, 0, 0, 0.0f);
        for (int j = j0; j <= j1; j++)
            for (int i = i0; i <= i1; i++) {
                if (!in_slice(i, j))
                    continue;
                for (int k = 0; k < 4; k++) {
                    int ii = i + di[k], jj = j + dj[k];
                    if (!drawn(ii, jj) || in_slice(ii, jj) || !step(i, j, ii, jj))
                        continue;
                    ImVec2 q0 = cell_corner(v, p, i, j), q1 = cell_corner(v, p, i + 1, j + 1);
                    ImVec2 lo(std::fmin(q0.x, q1.x), std::fmin(q0.y, q1.y)), hi(std::fmax(q0.x, q1.x), std::fmax(q0.y, q1.y));
                    // the other cell's side of this one on the screen (screen y runs against z)
                    float sx = (float)di[k], sy = (float)dj[k] * ZSIGN;
                    if (sx > 0)
                        dl->AddRectFilledMultiColor(ImVec2(hi.x, lo.y), ImVec2(hi.x + shadow, hi.y), dark, clear, clear, dark);
                    else if (sx < 0)
                        dl->AddRectFilledMultiColor(ImVec2(lo.x - shadow, lo.y), ImVec2(lo.x, hi.y), clear, dark, dark, clear);
                    else if (sy > 0)
                        dl->AddRectFilledMultiColor(ImVec2(lo.x, hi.y), ImVec2(hi.x, hi.y + shadow), dark, dark, clear, clear);
                    else
                        dl->AddRectFilledMultiColor(ImVec2(lo.x, lo.y - shadow), ImVec2(hi.x, lo.y), clear, clear, dark, dark);
                }
            }
    }
    // the edges, rounded at their ends when the lines are thick (no notches where the pieces meet)
    float lw = std::fmax(1.3f, px * 0.3f);
    ImU32 wall = fade(palette.wall, alpha);
    for (const ImVec4 &e : edges) {
        dl->AddLine(ImVec2(e.x, e.y), ImVec2(e.z, e.w), wall, lw);
        if (lw >= 2.5f) {
            dl->AddCircleFilled(ImVec2(e.x, e.y), lw * 0.5f, wall, 8);
            dl->AddCircleFilled(ImVec2(e.z, e.w), lw * 0.5f, wall, 8);
        }
    }
}

// a faint mottling of the parchment, fixed to the map (it moves and zooms with it): soft blotches on a grid of PAPER
// world units, each placed, sized and shaded by a hash of its place, most a little darker, some a little lighter; over
// the fills, under the markers
void draw_paper(ImDrawList *dl, const View &v, ImVec2 c0, ImVec2 c1, float alpha) {
    const float PAPER = 700.0f;
    float wx0 = v.world_x(c0.x), wx1 = v.world_x(c1.x), wz0 = v.world_z(c0.y), wz1 = v.world_z(c1.y);
    if (wx0 > wx1)
        std::swap(wx0, wx1);
    if (wz0 > wz1)
        std::swap(wz0, wz1);
    int a0 = (int)std::floor(wx0 / PAPER) - 2, a1 = (int)std::ceil(wx1 / PAPER) + 1;
    int b0 = (int)std::floor(wz0 / PAPER) - 2, b1 = (int)std::ceil(wz1 / PAPER) + 1;
    if ((long long)(a1 - a0 + 1) * (b1 - b0 + 1) > 6000 || PAPER * v.s < 6.0f)
        return; // (too fine to see)
    for (int b = b0; b <= b1; b++)
        for (int a = a0; a <= a1; a++) {
            unsigned h = (unsigned)a * 73856093u ^ (unsigned)b * 19349663u;
            h *= 2654435761u;
            h ^= h >> 13;
            h *= 2246822519u;
            h ^= h >> 16;
            float ox = (float)(h & 255) / 255.0f, oz = (float)((h >> 8) & 255) / 255.0f;
            float size = (float)((h >> 16) & 255) / 255.0f, shade = (float)((h >> 24) & 255) / 255.0f;
            ImVec2 at = v.at(((float)a + ox) * PAPER, ((float)b + oz) * PAPER);
            float r = (0.5f + 0.75f * size) * PAPER * v.s;
            bool light = shade > 0.78f;
            ImU32 c = light ? col(255, 236, 190, (0.03f + 0.03f * shade) * alpha) : col(48, 30, 14, (0.04f + 0.05f * shade) * alpha);
            // a soft blotch: a fan from its middle, fading to nothing at its rim
            const int sides = 20;
            ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
            dl->PrimReserve(sides * 3, sides + 1);
            ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
            dl->PrimWriteVtx(at, uv, c);
            for (int k = 0; k < sides; k++) {
                float an = (float)k * 6.2831853f / (float)sides;
                dl->PrimWriteVtx(ImVec2(at.x + std::cos(an) * r, at.y + std::sin(an) * r), uv, c & 0x00FFFFFFu);
            }
            for (int k = 0; k < sides; k++) {
                dl->PrimWriteIdx(base);
                dl->PrimWriteIdx((ImDrawIdx)(base + 1 + k));
                dl->PrimWriteIdx((ImDrawIdx)(base + 1 + (k + 1) % sides));
            }
        }
}

// ---- Markers ----------------------------------------------------------------------------------------------
float text_size_for(float height) {
    return std::fmax(14.0f, height / 38.0f);
}

void text(ImDrawList *dl, ImVec2 at, float size, ImU32 c, const char *s) {
    float o = std::fmax(1.0f, std::round(size / 18.0f)); // (the Mincho's strokes are thin)
    dl->AddText(map_font(), size, ImVec2(at.x + o, at.y + o), col(0, 0, 0, 0.9f), s);
    dl->AddText(map_font(), size, at, c, s);
}

// a letter centred on p by its own outline (the Mincho's capitals sit low in its line)
void centred_letter(ImDrawList *dl, ImVec2 p, float size, ImU32 c, const char *s) {
    ImFont *font = map_font();
    ImFontBaked *baked = font->GetFontBaked(size);
    const ImFontGlyph *g = baked != nullptr ? baked->FindGlyphNoFallback((ImWchar)(unsigned char)s[0]) : nullptr;
    if (g == nullptr || baked->Size <= 0.0f) {
        ImVec2 ext = font->CalcTextSizeA(size, FLT_MAX, 0.0f, s);
        text(dl, ImVec2(p.x - ext.x * 0.5f, p.y - ext.y * 0.5f), size, c, s);
        return;
    }
    float k = size / baked->Size;
    text(dl, ImVec2(p.x - (g->X0 + g->X1) * 0.5f * k, p.y - (g->Y0 + g->Y1) * 0.5f * k), size, c, s);
}

// words on the map itself: ink, with a halo of light parchment so they read over walls and floors alike
void map_label(ImDrawList *dl, ImVec2 at, float size, const char *s) {
    float o = std::fmax(1.0f, std::round(size / 16.0f));
    ImU32 halo = col(232, 216, 178, 0.8f);
    for (int k = 0; k < 8; k++) {
        static const float dx[8] = {-1, 0, 1, -1, 1, -1, 0, 1}, dy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
        dl->AddText(map_font(), size, ImVec2(at.x + dx[k] * o, at.y + dy[k] * o), halo, s);
    }
    dl->AddText(map_font(), size, at, col(40, 27, 17), s);
}

// the first line of a marker's label
std::string first_line(const char *s) {
    const char *nl = std::strchr(s, '\n');
    return nl ? std::string(s, nl) : std::string(s);
}

// a way into another map: the cells where this map's floor meets the other's, hatched white (part 1), a small
// marker in their middle and its name on the full map (part 2: drawn over the doors, as a way often lies in a
// doorway)
void draw_exit(ImDrawList *dl, const PortAutomapPlan *p, const View &v, const PortAutomapMarker &m, ImVec2 c0, ImVec2 c1,
               bool full, bool on_level, float ts, int part) {
    ImVec2 a = v.at(m.x, m.z), b = v.at(m.x + m.length, m.z + m.depth);
    ImVec2 lo(std::fmin(a.x, b.x), std::fmin(a.y, b.y)), hi(std::fmax(a.x, b.x), std::fmax(a.y, b.y));
    if (hi.x < c0.x || lo.x > c1.x || hi.y < c0.y || lo.y > c1.y)
        return;
    int i0 = (int)std::floor((m.x - p->x0) / PORT_AUTOMAP_CELL), i1 = (int)std::ceil((m.x + m.length - p->x0) / PORT_AUTOMAP_CELL);
    int j0 = (int)std::floor((m.z - p->z0) / PORT_AUTOMAP_CELL), j1 = (int)std::ceil((m.z + m.depth - p->z0) / PORT_AUTOMAP_CELL);
    float lw = std::fmax(1.0f, v.s * PORT_AUTOMAP_CELL * 0.3f);
    bool any = false;
    // the cells of the floor at the join's height (not a passage above or under it), or, when none of
    // them shows that floor, every floor cell of the join
    bool at_height = false;
    for (int j = j0 < 0 ? 0 : j0; j < j1 && j < p->height && !at_height; j++)
        for (int i = i0 < 0 ? 0 : i0; i < i1 && i < p->width; i++) {
            size_t cell = (size_t)j * p->width + i;
            if (cache.open[cell] && std::abs(cache.shown_y[cell] - (int)m.y) <= 400) {
                at_height = true;
                break;
            }
        }
    for (int j = j0 < 0 ? 0 : j0; j < j1 && j < p->height; j++)
        for (int i = i0 < 0 ? 0 : i0; i < i1 && i < p->width; i++) {
            size_t cell = (size_t)j * p->width + i;
            if (!cache.open[cell] || (at_height && std::abs(cache.shown_y[cell] - (int)m.y) > 400))
                continue;
            any = true;
            if (part != 1)
                continue;
            float k = cache.level[cell] ? 1.0f : 0.4f;
            ImVec2 q0 = cell_corner(v, p, i, j), q1 = cell_corner(v, p, i + 1, j + 1);
            dl->AddRectFilled(ImVec2(std::fmin(q0.x, q1.x), std::fmin(q0.y, q1.y)), ImVec2(std::fmax(q0.x, q1.x), std::fmax(q0.y, q1.y)),
                              fade(palette.exit & 0x50FFFFFF, k));
            if (((i + j) % 3) == 0)
                dl->AddLine(ImVec2(q0.x, q1.y), ImVec2(q1.x, q0.y), fade(palette.exit & 0xB0FFFFFF, k), lw);
        }
    if (!any || part != 2)
        return;
    // a small marker in the middle of the way: an arrow-like diamond, white, ringed dark so it shows on a door
    {
        ImVec2 mid((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
        float d = full ? 6.0f : 3.5f, k = on_level ? 1.0f : 0.4f, e = d + (full ? 2.0f : 1.5f);
        dl->AddQuadFilled(ImVec2(mid.x, mid.y - e), ImVec2(mid.x + e, mid.y), ImVec2(mid.x, mid.y + e), ImVec2(mid.x - e, mid.y),
                          fade(palette.outline, k));
        dl->AddQuadFilled(ImVec2(mid.x, mid.y - d), ImVec2(mid.x + d, mid.y), ImVec2(mid.x, mid.y + d), ImVec2(mid.x - d, mid.y),
                          fade(palette.exit, k));
        dl->AddQuad(ImVec2(mid.x, mid.y - d), ImVec2(mid.x + d, mid.y), ImVec2(mid.x, mid.y + d), ImVec2(mid.x - d, mid.y),
                    fade(palette.outline, k), 1.0f);
    }
    if (full && on_level) { // (another level's way: faint, unlabelled, as its floor is)
        std::string label = first_line(m.text);
        ImVec2 ext = map_font()->CalcTextSizeA(ts, FLT_MAX, 0.0f, label.c_str());
        ImVec2 at((lo.x + hi.x - ext.x) * 0.5f, hi.y + 3.0f);
        if (hi.x - lo.x < hi.y - lo.y)
            at = ImVec2(hi.x + 4.0f, (lo.y + hi.y - ext.y) * 0.5f);
        if (at.x + ext.x > c1.x)
            at.x = lo.x - 4.0f - ext.x;
        map_label(dl, at, ts, label.c_str());
    }
}

// how far a door's bar goes from its middle (x, z) along (dx, dz) to the wall beside its doorway: the floor
// drawn open, cell by cell, up to `most` (its leaf's half, and a little more); its leaf's half when no wall is
// found there (a door standing free)
float to_jamb(const PortAutomapPlan *p, float x, float z, float dx, float dz, float half) {
    for (float t = 0.0f; t <= half + 100.0f; t += 2.0f) {
        int i = (int)std::floor((x + dx * t - p->x0) / PORT_AUTOMAP_CELL), j = (int)std::floor((z + dz * t - p->z0) / PORT_AUTOMAP_CELL);
        if (i < 0 || j < 0 || i >= p->width || j >= p->height)
            return half;
        if (!cache.open[(size_t)j * p->width + i])
            return t;
    }
    return half;
}

// the wall at a jamb (x, z), across it along (nx, nz): how far it reaches either way (lo, hi; lo < 0 < hi), from
// the cells drawn as not open; false when (x, z) is no wall
bool wall_across(const PortAutomapPlan *p, float x, float z, float nx, float nz, float &lo, float &hi) {
    auto closed = [&](float t) {
        int i = (int)std::floor((x + nx * t - p->x0) / PORT_AUTOMAP_CELL), j = (int)std::floor((z + nz * t - p->z0) / PORT_AUTOMAP_CELL);
        return i >= 0 && j >= 0 && i < p->width && j < p->height && !cache.open[(size_t)j * p->width + i] &&
               cache.colours[(size_t)j * p->width + i] != 0;
    };
    if (!closed(0.0f))
        return false;
    for (lo = 0.0f; lo > -200.0f && closed(lo - 2.0f); lo -= 2.0f) {
    }
    for (hi = 0.0f; hi < 200.0f && closed(hi + 2.0f); hi += 2.0f) {
    }
    return hi - lo < 300.0f;
}

// `plan`: the map whose level is shown, to fit a door of that level into its doorway (nullptr: as its leaf is)
void draw_icon(ImDrawList *dl, const View &v, const PortAutomapMarker &m, float r, const PortAutomapPlan *plan) {
    ImVec2 p = v.at(m.x, m.z);
    bool done = (m.flags & PORT_AUTOMAP_MARK_DONE) != 0;
    switch (m.kind) {
    case PORT_AUTOMAP_MARK_SECRET:
        if (m.flags & PORT_AUTOMAP_MARK_WALL)
            break; // (its doorway is drawn as the wall beside it: hide_doorways)
        if (m.length <= 0.0f) {
            float k = r * 0.7f;
            dl->AddRectFilled(ImVec2(p.x - k, p.y - k * 0.4f), ImVec2(p.x + k, p.y + k * 0.4f), palette.secret);
            dl->AddRect(ImVec2(p.x - k, p.y - k * 0.4f), ImVec2(p.x + k, p.y + k * 0.4f), palette.outline, 0.0f, 0, 1.0f);
            break;
        }
        // a hidden door: as a door, in the secrets' colour
        [[fallthrough]];
    case PORT_AUTOMAP_MARK_DOOR:
    case PORT_AUTOMAP_MARK_LOCKED_DOOR:
    case PORT_AUTOMAP_MARK_HIDDEN_DOOR: {
        ImU32 c = m.kind == PORT_AUTOMAP_MARK_DOOR        ? palette.door
                  : m.kind == PORT_AUTOMAP_MARK_SECRET      ? palette.secret
                  : m.kind == PORT_AUTOMAP_MARK_HIDDEN_DOOR ? palette.found_door
                                                            : palette.locked;
        float length = m.length > 0.0f ? m.length : 250.0f, dx = std::cos(m.angle), dz = std::sin(m.angle);
        float mx = m.length > 0.0f ? m.x + dx * length * 0.5f : m.x, mz = m.length > 0.0f ? m.z + dz * length * 0.5f : m.z;
        float back = length * 0.5f, ahead = length * 0.5f, thick = 90.0f;
        int mi = plan ? (int)std::floor((mx - plan->x0) / PORT_AUTOMAP_CELL) : -1, mj = plan ? (int)std::floor((mz - plan->z0) / PORT_AUTOMAP_CELL) : -1;
        bool gap = plan != nullptr && mi >= 0 && mj >= 0 && mi < plan->width && mj < plan->height && cache.open[(size_t)mj * plan->width + mi];
        if (gap) {
            // the doorway's gap in the wall, exactly: from jamb to jamb, as thick as the wall and in line with it
            // (the floor plan's walls are whole cells)
            back = to_jamb(plan, mx, mz, -dx, -dz, back);
            ahead = to_jamb(plan, mx, mz, dx, dz, ahead);
            float lo0, hi0, lo1, hi1;
            bool w0 = wall_across(plan, mx - dx * (back + 25.0f), mz - dz * (back + 25.0f), -dz, dx, lo0, hi0);
            bool w1 = wall_across(plan, mx + dx * (ahead + 25.0f), mz + dz * (ahead + 25.0f), -dz, dx, lo1, hi1);
            if (w0 || w1) {
                float lo = w0 && w1 ? std::fmax(lo0, lo1) : w0 ? lo0 : lo1, hi = w0 && w1 ? std::fmin(hi0, hi1) : w0 ? hi0 : hi1;
                if (hi - lo >= 20.0f) {
                    mx += -dz * (lo + hi) * 0.5f;
                    mz += dx * (lo + hi) * 0.5f;
                    thick = hi - lo;
                }
            }
        }
        ImVec2 a = v.at(mx - dx * back, mz - dz * back), b = v.at(mx + dx * ahead, mz + dz * ahead);
        float w = std::fmax(3.0f, v.s * thick);
        dl->AddLine(a, b, palette.outline, w + 2.0f);
        dl->AddLine(a, b, c, w);
        break;
    }
    case PORT_AUTOMAP_MARK_CHEST: {
        ImVec2 h(r * 0.8f, r * 0.6f);
        if (done) {
            dl->AddRectFilled(ImVec2(p.x - h.x, p.y - h.y), ImVec2(p.x + h.x, p.y + h.y), col(20, 17, 12, 0.85f));
            dl->AddRect(ImVec2(p.x - h.x, p.y - h.y), ImVec2(p.x + h.x, p.y + h.y), palette.chest, 0.0f, 0, std::fmax(1.5f, r * 0.25f));
        } else {
            dl->AddRectFilled(ImVec2(p.x - h.x, p.y - h.y), ImVec2(p.x + h.x, p.y + h.y), palette.chest);
            dl->AddRect(ImVec2(p.x - h.x, p.y - h.y), ImVec2(p.x + h.x, p.y + h.y), palette.outline, 0.0f, 0, 1.0f);
        }
        break;
    }
    case PORT_AUTOMAP_MARK_CONTAINER: {
        float br = r * 0.6f;
        dl->AddCircleFilled(p, br, done ? col(70, 50, 30, 0.85f) : palette.barrel, 10);
        dl->AddCircle(p, br, palette.barrel_rim, 10, std::fmax(1.0f, br * 0.3f));
        break;
    }
    case PORT_AUTOMAP_MARK_REMAINS: {
        // a skull: the jaw, the cranium, two eyes
        float k = r * 0.75f;
        ImU32 bone = done ? col(150, 145, 130) : palette.bone, dark = col(25, 20, 15);
        dl->AddRectFilled(ImVec2(p.x - k * 0.45f, p.y + k * 0.25f), ImVec2(p.x + k * 0.45f, p.y + k * 0.85f), bone, k * 0.15f);
        dl->AddCircleFilled(p, k * 0.75f, bone, 14);
        dl->AddCircle(p, k * 0.75f, palette.outline, 14, 1.0f);
        dl->AddCircleFilled(ImVec2(p.x - k * 0.3f, p.y + k * 0.05f), k * 0.2f, dark, 8);
        dl->AddCircleFilled(ImVec2(p.x + k * 0.3f, p.y + k * 0.05f), k * 0.2f, dark, 8);
        break;
    }
    case PORT_AUTOMAP_MARK_EXAMINE: {
        float k = r * 0.45f;
        dl->AddCircleFilled(p, k, done ? col(95, 95, 95) : palette.stone, 10); // (done: looked at already)
        dl->AddCircle(p, k, palette.outline, 10, 1.0f);
        break;
    }
    case PORT_AUTOMAP_MARK_SAVE: {
        float k = r * 1.0f;
        ImVec2 t(p.x, p.y - k), rt(p.x + k * 0.7f, p.y), b(p.x, p.y + k), lf(p.x - k * 0.7f, p.y);
        dl->AddQuadFilled(t, rt, b, lf, palette.save);
        dl->AddQuad(t, rt, b, lf, palette.outline, 1.2f);
        break;
    }
    case PORT_AUTOMAP_MARK_PERSON:
        if (m.flags & PORT_AUTOMAP_MARK_ABSENT) {
            // not here now (the secrets cheat): a faint ring, the person's colour
            dl->AddCircleFilled(p, r * 0.8f, fade(palette.person, 0.18f), 16);
            dl->AddCircle(p, r * 0.8f, fade(palette.person, 0.6f), 16, std::fmax(1.0f, r * 0.15f));
            break;
        }
        dl->AddCircleFilled(p, r * 0.95f, palette.person, 16);
        dl->AddCircle(p, r * 0.95f, col(255, 255, 255), 16, std::fmax(1.5f, r * 0.2f));
        dl->AddCircle(p, r * 0.95f + std::fmax(1.5f, r * 0.2f) * 0.5f + 0.5f, palette.outline, 16, 1.0f);
        break;
    case PORT_AUTOMAP_MARK_ENEMY:
        if (m.flags & PORT_AUTOMAP_MARK_ABSENT) {
            // a browsed map's enemy: where it comes into the world, a faint ring
            dl->AddCircleFilled(p, r * 0.6f, fade(palette.enemy, 0.15f), 12);
            dl->AddCircle(p, r * 0.6f, fade(palette.enemy, 0.6f), 12, std::fmax(1.0f, r * 0.12f));
            break;
        }
        dl->AddCircleFilled(p, r * 0.65f, palette.enemy, 12);
        dl->AddCircle(p, r * 0.65f, palette.outline, 12, 1.0f);
        break;
    case PORT_AUTOMAP_MARK_ITEM:
        if (m.flags & (PORT_AUTOMAP_MARK_GIVEN | PORT_AUTOMAP_MARK_MAYBE)) {
            // out of sight until the story hands it over, or there only by chance: a faint ring, the item's colour
            dl->AddCircleFilled(p, r * 0.5f, fade(palette.item, 0.2f), 10);
            dl->AddCircle(p, r * 0.5f, fade(palette.item, 0.7f), 10, std::fmax(1.0f, r * 0.12f));
            break;
        }
        dl->AddCircleFilled(p, r * 0.5f, palette.item, 10);
        dl->AddCircle(p, r * 0.5f, palette.outline, 10, 1.0f);
        break;
    case PORT_AUTOMAP_MARK_TRAP: {
        float k = r * 0.8f;
        ImVec2 a(p.x, p.y - k), b(p.x + k * 0.85f, p.y + k * 0.6f), c(p.x - k * 0.85f, p.y + k * 0.6f);
        dl->AddTriangleFilled(a, b, c, palette.trap);
        dl->AddTriangle(a, b, c, palette.outline, 1.0f);
        break;
    }
    case PORT_AUTOMAP_MARK_SWITCH: {
        // a lever: a base and a stick, tilted the other way once pulled
        float k = r * 0.75f, tilt = done ? -0.6f : 0.6f;
        dl->AddRectFilled(ImVec2(p.x - k * 0.6f, p.y + k * 0.2f), ImVec2(p.x + k * 0.6f, p.y + k * 0.6f), palette.stone);
        dl->AddLine(ImVec2(p.x, p.y + k * 0.3f), ImVec2(p.x + tilt * k, p.y - k * 0.8f), palette.lever, std::fmax(2.0f, k * 0.3f));
        dl->AddCircleFilled(ImVec2(p.x + tilt * k, p.y - k * 0.8f), k * 0.25f, palette.lever, 8);
        break;
    }
    case PORT_AUTOMAP_MARK_PEDESTAL: {
        float k = r * 0.7f;
        dl->AddRectFilled(ImVec2(p.x - k * 0.7f, p.y - k * 0.2f), ImVec2(p.x + k * 0.7f, p.y + k * 0.7f), palette.stone);
        dl->AddCircleFilled(ImVec2(p.x, p.y - k * 0.45f), k * 0.35f, done ? palette.pedestal : col(60, 60, 60), 10);
        dl->AddRect(ImVec2(p.x - k * 0.7f, p.y - k * 0.2f), ImVec2(p.x + k * 0.7f, p.y + k * 0.7f), palette.outline, 0.0f, 0, 1.0f);
        break;
    }
    case PORT_AUTOMAP_MARK_PASSAGE: {
        float k = r * 1.1f;
        dl->AddCircleFilled(p, k, col(40, 20, 70, 0.9f), 20);
        dl->AddCircle(p, k, palette.passage, 20, std::fmax(1.5f, k * 0.14f));
        for (int t = 0; t < 2; t++) {
            float a0 = (float)t * 3.14159265f / 3.0f - 3.14159265f / 2.0f;
            ImVec2 q[3];
            for (int n = 0; n < 3; n++) {
                float a = a0 + (float)n * 3.14159265f * 2.0f / 3.0f;
                q[n] = ImVec2(p.x + std::cos(a) * k * 0.7f, p.y + std::sin(a) * k * 0.7f);
            }
            dl->AddTriangle(q[0], q[1], q[2], palette.passage, std::fmax(1.0f, k * 0.09f));
        }
        break;
    }
    case PORT_AUTOMAP_MARK_LADDER: {
        float k = r * 0.7f;
        ImU32 c = col(200, 160, 100);
        dl->AddLine(ImVec2(p.x - k * 0.4f, p.y - k), ImVec2(p.x - k * 0.4f, p.y + k), c, 2.0f);
        dl->AddLine(ImVec2(p.x + k * 0.4f, p.y - k), ImVec2(p.x + k * 0.4f, p.y + k), c, 2.0f);
        for (int n = -1; n <= 1; n++)
            dl->AddLine(ImVec2(p.x - k * 0.4f, p.y + n * k * 0.6f), ImVec2(p.x + k * 0.4f, p.y + n * k * 0.6f), c, 2.0f);
        break;
    }
    case PORT_AUTOMAP_MARK_LIFT: {
        float k = r * 0.7f;
        dl->AddRectFilled(ImVec2(p.x - k, p.y - k * 0.6f), ImVec2(p.x + k, p.y + k * 0.6f), col(120, 120, 130));
        dl->AddTriangleFilled(ImVec2(p.x, p.y - k * 0.5f), ImVec2(p.x + k * 0.4f, p.y), ImVec2(p.x - k * 0.4f, p.y), col(240, 240, 240));
        dl->AddTriangleFilled(ImVec2(p.x, p.y + k * 0.5f), ImVec2(p.x - k * 0.4f, p.y + k * 0.05f), ImVec2(p.x + k * 0.4f, p.y + k * 0.05f), col(240, 240, 240));
        break;
    }
    default:
        break;
    }
    // the items cheat: a gold ring round a container, chest or holder that still holds something
    if (port_automap.items && (m.flags & PORT_AUTOMAP_MARK_HOLDS) &&
        (m.kind == PORT_AUTOMAP_MARK_CHEST || m.kind == PORT_AUTOMAP_MARK_CONTAINER || m.kind == PORT_AUTOMAP_MARK_REMAINS))
        dl->AddCircle(p, r * 1.15f, palette.item, 16, std::fmax(1.5f, r * 0.22f));
    // the hints cheat: a small "?" where there is a guide note
    if (port_automap.hints && (m.flags & PORT_AUTOMAP_MARK_HINT)) {
        ImVec2 bp(p.x + r * 0.95f, p.y - r * 0.95f);
        float br = std::fmax(4.0f, r * 0.5f);
        dl->AddCircleFilled(bp, br, col(60, 160, 255), 12);
        float ts = br * 1.6f;
        ImVec2 ext = map_font()->CalcTextSizeA(ts, FLT_MAX, 0.0f, "?");
        dl->AddText(map_font(), ts, ImVec2(bp.x - ext.x * 0.5f, bp.y - ext.y * 0.5f), col(255, 255, 255), "?");
    }
}

// whether a marker is on the level shown: its cell shows the slice, at about the marker's height
// whether a marker is of the level shown: its floor drawn in full there, and near the level's own height (a slice
// can climb stairs to a floor a storey up, SLICE_BAND, whose marks are that floor's). Those of other levels (a
// passage above or under, PgUp / PgDn on the full map) are drawn faint, under the level's own, with no label,
// on the minimap and the full map alike; they can be pointed at and clicked, after the level's own (pick_marker)
const int MARK_LEVEL = 450;

bool exit_on_level(const PortAutomapPlan *p, const PortAutomapMarker &m) {
    int i0 = (int)std::floor((m.x - p->x0) / PORT_AUTOMAP_CELL), i1 = (int)std::ceil((m.x + m.length - p->x0) / PORT_AUTOMAP_CELL);
    int j0 = (int)std::floor((m.z - p->z0) / PORT_AUTOMAP_CELL), j1 = (int)std::ceil((m.z + m.depth - p->z0) / PORT_AUTOMAP_CELL);
    bool any = false;
    for (int j = j0 < 0 ? 0 : j0; j < j1 && j < p->height; j++)
        for (int i = i0 < 0 ? 0 : i0; i < i1 && i < p->width; i++) {
            size_t cell = (size_t)j * p->width + i;
            if (!cache.open[cell])
                continue;
            any = true;
            if (cache.level[cell] && std::abs(cache.shown_y[cell] - (int)m.y) <= 400)
                return std::abs((int)m.y - cache.py) <= MARK_LEVEL;
        }
    return !any;
}

// a door drawn along its leaf (m.x, m.z its one end)
bool is_leaf(const PortAutomapMarker &m) {
    return (m.kind == PORT_AUTOMAP_MARK_DOOR || m.kind == PORT_AUTOMAP_MARK_LOCKED_DOOR || m.kind == PORT_AUTOMAP_MARK_SECRET ||
            m.kind == PORT_AUTOMAP_MARK_HIDDEN_DOOR) &&
           m.length > 0.0f;
}

bool on_level_shown(const PortAutomapPlan *p, const PortAutomapMarker &m) {
    if (m.kind == PORT_AUTOMAP_MARK_EXIT)
        return exit_on_level(p, m);
    float x = m.x, z = m.z;
    if (is_leaf(m)) {
        x += std::cos(m.angle) * m.length * 0.5f;
        z += std::sin(m.angle) * m.length * 0.5f;
    }
    int i = (int)std::floor((x - p->x0) / PORT_AUTOMAP_CELL), j = (int)std::floor((z - p->z0) / PORT_AUTOMAP_CELL);
    if (i < 0 || j < 0 || i >= p->width || j >= p->height)
        return true;
    size_t cell = (size_t)j * p->width + i;
    if (cache.colours[cell] == 0)
        return true; // nothing drawn there: no level to tell
    return cache.level[cell] && std::abs(cache.shown_y[cell] - (int)m.y) <= 400 && std::abs((int)m.y - cache.py) <= MARK_LEVEL;
}

void draw_markers(ImDrawList *dl, const PortAutomapPlan *p, const View &v, ImVec2 c0, ImVec2 c1, bool full, float r, float ts) {
    const PortAutomapMarker *list = shown_list;
    int count = shown_count;
    // the ways, other levels' first: their floor under the rest, their marker and name over the doors
    auto ways = [&](int part) {
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < count; i++) {
                if (list[i].kind != PORT_AUTOMAP_MARK_EXIT || on_level_shown(p, list[i]) != (pass == 1))
                    continue;
                // one label for the joins to the same map that lie close together
                bool labelled = false;
                for (int k = 0; k < i && full; k++)
                    if (list[k].kind == PORT_AUTOMAP_MARK_EXIT && first_line(list[k].text) == first_line(list[i].text) &&
                        std::fabs(list[k].x - list[i].x) < 2500.0f && std::fabs(list[k].z - list[i].z) < 2500.0f &&
                        on_level_shown(p, list[k]))
                        labelled = true;
                draw_exit(dl, p, v, list[i], c0, c1, full && !labelled, pass == 1, ts, part);
            }
    };
    ways(1);
    // the others: other levels' first (faint, under the level's own), then the level's; people and enemies over the rest
    for (int pass = 0; pass < 4; pass++) {
        if (pass == 3)
            ways(2);
        for (int i = 0; i < count; i++) {
            const PortAutomapMarker &m = list[i];
            if (m.kind == PORT_AUTOMAP_MARK_EXIT)
                continue;
            bool top = m.kind == PORT_AUTOMAP_MARK_PERSON || m.kind == PORT_AUTOMAP_MARK_ENEMY;
            bool on_level = on_level_shown(p, m);
            if ((on_level ? 2 : 0) + (top ? 1 : 0) != pass)
                continue;
            ImVec2 q = v.at(m.x, m.z);
            float pad = 4.0f * r + m.length * v.s;
            if (q.x < c0.x - pad || q.y < c0.y - pad || q.x > c1.x + pad || q.y > c1.y + pad)
                continue;
            int start = dl->VtxBuffer.Size;
            draw_icon(dl, v, m, r, p);
            if (!on_level)
                for (int k = start; k < dl->VtxBuffer.Size; k++) {
                    ImU32 &c = dl->VtxBuffer[k].col;
                    c = (c & 0x00FFFFFFu) | ((ImU32)((float)(c >> 24) * 0.4f) << 24);
                }
        }
    }
}

// the player's arrow, KF3's (and kf1-enhanced's): it points the way he faces
void draw_player(ImDrawList *dl, const View &v, const PortAutomapPlayer &player, float size) {
    ImVec2 p = v.at(player.x, player.z);
    // the game moves the player along (sin h, cos h) as he walks forward (Player_Move: RotY of +z)
    ImVec2 fwd(std::sin(player.heading), std::cos(player.heading) * ZSIGN);
    ImVec2 side(-fwd.y, fwd.x);
    ImVec2 tip(p.x + fwd.x * size, p.y + fwd.y * size);
    ImVec2 back(p.x - fwd.x * size * 0.45f, p.y - fwd.y * size * 0.45f);
    ImVec2 left(p.x - fwd.x * size * 0.7f + side.x * size * 0.65f, p.y - fwd.y * size * 0.7f + side.y * size * 0.65f);
    ImVec2 right(p.x - fwd.x * size * 0.7f - side.x * size * 0.65f, p.y - fwd.y * size * 0.7f - side.y * size * 0.65f);
    dl->AddQuadFilled(tip, left, back, right, col(255, 250, 220));
    dl->AddQuad(tip, left, back, right, col(0, 0, 0), 1.5f);
}

// the marker under the mouse of the level shown (on_level) or of the others: the nearest within reach (pixels),
// or a way whose stretch it is over; -1 none. A way wins over a door (a way often lies in a doorway, the door
// drawn over its stretch); anything else within reach wins over the way
int pick_marker_of(const PortAutomapPlan *p, const View &v, ImVec2 mouse, float reach, bool on_level) {
    const PortAutomapMarker *list = shown_list;
    int count = shown_count;
    float best = reach * reach;
    int bi = -1, way = -1;
    for (int i = 0; i < count; i++) {
        const PortAutomapMarker &m = list[i];
        if (on_level_shown(p, m) != on_level || (m.flags & PORT_AUTOMAP_MARK_WALL))
            continue; // (a hidden door not found is only wall)
        ImVec2 p = v.at(m.x, m.z);
        float d;
        if (m.kind == PORT_AUTOMAP_MARK_EXIT) {
            ImVec2 a = v.at(m.x, m.z), b = v.at(m.x + m.length, m.z + m.depth);
            bool over = mouse.x >= std::fmin(a.x, b.x) && mouse.x <= std::fmax(a.x, b.x) && mouse.y >= std::fmin(a.y, b.y) &&
                        mouse.y <= std::fmax(a.y, b.y);
            if (over && way < 0)
                way = i;
            continue;
        } else {
            if (is_leaf(m))
                p = v.at(m.x + std::cos(m.angle) * m.length * 0.5f, m.z + std::sin(m.angle) * m.length * 0.5f);
            d = (p.x - mouse.x) * (p.x - mouse.x) + (p.y - mouse.y) * (p.y - mouse.y);
        }
        if (d < best) {
            best = d;
            bi = i;
        }
    }
    if (way >= 0 && (bi < 0 || is_leaf(list[bi]) || list[bi].kind == PORT_AUTOMAP_MARK_DOOR ||
                     list[bi].kind == PORT_AUTOMAP_MARK_LOCKED_DOOR || list[bi].kind == PORT_AUTOMAP_MARK_HIDDEN_DOOR))
        return way;
    return bi;
}

// ---- The full map's frames (asked 2026-12-02: "in theme with the game") --------------------------------------------
// Built like the minimap's ring, after the game's HP gauge: brass lines, a dark maroon band, mottled blue-grey iron, dark
// studs; the words in the player menu's colours (port/ui/res/kf4.rcss: text #dde3ec, dim #8790a0) and brass.
const ImU32 BRASS = col(196, 170, 112), BRASS_DARK = col(112, 92, 56), BRASS_LIGHT = col(240, 215, 150);
const ImU32 MAROON = col(78, 33, 36, 0.97f), EDGE = col(6, 7, 8, 0.9f), SHINE = col(255, 245, 220);
const ImU32 WORDS = col(221, 227, 236), WORDS_DIM = col(135, 144, 160);

// a piece of the iron: the ring's blue-grey, a shade picked by k
ImU32 iron_shade(unsigned k, int bias) {
    unsigned h = k * 2654435761u;
    h ^= h >> 15;
    int v = (int)(h % 29u) - 14 + bias;
    return col(76 + v, 94 + v, 100 + v, 0.97f);
}

// a dark stud with a brass rim and a glint, as on the ring
void draw_stud(ImDrawList *dl, ImVec2 p, float sr) {
    dl->AddCircleFilled(p, sr, col(18, 18, 20), 12);
    dl->AddCircle(p, sr, BRASS_DARK, 12, 1.0f);
    dl->AddCircleFilled(ImVec2(p.x - sr * 0.35f, p.y - sr * 0.35f), sr * 0.3f, fade(SHINE, 0.7f), 8);
}

// the rectangle lo-hi grown by d, outlined
void outline(ImDrawList *dl, ImVec2 lo, ImVec2 hi, float d, ImU32 c, float thickness) {
    dl->AddRect(ImVec2(lo.x - d, lo.y - d), ImVec2(hi.x + d, hi.y + d), c, 0.0f, 0, thickness);
}

// a frame round the face lo-hi, band pixels wide outside it: (with maroon) a dark maroon band and a brass line, the
// mottled iron (two rows of pieces, the outer a little lighter, as on the ring), brass at both edges; dark studs at the
// corners and, with compass, brass N E S W in the middle of the sides (N, the map's top: the world's +z), studs at their
// quarters and ticks between
void draw_frame(ImDrawList *dl, ImVec2 lo, ImVec2 hi, float band, bool maroon, bool compass) {
    float line = std::fmax(1.0f, band * 0.07f);
    float iron = maroon ? band * 0.66f - line : band; // the iron's depth, out from the face
    if (maroon) {
        float d0 = iron + line, d1 = band;
        dl->AddRectFilled(ImVec2(lo.x - d1, lo.y - d1), ImVec2(hi.x + d1, lo.y - d0), MAROON);
        dl->AddRectFilled(ImVec2(lo.x - d1, hi.y + d0), ImVec2(hi.x + d1, hi.y + d1), MAROON);
        dl->AddRectFilled(ImVec2(lo.x - d1, lo.y - d0), ImVec2(lo.x - d0, hi.y + d0), MAROON);
        dl->AddRectFilled(ImVec2(hi.x + d0, lo.y - d0), ImVec2(hi.x + d1, hi.y + d0), MAROON);
    }
    // the iron: the top and bottom strips the full width (corners and all), the sides between them; pieces narrower
    // along the band than across it, like the ring's
    float piece = iron * 0.5f, length = iron * 0.3f;
    unsigned seed = 0;
    for (int row = 0; row < 2; row++) {
        float d0 = piece * (float)row, d1 = piece * (float)(row + 1);
        for (int side = 0; side < 4; side++) {
            float from = side < 2 ? lo.x - d1 : lo.y - d0, to = side < 2 ? hi.x + d1 : hi.y + d0;
            int n = std::max(1, (int)std::ceil((to - from) / length));
            float step = (to - from) / (float)n;
            for (int k = 0; k < n; k++, seed++) {
                float a = from + step * (float)k, b = a + step;
                ImVec2 q0 = side == 0   ? ImVec2(a, lo.y - d1)
                            : side == 1 ? ImVec2(a, hi.y + d0)
                            : side == 2 ? ImVec2(lo.x - d1, a)
                                        : ImVec2(hi.x + d0, a);
                ImVec2 q1 = side == 0   ? ImVec2(b, lo.y - d0)
                            : side == 1 ? ImVec2(b, hi.y + d1)
                            : side == 2 ? ImVec2(lo.x - d0, b)
                                        : ImVec2(hi.x + d1, b);
                dl->AddRectFilled(q0, q1, iron_shade(seed, row ? 6 : -4));
            }
        }
    }
    outline(dl, lo, hi, band - line * 0.5f, BRASS, line);
    outline(dl, lo, hi, band + 0.5f, EDGE, 1.0f);
    if (maroon)
        outline(dl, lo, hi, iron + line * 0.5f, BRASS, line);
    outline(dl, lo, hi, line * 0.5f, BRASS, line);
    outline(dl, lo, hi, -0.5f, EDGE, 1.0f);
    float mid = iron * 0.5f;
    draw_stud(dl, ImVec2(lo.x - mid, lo.y - mid), iron * 0.4f);
    draw_stud(dl, ImVec2(hi.x + mid, lo.y - mid), iron * 0.4f);
    draw_stud(dl, ImVec2(hi.x + mid, hi.y + mid), iron * 0.4f);
    draw_stud(dl, ImVec2(lo.x - mid, hi.y + mid), iron * 0.4f);
    if (!compass)
        return;
    // along each side, at t from 0 to 1: the place on the iron's middle, and the way across the band
    auto along = [&](int side, float t) {
        return side == 0   ? ImVec2(lo.x + (hi.x - lo.x) * t, lo.y - mid)
               : side == 1 ? ImVec2(hi.x + mid, lo.y + (hi.y - lo.y) * t)
               : side == 2 ? ImVec2(lo.x + (hi.x - lo.x) * t, hi.y + mid)
                           : ImVec2(lo.x - mid, lo.y + (hi.y - lo.y) * t);
    };
    for (int side = 0; side < 4; side++) {
        draw_stud(dl, along(side, 0.25f), iron * 0.32f);
        draw_stud(dl, along(side, 0.75f), iron * 0.32f);
        for (int k = 1; k < 8; k += 2) {
            ImVec2 p = along(side, (float)k / 8.0f), d = side == 0 || side == 2 ? ImVec2(0.0f, 1.0f) : ImVec2(1.0f, 0.0f);
            float h = iron * 0.22f;
            dl->AddLine(ImVec2(p.x - d.x * h, p.y - d.y * h), ImVec2(p.x + d.x * h, p.y + d.y * h), BRASS_DARK, line);
        }
    }
    // the letters on dark discs rimmed in brass across the band, like the gauge's orb
    static const char *const names[4] = {"N", "E", "S", "W"};
    float disc = band * 0.62f, ts = disc * 1.25f;
    for (int q = 0; q < 4; q++) {
        ImVec2 p = along(q, 0.5f);
        p = q == 0 ? ImVec2(p.x, lo.y - band * 0.5f)
            : q == 1 ? ImVec2(hi.x + band * 0.5f, p.y)
            : q == 2 ? ImVec2(p.x, hi.y + band * 0.5f)
                     : ImVec2(lo.x - band * 0.5f, p.y);
        dl->AddCircleFilled(p, disc + 1.0f, EDGE, 24);
        dl->AddCircleFilled(p, disc, col(20, 20, 23), 24);
        dl->AddCircle(p, disc - line * 0.5f, BRASS, 24, line);
        dl->AddCircle(p, disc * 0.8f, BRASS_DARK, 24, 1.0f);
        centred_letter(dl, p, ts, q == 0 ? BRASS_LIGHT : BRASS, names[q]);
    }
}

// a soft shadow inside the face's edges, as if it lay under the frame
void draw_face_shadow(ImDrawList *dl, ImVec2 lo, ImVec2 hi, float depth) {
    ImU32 dark = col(34, 22, 12, 0.6f), clear = col(34, 22, 12, 0.0f);
    dl->AddRectFilledMultiColor(lo, ImVec2(hi.x, lo.y + depth), dark, dark, clear, clear);
    dl->AddRectFilledMultiColor(ImVec2(lo.x, hi.y - depth), hi, clear, clear, dark, dark);
    dl->AddRectFilledMultiColor(lo, ImVec2(lo.x + depth, hi.y), dark, clear, clear, dark);
    dl->AddRectFilledMultiColor(ImVec2(hi.x - depth, lo.y), hi, clear, dark, dark, clear);
}

// a small plate (the label, the buttons): dark, edged in brass, a hairline of iron inside and a dark line outside
void draw_plate(ImDrawList *dl, ImVec2 lo, ImVec2 hi, ImU32 fill) {
    dl->AddRectFilled(lo, hi, fill);
    outline(dl, lo, hi, 1.0f, EDGE, 1.0f);
    outline(dl, lo, hi, 0.0f, BRASS, 1.5f);
    outline(dl, lo, hi, -2.5f, col(110, 128, 136, 0.55f), 1.0f);
}

// a brass rule from x0 to x1 at y, a small diamond in its middle
void draw_rule(ImDrawList *dl, float x0, float x1, float y, float d) {
    float m = (x0 + x1) * 0.5f;
    dl->AddLine(ImVec2(x0, y), ImVec2(m - d * 1.8f, y), BRASS_DARK, 1.0f);
    dl->AddLine(ImVec2(m + d * 1.8f, y), ImVec2(x1, y), BRASS_DARK, 1.0f);
    dl->AddQuadFilled(ImVec2(m, y - d), ImVec2(m + d, y), ImVec2(m, y + d), ImVec2(m - d, y), BRASS);
}

// the marker under the mouse: the level's own first (where one of another level lies under it too, the one drawn
// in full is meant), else another level's faint one
int pick_marker(const PortAutomapPlan *p, const View &v, ImVec2 mouse, float reach) {
    int bi = pick_marker_of(p, v, mouse, reach, true);
    return bi >= 0 ? bi : pick_marker_of(p, v, mouse, reach, false);
}

// the marker under the mouse, labelled beside it (another level's: said so, above or below the player's)
void draw_hover(ImDrawList *dl, const PortAutomapPlan *p, const View &v, ImVec2 mouse, ImVec2 g0, ImVec2 g1, float ts, float reach) {
    int bi = pick_marker(p, v, mouse, reach);
    if (bi < 0)
        return;
    const char *label = shown_list[bi].text;
    char text[300];
    if (!on_level_shown(p, shown_list[bi])) {
        // (y grows downward)
        std::snprintf(text, sizeof(text), (int)shown_list[bi].y > cache.py ? port_own_text("%s\n(another level, below)")
                                                                         : port_own_text("%s\n(another level, above)"),
                      label);
        label = text;
    }
    ImFont *font = map_font();
    ImVec2 ext = font->CalcTextSizeA(ts, FLT_MAX, ts * 26.0f, label);
    float pad = ts * 0.55f;
    ImVec2 at(mouse.x + ts, mouse.y + ts * 0.6f);
    if (at.x + ext.x + pad > g1.x)
        at.x = mouse.x - ts - ext.x - pad;
    if (at.y + ext.y + pad > g1.y)
        at.y = mouse.y - ext.y - pad * 2.0f;
    at.x = std::fmax(at.x, g0.x + pad);
    at.y = std::fmax(at.y, g0.y + pad);
    draw_plate(dl, ImVec2(at.x - pad, at.y - pad), ImVec2(at.x + ext.x + pad, at.y + ext.y + pad), col(10, 11, 13, 0.95f));
    dl->AddText(font, ts, at, WORDS, label, nullptr, ts * 26.0f);
}

bool any_marker(int kind, int flags = 0) {
    const PortAutomapMarker *list = shown_list;
    int count = shown_count;
    for (int i = 0; i < count; i++)
        if (list[i].kind == kind && (list[i].flags & flags) == flags)
            return true;
    return false;
}

bool any_layer(const PortAutomapPlan *p, int kind) {
    size_t cells = (size_t)p->width * p->height;
    for (size_t c = 0; c < cells; c++)
        if (cache.colours[c] != 0) {
            for (int n = 0; n < PORT_AUTOMAP_LAYERS; n++)
                if (p->layers[c * PORT_AUTOMAP_LAYERS + n].kind == kind && layer_visible(p, c, n) &&
                    !(p->layers[c * PORT_AUTOMAP_LAYERS + n].flags & PORT_AUTOMAP_FAR))
                    return true;
        }
    return false;
}

// the legend in the face lo-hi of its frame: a heading, then an entry for each colour and mark the map shows, smaller
// when they do not all fit
void draw_legend(ImDrawList *dl, const PortAutomapPlan *p, ImVec2 lo, ImVec2 hi, float ts) {
    struct Entry {
        ImU32 c;
        const char *label;
        int shape;
    } list[40];
    int count = 0;
    auto entry = [&](ImU32 c, const char *label, int shape) {
        if (count < 40)
            list[count++] = {c, label, shape};
    };
    entry(floor_colour(0, 0), port_own_text("Floor (darker is lower)"), 0);
    entry(palette.wall, port_own_text("Wall"), 0);
    if (any_layer(p, PORT_AUTOMAP_WATER))
        entry(palette.water, port_own_text("Water"), 0);
    if (any_layer(p, PORT_AUTOMAP_FIRE))
        entry(palette.fire, port_own_text("Lava (burns)"), 0);
    if (any_layer(p, PORT_AUTOMAP_POISON))
        entry(palette.poison, port_own_text("Poison"), 0);
    if (any_layer(p, PORT_AUTOMAP_HURT))
        entry(palette.hurt, port_own_text("Acid (wears equipment)"), 0);
    if (any_layer(p, PORT_AUTOMAP_DEATH))
        entry(palette.death, port_own_text("Deadly: falling in kills"), 0);
    if (any_marker(PORT_AUTOMAP_MARK_EXIT))
        entry(palette.exit, port_own_text("Way to another map"), 2);
    entry(palette.door, port_own_text("Door"), 1);
    entry(palette.locked, port_own_text("Locked door"), 1);
    entry(palette.chest, port_own_text("Chest"), 0);
    entry(palette.chest, port_own_text("Chest (opened)"), 2);
    if (any_marker(PORT_AUTOMAP_MARK_CONTAINER))
        entry(palette.barrel, port_own_text("Barrel, pot, box"), 3);
    if (any_marker(PORT_AUTOMAP_MARK_REMAINS))
        entry(palette.bone, port_own_text("Bones, grave"), 3);
    if (any_marker(PORT_AUTOMAP_MARK_REMAINS, PORT_AUTOMAP_MARK_DONE))
        entry(col(150, 145, 130), port_own_text("Bones, grave (checked)"), 3);
    if (any_marker(PORT_AUTOMAP_MARK_SAVE))
        entry(palette.save, port_own_text("Save point"), 0);
    if (any_marker(PORT_AUTOMAP_MARK_SWITCH))
        entry(palette.lever, port_own_text("Switch"), 1);
    if (any_marker(PORT_AUTOMAP_MARK_PEDESTAL))
        entry(palette.pedestal, port_own_text("Pedestal, marker"), 0);
    if (any_marker(PORT_AUTOMAP_MARK_PASSAGE))
        entry(palette.passage, port_own_text("Symbol of passage"), 2);
    if (any_marker(PORT_AUTOMAP_MARK_EXAMINE))
        entry(palette.stone, port_own_text("Something to look at"), 3);
    if (any_marker(PORT_AUTOMAP_MARK_EXAMINE, PORT_AUTOMAP_MARK_DONE))
        entry(col(95, 95, 95), port_own_text("Something to look at (checked)"), 3);
    entry(palette.person, port_own_text("Person"), 3);
    if (any_marker(PORT_AUTOMAP_MARK_PERSON, PORT_AUTOMAP_MARK_ABSENT))
        entry(palette.person, port_own_text("Person, not here now"), 4);
    if (port_automap.items)
        entry(palette.item, port_own_text("Item"), 3);
    if (any_marker(PORT_AUTOMAP_MARK_ITEM, PORT_AUTOMAP_MARK_GIVEN))
        entry(palette.item, port_own_text("Item the story gives"), 4);
    if (port_automap.enemies)
        entry(palette.enemy, port_own_text("Enemy"), 3);
    if (port_automap.secrets) {
        entry(palette.trap, port_own_text("Trap"), 0);
        entry(palette.secret, port_own_text("Hidden wall or door"), 0);
        if (any_marker(PORT_AUTOMAP_MARK_HIDDEN_DOOR))
            entry(palette.found_door, port_own_text("Hidden door (found)"), 1);
    }
    if (port_automap.items)
        entry(palette.item, port_own_text("Holds something (ring)"), 2);
    if (port_automap.hints)
        entry(col(60, 160, 255), port_own_text("Guide note (?)"), 3);

    ImFont *font = map_font();
    float pad = ts * 0.7f, hs = ts * 1.15f;
    ImVec2 head = font->CalcTextSizeA(hs, FLT_MAX, 0.0f, "Legend");
    float y = lo.y + pad * 0.7f;
    text(dl, ImVec2((lo.x + hi.x - head.x) * 0.5f, y), hs, BRASS_LIGHT, "Legend");
    y += head.y + pad * 0.45f;
    draw_rule(dl, lo.x + pad, hi.x - pad, y, ts * 0.22f);
    y += pad * 0.8f;
    // as large as fits the face, at most ts
    float widest = 0.0f;
    for (int k = 0; k < count; k++)
        widest = std::fmax(widest, font->CalcTextSizeA(ts, FLT_MAX, 0.0f, list[k].label).x);
    float scale = 1.0f, room_h = hi.y - pad * 0.5f - y, room_w = hi.x - lo.x - pad * 2.0f;
    if ((float)count * ts * 1.2f > room_h && count > 0)
        scale = room_h / ((float)count * ts * 1.2f);
    if ((ts * 1.3f + widest) * scale > room_w)
        scale = room_w / (ts * 1.3f + widest);
    float es = ts * scale;
    ImVec2 at(lo.x + pad, y);
    for (int k = 0; k < count; k++) {
        ImU32 c = list[k].c;
        ImVec2 cc(at.x + es * 0.5f, at.y + es * 0.55f);
        ImVec2 s0(cc.x - es * 0.35f, cc.y - es * 0.3f), s1(cc.x + es * 0.35f, cc.y + es * 0.3f);
        // (on a chip of the map's sheet, as on the map)
        dl->AddRectFilled(ImVec2(cc.x - es * 0.5f, cc.y - es * 0.45f), ImVec2(cc.x + es * 0.5f, cc.y + es * 0.45f), palette.sheet);
        if (list[k].shape == 1)
            dl->AddLine(ImVec2(cc.x - es * 0.4f, cc.y), ImVec2(cc.x + es * 0.4f, cc.y), c, std::fmax(2.0f, es * 0.18f));
        else if (list[k].shape == 2)
            dl->AddRect(s0, s1, c, 0.0f, 0, std::fmax(1.5f, es * 0.12f));
        else if (list[k].shape == 3)
            dl->AddCircleFilled(cc, es * 0.3f, c, 12);
        else if (list[k].shape == 4) { // faint: not there now
            dl->AddCircleFilled(cc, es * 0.3f, fade(c, 0.2f), 12);
            dl->AddCircle(cc, es * 0.3f, fade(c, 0.65f), 12, std::fmax(1.0f, es * 0.08f));
        } else {
            dl->AddRectFilled(s0, s1, c);
            dl->AddRect(s0, s1, col(135, 144, 160, 0.45f));
        }
        text(dl, ImVec2(at.x + es * 1.3f, at.y), es, WORDS, list[k].label);
        at.y += es * 1.2f;
    }
}

// the keys along the bottom, as in the player menu: each key in brass and what it does in grey, on lines centred between
// x0 and x1 from y, made smaller when two lines are not enough
void draw_keys(ImDrawList *dl, float x0, float x1, float y, float ts) {
    char key[64] = "M";
    int binding = port_controls_binding(ACTION_MAP, 0);
    if (binding != 0)
        port_controls_binding_label(binding, key, sizeof(key));
    char close[80];
    std::snprintf(close, sizeof(close), "%s / Esc", key);
    const char *const items[][2] = {{"Scroll", "zoom"},
                                    {"Drag", "move"},
                                    {"Right click", "fit"},
                                    {"PgUp / PgDn, Shift+scroll", "other levels"},
                                    {"Point at a marker", "details"},
                                    {"Click a way", "show that map"},
                                    {"Backspace", "back"},
                                    {"Home", "your map"},
                                    {close, "close"}};
    constexpr int n = (int)(sizeof(items) / sizeof(items[0]));
    const char *sep = "   \xC2\xB7   "; // (a middle dot)
    ImFont *font = map_font();
    float width = x1 - x0, fs = ts;
    int line_of[n];
    float line_w[n];
    int lines = 0;
    for (int tries = 0; tries < 8; tries++, fs *= 0.92f) {
        float gap = fs * 0.4f, sw = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, sep).x, w = 0.0f;
        lines = 0;
        for (int k = 0; k < n; k++) {
            float iw = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, items[k][0]).x + gap +
                       font->CalcTextSizeA(fs, FLT_MAX, 0.0f, items[k][1]).x;
            if (k == 0 || w + sw + iw > width) {
                if (k > 0)
                    line_w[lines++] = w;
                w = iw;
            } else {
                w += sw + iw;
            }
            line_of[k] = lines;
        }
        line_w[lines++] = w;
        if (lines <= 2)
            break;
    }
    float gap = fs * 0.4f, sw = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, sep).x, lh = fs * 1.35f;
    float x = 0.0f;
    for (int k = 0; k < n; k++) {
        int l = line_of[k];
        if (k == 0 || line_of[k - 1] != l)
            x = (x0 + x1 - line_w[l]) * 0.5f;
        else {
            text(dl, ImVec2(x, y + lh * (float)l), fs, BRASS_DARK, sep);
            x += sw;
        }
        text(dl, ImVec2(x, y + lh * (float)l), fs, BRASS, items[k][0]);
        x += font->CalcTextSizeA(fs, FLT_MAX, 0.0f, items[k][0]).x + gap;
        text(dl, ImVec2(x, y + lh * (float)l), fs, WORDS_DIM, items[k][1]);
        x += font->CalcTextSizeA(fs, FLT_MAX, 0.0f, items[k][1]).x;
    }
}

// the picture's place, in ImGui's coordinates
void picture(int x, int y, int width, int height, ImVec2 &p0, ImVec2 &p1) {
    ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
    float sx = scale.x > 0.0f ? scale.x : 1.0f, sy = scale.y > 0.0f ? scale.y : 1.0f;
    p0 = ImVec2((float)x / sx, (float)y / sy);
    p1 = ImVec2((float)(x + width) / sx, (float)(y + height) / sy);
    if (p1.x - p0.x < 32.0f || p1.y - p0.y < 32.0f) {
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        p0 = vp->WorkPos;
        p1 = ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y);
    }
}

// the minimap's square in the picture g0-g1, from the settings (also with it off): in the HUD's area, as the game's
// gauges are (port_hud_fraction); where the player put it with the HUD layout editor (port/include/port/hud_layout.h)
// once moved. hud_box (when given): the square in the HUD area, in HUD pixels.
void minimap_square(ImVec2 g0, ImVec2 g1, ImVec2 &lo, ImVec2 &hi, float *hud_box = nullptr) {
    PortHudExtent area = port_hud_extent();
    PortHudToWindow to = port_hud_to_window(area, g0.x, g0.y, g1.x - g0.x, g1.y - g0.y);
    float inset = (g1.x - g0.x) * (1.0f - port_hud_fraction()) * 0.5f;
    g0.x += inset;
    g1.x -= inset;
    float gh = g1.y - g0.y;
    float side = gh * (float)port_automap.minimap_size / 100.0f, margin = gh * 0.025f;
    int corner = port_automap.minimap_corner;
    bool right = corner == 0 || corner == 1, bottom = corner == 1 || corner == 3;
    // top right below the compass, top left below the HP and MP gauges
    float top = corner == 0 ? g0.y + gh * 0.16f : bottom ? g1.y - side - margin : g0.y + gh * 0.22f;
    lo = ImVec2(right ? g1.x - side - margin : g0.x + margin, top);
    hi = ImVec2(lo.x + side, lo.y + side);
    PortHudPlace place = port_hud_place(PORT_HUD_MINIMAP);
    float w = side / to.ux, h = side / to.uy, x0 = (lo.x - to.x0) / to.ux, y0 = (lo.y - to.y0) / to.uy;
    if (place.moved) {
        port_hud_place_box(&place, area.width, w, h, &x0, &y0);
        lo = ImVec2(to.x0 + x0 * to.ux, to.y0 + y0 * to.uy);
        hi = ImVec2(lo.x + side, lo.y + side);
    }
    if (hud_box != nullptr) {
        hud_box[0] = x0, hud_box[1] = y0, hud_box[2] = w, hud_box[3] = h;
    }
}

// ---- The minimap's round face (asked 2026-12-02) ---------------------------------------------------------------
// ImGui clips only to rectangles, so the minimap's map is drawn into a list of its own and copied into the picture's
// with each triangle cut to the circle (Sutherland-Hodgman against a polygon of ROUND_SIDES sides just inside it),
// colours and texture places carried along the cuts. The ring round it is drawn after the game's own HP gauge frame.
constexpr int ROUND_SIDES = 96;
constexpr float ROUND_PI = 3.14159265f;

ImDrawVert mix(const ImDrawVert &a, const ImDrawVert &b, float t) {
    ImDrawVert m;
    m.pos = ImVec2(a.pos.x + (b.pos.x - a.pos.x) * t, a.pos.y + (b.pos.y - a.pos.y) * t);
    m.uv = ImVec2(a.uv.x + (b.uv.x - a.uv.x) * t, a.uv.y + (b.uv.y - a.uv.y) * t);
    m.col = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = (float)((a.col >> s) & 0xFF), y = (float)((b.col >> s) & 0xFF);
        m.col |= (ImU32)(x + (y - x) * t + 0.5f) << s;
    }
    return m;
}

// from's triangles into dl, cut to the circle at c of radius r
void copy_round(ImDrawList *dl, const ImDrawList *from, ImVec2 c, float r) {
    const float apothem = r * std::cos(ROUND_PI / ROUND_SIDES);
    ImVec2 normal[ROUND_SIDES];
    for (int k = 0; k < ROUND_SIDES; k++) {
        float a = ((float)k + 0.5f) * 2.0f * ROUND_PI / ROUND_SIDES;
        normal[k] = ImVec2(std::cos(a), std::sin(a));
    }
    ImDrawVert buf[2][ROUND_SIDES + 8];
    for (const ImDrawCmd &cmd : from->CmdBuffer) {
        if (cmd.ElemCount == 0 || cmd.UserCallback != nullptr)
            continue;
        dl->PushTexture(cmd.TexRef);
        for (unsigned e = 0; e + 2 < cmd.ElemCount; e += 3) {
            ImDrawVert *poly = buf[0];
            int n = 3;
            bool inside = true;
            for (int k = 0; k < 3; k++) {
                poly[k] = from->VtxBuffer[(int)cmd.VtxOffset + from->IdxBuffer[(int)(cmd.IdxOffset + e) + k]];
                float dx = poly[k].pos.x - c.x, dy = poly[k].pos.y - c.y;
                inside = inside && dx * dx + dy * dy <= apothem * apothem;
            }
            for (int k = 0; k < ROUND_SIDES && !inside && n >= 3; k++) {
                // (the side's half plane: inside where the distance along its normal is at most the apothem)
                float d[ROUND_SIDES + 8];
                bool any_out = false;
                for (int i = 0; i < n; i++) {
                    d[i] = (poly[i].pos.x - c.x) * normal[k].x + (poly[i].pos.y - c.y) * normal[k].y - apothem;
                    any_out = any_out || d[i] > 0.0f;
                }
                if (!any_out)
                    continue;
                ImDrawVert *out = poly == buf[0] ? buf[1] : buf[0];
                int m = 0;
                for (int i = 0; i < n && m < ROUND_SIDES + 6; i++) {
                    int j = (i + 1) % n;
                    if (d[i] <= 0.0f)
                        out[m++] = poly[i];
                    if ((d[i] <= 0.0f) != (d[j] <= 0.0f))
                        out[m++] = mix(poly[i], poly[j], d[i] / (d[i] - d[j]));
                }
                poly = out;
                n = m;
            }
            if (n < 3)
                continue;
            dl->PrimReserve((n - 2) * 3, n);
            ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
            for (int i = 0; i < n; i++)
                dl->PrimWriteVtx(poly[i].pos, poly[i].uv, poly[i].col);
            for (int i = 1; i + 1 < n; i++) {
                dl->PrimWriteIdx(base);
                dl->PrimWriteIdx((ImDrawIdx)(base + i));
                dl->PrimWriteIdx((ImDrawIdx)(base + i + 1));
            }
        }
        dl->PopTexture();
    }
}

// the ring round the face (radius face to r), after the game's own HP gauge frame: a dark maroon outer band and a
// mottled blue-grey iron band, each edged in thin brass; brass N E S W in the iron (N, the map's top: the world's +z,
// as on the game's own picture maps), ticks between them, and dark studs on the diagonals like the gauge's small orb
void draw_ring(ImDrawList *dl, ImVec2 c, float r, float face) {
    const ImU32 brass = col(196, 170, 112), brass_dark = col(112, 92, 56), maroon = col(78, 33, 36, 0.97f);
    const ImU32 black = col(6, 7, 8, 0.9f), shine = col(255, 245, 220);
    float band = r - face, line = std::fmax(1.0f, band * 0.07f);
    float outer_in = r - band * 0.34f, iron_out = outer_in - line, iron_mid = (face + iron_out) * 0.5f;
    dl->AddCircle(c, (outer_in + r) * 0.5f, maroon, ROUND_SIDES, r - outer_in);
    // the iron, stone-mottled: small pieces of slightly different shades, unsmoothed (no seams between them)
    const int pieces = ROUND_SIDES * 2;
    ImDrawListFlags flags = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (int k = 0; k < pieces; k++) {
        float a0 = (float)k * 2.0f * ROUND_PI / pieces, a1 = (float)(k + 1) * 2.0f * ROUND_PI / pieces;
        for (int ring_half = 0; ring_half < 2; ring_half++) {
            float q0 = ring_half ? iron_mid : face, q1 = ring_half ? iron_out : iron_mid;
            unsigned h = (unsigned)(k * 2 + ring_half) * 2654435761u;
            h ^= h >> 15;
            int v = (int)(h % 29u) - 14 + (ring_half ? 6 : -4);
            ImU32 c0 = col(76 + v, 94 + v, 100 + v, 0.97f);
            dl->AddQuadFilled(ImVec2(c.x + std::cos(a0) * q0, c.y + std::sin(a0) * q0),
                              ImVec2(c.x + std::cos(a0) * q1, c.y + std::sin(a0) * q1),
                              ImVec2(c.x + std::cos(a1) * q1, c.y + std::sin(a1) * q1),
                              ImVec2(c.x + std::cos(a1) * q0, c.y + std::sin(a1) * q0), c0);
        }
    }
    dl->Flags = flags;
    dl->AddCircle(c, r - line * 0.5f, brass, ROUND_SIDES, line);
    dl->AddCircle(c, r + line * 0.5f, black, ROUND_SIDES, 1.0f);
    dl->AddCircle(c, outer_in - line * 0.5f, brass, ROUND_SIDES, line);
    dl->AddCircle(c, face + line * 0.5f, brass, ROUND_SIDES, line);
    dl->AddCircle(c, face - 0.5f, black, ROUND_SIDES, 1.0f);
    float iron = iron_out - face;
    for (int k = 0; k < 24; k++) {
        if (k % 6 == 0)
            continue; // (the letters' places)
        float a = (float)k * ROUND_PI / 12.0f;
        ImVec2 d(std::sin(a), -std::cos(a));
        if (k % 3 == 0) {
            ImVec2 p(c.x + d.x * iron_mid, c.y + d.y * iron_mid);
            float sr = iron * 0.3f;
            dl->AddCircleFilled(p, sr, col(18, 18, 20), 12);
            dl->AddCircle(p, sr, brass_dark, 12, 1.0f);
            dl->AddCircleFilled(ImVec2(p.x - sr * 0.35f, p.y - sr * 0.35f), sr * 0.3f, fade(shine, 0.7f), 8);
        } else {
            float a0 = face + iron * 0.28f, a1 = face + iron * 0.72f;
            dl->AddLine(ImVec2(c.x + d.x * a0, c.y + d.y * a0), ImVec2(c.x + d.x * a1, c.y + d.y * a1), brass_dark, line);
        }
    }
    static const char *const names[4] = {"N", "E", "S", "W"};
    float ts = iron * 1.05f;
    for (int q = 0; q < 4; q++) {
        float a = (float)q * ROUND_PI * 0.5f;
        centred_letter(dl, ImVec2(c.x + std::sin(a) * iron_mid, c.y - std::cos(a) * iron_mid), ts,
                       q == 0 ? col(240, 215, 150) : brass, names[q]);
    }
}

void draw_minimap(const PortAutomapPlayer &player, ImVec2 g0, ImVec2 g1) {
    shown_count = port_automap_markers(&shown_list);
    const PortAutomapPlan *p = current_plan(port_automap_plan(), player, false);
    if (p == nullptr)
        return;
    ImVec2 lo, hi;
    float hud_box[4];
    minimap_square(g0, g1, lo, hi, hud_box);
    port_hud_drawn(PORT_HUD_MINIMAP, hud_box[0], hud_box[1], hud_box[2], hud_box[3]); // (for the HUD layout editor)
    float side = hi.x - lo.x;
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    float alpha = (float)port_automap.opacity / 100.0f * port_hud_fade_alpha(); // (fades with the HUD)
    if (alpha <= 0.0f)
        return;
    ImVec2 centre((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
    float radius = side * 0.5f, face = radius - std::fmax(9.0f, side * 0.1f);
    dl->AddCircleFilled(centre, face + 1.0f, fade(palette.sheet, alpha), ROUND_SIDES);
    static ImDrawList *round_list = nullptr; // (the map before it is cut to the face)
    if (round_list == nullptr)
        round_list = IM_NEW(ImDrawList)(ImGui::GetDrawListSharedData());
    round_list->_ResetForNewFrame();
    round_list->PushTexture(ImGui::GetIO().Fonts->TexRef);
    round_list->PushClipRect(lo, hi, false);
    View v;
    v.o = centre;
    v.cx = player.x;
    v.cz = player.z;
    v.s = side / (2.0f * (float)port_automap.minimap_zoom * 100.0f);
    draw_cells(round_list, p, v, lo, hi, alpha, std::fmax(4.0f, side * 0.03f));
    draw_paper(round_list, v, lo, hi, alpha);
    float r = std::fmax(3.5f, side * 0.022f);
    draw_markers(round_list, p, v, lo, hi, false, r, 0.0f);
    draw_player(round_list, v, player, std::fmax(5.0f, side * 0.045f));
    copy_round(dl, round_list, centre, face);
    draw_ring(dl, centre, radius, face);
}

// the map browser's buttons in the full map's top right corner (shown while another map is browsed): Back and
// Home, as label and rectangle; the one under a click, -1 none
struct Button {
    const char *label;
    ImVec2 lo, hi;
};

int browse_buttons(ImDrawList *dl, ImVec2 g0, ImVec2 g1, float ts, ImVec2 mouse, bool click, Button out[2]) {
    float gh = g1.y - g0.y, pad = ts * 0.45f;
    const char *labels[2] = {port_own_text("Back (Backspace)"), port_own_text("Home (Home)")};
    float x = g1.x - gh * 0.04f;
    int hit = -1;
    for (int k = 1; k >= 0; k--) {
        ImVec2 ext = map_font()->CalcTextSizeA(ts, FLT_MAX, 0.0f, labels[k]);
        out[k].label = labels[k];
        out[k].hi = ImVec2(x, g0.y + gh * 0.02f + ext.y + pad * 2.0f);
        out[k].lo = ImVec2(x - ext.x - pad * 2.0f, g0.y + gh * 0.02f);
        x = out[k].lo.x - ts * 0.6f;
        bool over = mouse.x >= out[k].lo.x && mouse.x < out[k].hi.x && mouse.y >= out[k].lo.y && mouse.y < out[k].hi.y;
        draw_plate(dl, out[k].lo, out[k].hi, over ? col(58, 70, 78, 0.97f) : col(14, 16, 19, 0.95f));
        text(dl, ImVec2(out[k].lo.x + pad, out[k].lo.y + pad), ts, over ? BRASS_LIGHT : WORDS, labels[k]);
        if (over && click)
            hit = k;
    }
    return hit;
}

// a way's marker clicked (or named by KF4_AUTOMAP_BROWSE): its map is shown, when it can be
void browse_way(const PortAutomapMarker &m) {
    if (m.kind != PORT_AUTOMAP_MARK_EXIT || !(m.flags & PORT_AUTOMAP_MARK_BROWSE))
        return;
    if (!port_automap_browse(m.map, m.to[0], m.to[1], m.to[2]))
        std::fprintf(stderr, "[automap] map %03d cannot be shown\n", m.map);
}

// KF4_AUTOMAP_BROWSE=step,step,...: as each test picture of the full map opens it, the next step: a map's
// number clicks the way into it on the map shown, "back" and "home" the buttons, "self" shows the player's own
// map built as a browsed map is (port_automap_browse_self_test), nothing does nothing
void test_browse_step() {
    if (!test_browse_read) {
        test_browse_read = true;
        if (const char *t = std::getenv("KF4_AUTOMAP_BROWSE")) {
            std::string spec = t;
            size_t at = 0;
            while (at <= spec.size()) {
                size_t end = spec.find(',', at);
                test_browse.push_back(spec.substr(at, end == std::string::npos ? std::string::npos : end - at));
                if (end == std::string::npos)
                    break;
                at = end + 1;
            }
        }
    }
    if (test_browse_next >= test_browse.size())
        return;
    std::string step = test_browse[test_browse_next++];
    if (step == "back") {
        port_automap_browse_back();
    } else if (step == "home") {
        port_automap_browse_home();
    } else if (step == "self") { // the player's own map built as a browsed one, to check its markers
        port_automap_browse_self_test();
    } else if (!step.empty()) {
        int map = std::atoi(step.c_str());
        const PortAutomapMarker *list;
        int count = port_automap_browsing() >= 0 ? port_automap_browse_markers(&list) : port_automap_markers(&list);
        for (int i = 0; i < count; i++)
            if (list[i].kind == PORT_AUTOMAP_MARK_EXIT && list[i].map == map) {
                if (!(list[i].flags & PORT_AUTOMAP_MARK_BROWSE))
                    std::fprintf(stderr, "[automap] KF4_AUTOMAP_BROWSE: the way into map %03d is not clickable\n", map);
                browse_way(list[i]);
                return;
            }
        std::fprintf(stderr, "[automap] KF4_AUTOMAP_BROWSE: no way into map %03d on the map shown\n", map);
    }
}

void draw_full(const PortAutomapPlayer &own, ImVec2 g0, ImVec2 g1) {
    if (!test_level_read) {
        test_level_read = true;
        if (const char *t = std::getenv("KF4_AUTOMAP_LEVEL"))
            test_level = std::atoi(t);
        if (const char *t = std::getenv("KF4_AUTOMAP_ZOOM"))
            test_zoom_at = std::sscanf(t, "%f,%f,%f", &test_zoom, &test_zoom_x, &test_zoom_z) == 3;
    }
    if (shot_open && test_level != 0 && view_level != test_level) {
        view_level = test_level;
        view_level_set = false;
    }
    // the map shown: the player's own, or the one browsed (seen from the way it was reached by)
    int browsing = port_automap_browsing();
    PortAutomapPlayer player = own;
    const PortAutomapPlan *shown = port_automap_plan();
    if (browsing >= 0) {
        port_automap_browse_focus(&player);
        shown = port_automap_browse_plan();
        shown_count = port_automap_browse_markers(&shown_list);
    } else {
        shown_count = port_automap_markers(&shown_list);
    }
    if (browsing != shown_browsed) {
        // another map: fitted again, at the level it is seen from
        shown_browsed = browsing;
        zoom = 1.0f;
        centred = false;
        if (!shot_open || test_level == 0) {
            view_level = 0;
            view_level_set = false;
        }
    }
    const PortAutomapPlan *p = current_plan(shown, player, true);
    if (p == nullptr)
        return;
    float gh = g1.y - g0.y;
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    // the player menu's window black (kf4.rcss #0f1114 to #060708)
    float shade = (float)port_automap.full_opacity / 100.0f;
    dl->AddRectFilledMultiColor(g0, g1, col(15, 17, 20, shade), col(15, 17, 20, shade), col(6, 7, 8, shade), col(6, 7, 8, shade));

    // what has been drawn (all of it with the reveal cheat) and the player, with a little room
    float x0 = player.x, x1 = player.x, z0 = player.z, z1 = player.z;
    if (cache.x1 >= cache.x0) {
        x0 = std::fmin(x0, p->x0 + cache.x0 * PORT_AUTOMAP_CELL);
        x1 = std::fmax(x1, p->x0 + (cache.x1 + 1) * PORT_AUTOMAP_CELL);
        z0 = std::fmin(z0, p->z0 + cache.z0 * PORT_AUTOMAP_CELL);
        z1 = std::fmax(z1, p->z0 + (cache.z1 + 1) * PORT_AUTOMAP_CELL);
    }
    x0 -= 800.0f;
    z0 -= 800.0f;
    x1 += 800.0f;
    z1 += 800.0f;
    // the map's frame on the left, the legend's thinner one on the right; the title above them, the keys below
    float band = std::fmax(12.0f, gh * 0.034f), legend_band = band * 0.55f, margin = gh * 0.035f;
    float legend_w = gh * 0.30f;
    float top = g0.y + gh * 0.085f, bottom = g1.y - gh * 0.08f;
    ImVec2 l0(g1.x - margin - legend_w + legend_band, top + legend_band), l1(g1.x - margin - legend_band, bottom - legend_band);
    float area_x = g0.x + margin + band, area_y = top + band;
    float area_w = g1.x - margin - legend_w - margin * 0.7f - band - area_x, area_h = bottom - band - area_y;
    // fitted, but no closer than a few corridors across
    float fit = std::fmin(std::fmin(area_w / (x1 - x0), area_h / (z1 - z0)), gh / 2500.0f);
    if (shot_open && test_zoom > 1.0f) {
        zoom = test_zoom;
        centred = true;
        centre_x = test_zoom_at ? test_zoom_x : player.x;
        centre_z = test_zoom_at ? test_zoom_z : player.z;
    }
    if (!centred) {
        centre_x = (x0 + x1) * 0.5f;
        centre_z = (z0 + z1) * 0.5f;
    }
    // KF4_AUTOMAP_ZOOM=zoom,x,z: the test pictures of the full map that close, centred there
    static int test_zoom_read;
    static float test_zoom, test_zoom_x, test_zoom_z;
    if (!test_zoom_read) {
        test_zoom_read = 1;
        if (const char *t = std::getenv("KF4_AUTOMAP_ZOOM"))
            if (std::sscanf(t, "%f,%f,%f", &test_zoom, &test_zoom_x, &test_zoom_z) != 3)
                test_zoom = 0.0f;
    }
    if (shot_open && test_zoom > 0.0f) {
        zoom = test_zoom;
        centre_x = test_zoom_x;
        centre_z = test_zoom_z;
        centred = true;
    }
    View v;
    v.o = ImVec2(area_x + area_w * 0.5f, area_y + area_h * 0.5f);
    v.cx = centre_x;
    v.cz = centre_z;
    v.s = fit * zoom;

    ImGuiIO &io = ImGui::GetIO();
    ImVec2 mouse = io.MousePos;
    bool inside = mouse.x >= area_x && mouse.x < area_x + area_w && mouse.y >= area_y && mouse.y < area_y + area_h;
    // a click: the left button let go without dragging the map
    bool click = !shot_open && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && io.MouseDragMaxDistanceSqr[0] < 36.0f;
    if (!shot_open) {
        float wheel = io.MouseWheel;
        if (wheel != 0.0f && io.KeyShift) {
            // Shift with the wheel: the level above or below
            view_level += wheel > 0.0f ? 1 : -1;
            view_level_set = false;
            wheel = 0.0f;
        }
        if (wheel != 0.0f) {
            ImVec2 zp = inside ? mouse : v.o;
            float wx = v.world_x(zp.x), wz = v.world_z(zp.y);
            wheel = wheel < -4.0f ? -4.0f : wheel > 4.0f ? 4.0f : wheel;
            zoom = zoom * std::pow(1.25f, wheel);
            zoom = zoom < 1.0f ? 1.0f : zoom > 40.0f ? 40.0f : zoom;
            v.s = fit * zoom;
            centre_x = wx - (zp.x - v.o.x) / v.s;
            centre_z = wz - (zp.y - v.o.y) / (v.s * ZSIGN);
            centred = true;
        }
        if (inside && ImGui::IsMouseDown(ImGuiMouseButton_Left) && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
            centre_x -= io.MouseDelta.x / v.s;
            centre_z -= io.MouseDelta.y / (v.s * ZSIGN);
            centred = true;
        }
        if (inside && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            zoom = 1.0f;
            centred = false;
            centre_x = (x0 + x1) * 0.5f;
            centre_z = (z0 + z1) * 0.5f;
            v.s = fit;
        }
    }
    centre_x = centre_x < x0 ? x0 : centre_x > x1 ? x1 : centre_x;
    centre_z = centre_z < z0 ? z0 : centre_z > z1 ? z1 : centre_z;
    v.cx = centre_x;
    v.cz = centre_z;

    ImVec2 c0(area_x, area_y), c1(area_x + area_w, area_y + area_h);
    float ts = text_size_for(gh);
    dl->AddRectFilled(c0, c1, palette.sheet);
    dl->PushClipRect(c0, c1, true);
    draw_cells(dl, p, v, c0, c1, 1.0f, std::fmax(10.0f, std::fmin(20.0f, v.s * PORT_AUTOMAP_CELL * 0.8f)));
    draw_paper(dl, v, c0, c1, 1.0f);
    float r = std::fmax(7.0f, v.s * 110.0f);
    r = r > gh / 40.0f ? gh / 40.0f : r;
    r = r < 7.0f ? 7.0f : r;
    draw_markers(dl, p, v, c0, c1, true, r, ts);
    if (browsing < 0)
        draw_player(dl, v, player, std::fmax(9.0f, std::fmin(gh / 45.0f, v.s * 160.0f)));
    draw_face_shadow(dl, c0, c1, band * 0.9f);
    dl->PopClipRect();
    draw_frame(dl, c0, c1, band, true, true);
    dl->AddRectFilled(l0, l1, col(10, 12, 15, 0.6f));
    draw_frame(dl, l0, l1, legend_band, false, false);
    draw_legend(dl, p, l0, l1, ts);

    float title_s = ts * 1.5f;
    ImVec2 title_at(g0.x + margin, g0.y + gh * 0.022f);
    text(dl, title_at, title_s, BRASS_LIGHT, player.title);
    char sub[96];
    char level[64] = "";
    if (view_level != 0)
        std::snprintf(level, sizeof(level), "   %d level%s %s %s (Home: %s)", std::abs(view_level),
                      std::abs(view_level) == 1 ? "" : "s", view_level > 0 ? "above" : "below",
                      browsing >= 0 ? "the way in" : "yours", browsing >= 0 ? "your map" : "yours");
    std::snprintf(sub, sizeof(sub), "map %03d%s%s", player.map, browsing >= 0 ? " (browsing)" : "", level);
    ImVec2 ext = map_font()->CalcTextSizeA(title_s, FLT_MAX, 0.0f, player.title);
    ImVec2 sub_ext = map_font()->CalcTextSizeA(ts * 0.9f, FLT_MAX, 0.0f, sub);
    text(dl, ImVec2(title_at.x + ext.x + ts, title_at.y + (ext.y - sub_ext.y) * 0.8f), ts * 0.9f, WORDS_DIM, sub);
    draw_keys(dl, g0.x + margin, g1.x - margin, bottom + gh * 0.017f, ts * 0.82f);

    if (!test_hover_read) {
        test_hover_read = true;
        if (const char *t = std::getenv("KF4_AUTOMAP_HOVER"))
            test_hover = std::sscanf(t, "%f,%f", &test_hover_x, &test_hover_z) == 2;
    }
    if (test_hover) {
        mouse = v.at(test_hover_x, test_hover_z);
        inside = true;
    }
    float reach = std::fmax(12.0f, r * 1.4f);
    if (inside)
        draw_hover(dl, p, v, mouse, g0, g1, ts, reach);

    // the map browser: Back and Home, and a click on a way into another map shows it
    if (browsing >= 0) {
        Button buttons[2];
        int hit = browse_buttons(dl, g0, g1, ts * 0.85f, io.MousePos, click, buttons);
        if (hit == 0) {
            port_automap_browse_back();
            return;
        }
        if (hit == 1) {
            port_automap_browse_home();
            return;
        }
    }
    if (click && inside) {
        int bi = pick_marker(p, v, mouse, reach);
        if (bi >= 0)
            browse_way(shown_list[bi]);
    }
}

bool map_key(const SDL_Event *event) {
    for (int slot = 0; slot < BINDING_SLOTS; slot++) {
        int b = port_controls_binding(ACTION_MAP, slot);
        if (b == BINDING_NONE)
            continue;
        if (event->type == SDL_EVENT_KEY_DOWN && BINDING_KIND(b) == BINDING_KEY && BINDING_CODE(b) == (int)event->key.scancode)
            return true;
        if (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && BINDING_KIND(b) == BINDING_PAD && BINDING_CODE(b) == event->gbutton.button)
            return true;
        if (event->type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && BINDING_KIND(b) == BINDING_JOY && BINDING_CODE(b) == event->jbutton.button)
            return true;
    }
    return false;
}

} // namespace

// ---- For overlay.cpp ----------------------------------------------------------------------------------------
bool automap_view_visible() {
    if (!port_automap.enabled)
        return false;
    if (port_automap_full_open())
        return true;
    PortAutomapPlayer player;
    port_automap_player(&player);
    return port_automap.minimap && player.shown && port_automap_plan() != nullptr;
}

bool automap_view_minimap_place(int x, int y, int width, int height, float box[4], int *corner, float *opacity) {
    ImVec2 g0, g1, lo, hi;
    picture(x, y, width, height, g0, g1);
    minimap_square(g0, g1, lo, hi);
    box[0] = lo.x, box[1] = lo.y, box[2] = hi.x, box[3] = hi.y;
    *corner = port_automap.minimap_corner;
    *opacity = (float)port_automap.opacity / 100.0f;
    if (!port_automap.enabled || !port_automap.minimap || port_automap_full_open())
        return false;
    PortAutomapPlayer player;
    port_automap_player(&player);
    return player.shown && port_automap_plan() != nullptr;
}

bool automap_view_event(const SDL_Event *event) {
    if (!port_automap_full_open())
        return false;
    if (event->type == SDL_EVENT_KEY_DOWN) {
        SDL_Scancode key = event->key.scancode;
        if (key == SDL_SCANCODE_PAGEUP || key == SDL_SCANCODE_PAGEDOWN || key == SDL_SCANCODE_HOME) {
            // Home: the player's own map (the map browser) at his own level
            view_level = key == SDL_SCANCODE_HOME ? 0 : view_level + (key == SDL_SCANCODE_PAGEUP ? 1 : -1);
            view_level_set = false;
            if (key == SDL_SCANCODE_HOME)
                port_automap_browse_home();
            return true;
        }
        if (key == SDL_SCANCODE_BACKSPACE) { // the map browser: the map shown before
            if (port_automap_browsing() >= 0)
                port_automap_browse_back();
            return true;
        }
    }
    bool repeat = event->type == SDL_EVENT_KEY_DOWN && event->key.repeat;
    if (!repeat && (map_key(event) || (event->type == SDL_EVENT_KEY_DOWN && event->key.scancode == SDL_SCANCODE_ESCAPE) ||
                    (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event->gbutton.button == SDL_GAMEPAD_BUTTON_EAST))) {
        port_automap_set_full_open(0);
        return true;
    }
    return false;
}

void automap_view_open_for_shot(bool open) {
    shot_open = open;
    zoom = 1.0f;
    centred = false;
    port_automap_set_full_open(open ? 1 : 0);
    // overlay.cpp opens the map at each vblank until its picture is taken: a step for each picture
    static uint64_t last_open = 0;
    uint64_t now = port_vblank_count();
    if (open && port_automap_full_open() && (last_open == 0 || now > last_open + 1))
        test_browse_step();
    last_open = now;
}

void automap_view_draw(int x, int y, int width, int height) {
    bool full = port_automap_full_open();
    // (the game gets no input while the full map is open, and the mouse is let go: port_overlay_holds_input decides
    // that at each vblank, since this runs only while the overlay draws something)
    if (full != full_was_open) {
        if (full) {
            zoom = 1.0f;
            centred = false;
            view_level = 0;
            view_level_set = false;
        }
        full_was_open = full;
    }
    if (!port_automap.enabled)
        return;
    PortAutomapPlayer player;
    port_automap_player(&player);
    ImVec2 g0, g1;
    picture(x, y, width, height, g0, g1);
    if (full)
        draw_full(player, g0, g1);
    else if (!port_player_ui_open() && port_automap.minimap && player.shown)
        draw_minimap(player, g0, g1);
}
