// The HUD layout editor's logic (hud_edit_model.hpp)
#include "hud_edit_model.hpp"

#include <algorithm>
#include <cmath>

namespace ui {

namespace {

constexpr int PIECES = PORT_HUD_PIECE_COUNT;
constexpr size_t MOST_UNDO = 200;

bool inside(const HudBox &box, float x, float y) {
    return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

// (as port_hud_place_box keeps a box inside the area: centred when it is the bigger)
float kept(float at, float size, float room) {
    return size >= room ? (room - size) * 0.5f : std::clamp(at, 0.0f, room - size);
}

} // namespace

HudEditModel::HudEditModel(HudLayoutAccess &layout) : layout_(layout) {
}

void HudEditModel::begin(float area_width) {
    area_width_ = area_width > 0.0f ? area_width : PORT_HUD_WIDTH_43;
    start_ = take();
    undo_.clear();
    last_change_ = Change::none;
    last_piece_ = -1;
    held_ = moved_ = false;
    guide_x_ = guide_y_ = -1.0f;
    chosen_ = -1;
    choose_next(1);
}

void HudEditModel::set_area_width(float width) {
    if (width > 0.0f) {
        area_width_ = width;
    }
}

float HudEditModel::area_width() const {
    return area_width_;
}

// ---- The pieces -------------------------------------------------------------------------------------------------------
bool HudEditModel::shown(int piece) const {
    HudBox box;
    return piece >= 0 && piece < PIECES && layout_.drawn(piece, box);
}

HudBox HudEditModel::box(int piece) const {
    if (held_ && moved_ && piece == chosen_) {
        return drag_box_;
    }
    HudBox box;
    layout_.drawn(piece, box);
    return box;
}

int HudEditModel::chosen() const {
    return chosen_;
}

void HudEditModel::choose(int piece) {
    release();
    chosen_ = shown(piece) ? piece : -1;
}

void HudEditModel::choose_next(int step) {
    release();
    int from = chosen_ >= 0 ? chosen_ : step > 0 ? -1 : PIECES;
    for (int k = 1; k <= PIECES; k++) {
        int piece = ((from + step * k) % PIECES + PIECES) % PIECES;
        if (shown(piece)) {
            chosen_ = piece;
            return;
        }
    }
    chosen_ = -1;
}

int HudEditModel::piece_at(float x, float y) const {
    if (shown(chosen_) && inside(box(chosen_), x, y)) {
        return chosen_;
    }
    int best = -1;
    float best_area = 0.0f;
    for (int piece = 0; piece < PIECES; piece++) {
        HudBox b;
        if (!layout_.drawn(piece, b) || !inside(b, x, y)) {
            continue;
        }
        if (best < 0 || b.w * b.h < best_area) {
            best = piece;
            best_area = b.w * b.h;
        }
    }
    return best;
}

// ---- The pointer ------------------------------------------------------------------------------------------------------
void HudEditModel::press(float x, float y) {
    release();
    chosen_ = piece_at(x, y);
    if (chosen_ < 0) {
        return;
    }
    HudBox b = box(chosen_);
    held_ = true;
    grab_x_ = x - b.x;
    grab_y_ = y - b.y;
    drag_box_ = b;
}

// The box's start along one side (across or down) for a drag to `at`: kept in the room; unless free, moved to the
// nearest line within SNAP: its start to the edge or the margin, its end to the margin or the far edge, its middle to
// the room's middle, and with the grid its start or end to a grid line. guide: the line it went to, or -1.
float HudEditModel::snap(float at, float size, float room, bool free, float &guide) const {
    guide = -1.0f;
    at = kept(at, size, room);
    if (free || size >= room) {
        return at;
    }
    float best = at, best_distance = SNAP * 2.0f;
    auto consider = [&](float start, float line) {
        float distance = std::fabs(start - at);
        if (distance <= SNAP && distance < best_distance && start >= 0.0f && start <= room - size) {
            best = start;
            best_distance = distance;
            guide = line;
        }
    };
    consider(0.0f, 0.0f);
    consider(PORT_HUD_MARGIN, PORT_HUD_MARGIN);
    consider(room - size - PORT_HUD_MARGIN, room - PORT_HUD_MARGIN);
    consider(room - size, room);
    consider((room - size) * 0.5f, room * 0.5f);
    if (grid_) {
        float start_line = std::round(at / GRID) * GRID, end_line = std::round((at + size) / GRID) * GRID;
        consider(start_line, start_line);
        consider(end_line - size, end_line);
    }
    return best;
}

void HudEditModel::drag(float x, float y, bool free) {
    if (!held_) {
        return;
    }
    HudBox b = drag_box_;
    float gx, gy;
    b.x = snap(x - grab_x_, b.w, area_width_, free, gx);
    b.y = snap(y - grab_y_, b.h, PORT_HUD_HEIGHT, free, gy);
    if (!moved_) {
        if (b.x == drag_box_.x && b.y == drag_box_.y) {
            return; // (a press that does not move it changes nothing)
        }
        remember(Change::drag, chosen_);
        moved_ = true;
    }
    guide_x_ = gx;
    guide_y_ = gy;
    drag_box_ = b;
    layout_.set_place(chosen_, place_of(chosen_, b));
}

void HudEditModel::release() {
    held_ = moved_ = false;
    guide_x_ = guide_y_ = -1.0f;
}

bool HudEditModel::dragging() const {
    return held_;
}

float HudEditModel::guide_x() const {
    return guide_x_;
}

float HudEditModel::guide_y() const {
    return guide_y_;
}

// ---- Keys and buttons -------------------------------------------------------------------------------------------------
PortHudPlace HudEditModel::place_of(int piece, const HudBox &box) const {
    PortHudPlace now = layout_.place(piece), place{};
    place.scale = now.moved ? now.scale : 1.0f;
    port_hud_drop_box(&place, area_width_, box.x, box.y, box.w, box.h);
    return place;
}

void HudEditModel::nudge(float dx, float dy) {
    HudBox b;
    if (held_ || chosen_ < 0 || !layout_.drawn(chosen_, b)) {
        return;
    }
    // from its place, not from where it was drawn last (a game frame behind a fast key's repeats)
    PortHudPlace place = layout_.place(chosen_);
    if (!place.moved) {
        place = place_of(chosen_, b);
    }
    place.x += dx;
    place.y += dy;
    // kept inside the area: the place of where the area keeps the box
    float x0, y0;
    port_hud_place_box(&place, area_width_, b.w, b.h, &x0, &y0);
    remember(Change::nudge, chosen_);
    layout_.set_place(chosen_, place_of(chosen_, HudBox{x0, y0, b.w, b.h}));
}

bool HudEditModel::size_range(int piece, HudSizeRange &range) const {
    if (piece < 0 || piece >= PIECES) {
        return false;
    }
    if (port_hud_piece_scaled(piece)) {
        range = LAYOUT_SIZES;
        return true;
    }
    return layout_.own_size(piece, range);
}

bool HudEditModel::sizable(int piece) const {
    HudSizeRange range;
    return size_range(piece, range);
}

float HudEditModel::size(int piece) const {
    HudSizeRange range;
    if (!size_range(piece, range)) {
        return 100.0f;
    }
    if (port_hud_piece_scaled(piece)) {
        PortHudPlace place = layout_.place(piece);
        return (place.moved ? place.scale : 1.0f) * 100.0f;
    }
    return layout_.get_own_size(piece);
}

void HudEditModel::resize(int steps) {
    HudSizeRange range;
    HudBox b;
    if (held_ || chosen_ < 0 || steps == 0 || !size_range(chosen_, range) || !layout_.drawn(chosen_, b)) {
        return;
    }
    float now = size(chosen_);
    float to = std::clamp(std::round(now / range.step + (float)steps) * range.step, range.min, range.max);
    if (std::fabs(to - now) < 0.001f) {
        return;
    }
    remember(Change::resize, chosen_);
    if (!port_hud_piece_scaled(chosen_)) {
        layout_.set_own_size(chosen_, to);
        return;
    }
    // the layout's size: about the anchor nearest the piece (it grows away from the corner it is in)
    PortHudPlace place = layout_.place(chosen_);
    if (!place.moved) {
        place = place_of(chosen_, b);
    }
    place.scale = to / 100.0f;
    layout_.set_place(chosen_, place);
}

void HudEditModel::reset_chosen() {
    if (held_ || chosen_ < 0 || !layout_.place(chosen_).moved) {
        return;
    }
    remember(Change::reset, chosen_);
    layout_.reset(chosen_);
}

void HudEditModel::reset_all() {
    bool any = false;
    for (int piece = 0; piece < PIECES; piece++) {
        any = any || layout_.place(piece).moved;
    }
    if (held_ || !any) {
        return;
    }
    remember(Change::reset_all, -1);
    for (int piece = 0; piece < PIECES; piece++) {
        layout_.reset(piece);
    }
}

bool HudEditModel::can_undo() const {
    return !undo_.empty();
}

void HudEditModel::undo() {
    if (held_ || undo_.empty()) {
        return;
    }
    restore(undo_.back());
    undo_.pop_back();
    last_change_ = Change::none;
}

void HudEditModel::cancel() {
    release();
    restore(start_);
    undo_.clear();
    last_change_ = Change::none;
}

bool HudEditModel::grid() const {
    return grid_;
}

void HudEditModel::set_grid(bool on) {
    grid_ = on;
}

// ---- Undo and Cancel --------------------------------------------------------------------------------------------------
HudEditModel::Snapshot HudEditModel::take() const {
    Snapshot snapshot;
    for (int piece = 0; piece < PIECES; piece++) {
        HudSizeRange range;
        snapshot.places[piece] = layout_.place(piece);
        snapshot.sizes[piece] = layout_.own_size(piece, range) ? layout_.get_own_size(piece) : 0.0f;
    }
    return snapshot;
}

void HudEditModel::restore(const Snapshot &snapshot) {
    for (int piece = 0; piece < PIECES; piece++) {
        HudSizeRange range;
        if (snapshot.places[piece].moved) {
            layout_.set_place(piece, snapshot.places[piece]);
        } else if (layout_.place(piece).moved) {
            layout_.reset(piece);
        }
        if (layout_.own_size(piece, range) && layout_.get_own_size(piece) != snapshot.sizes[piece]) {
            layout_.set_own_size(piece, snapshot.sizes[piece]);
        }
    }
}

void HudEditModel::remember(Change change, int piece) {
    bool run = (change == Change::nudge || change == Change::resize) && change == last_change_ &&
               piece == last_piece_ && !undo_.empty();
    if (!run) {
        undo_.push_back(take());
        if (undo_.size() > MOST_UNDO) {
            undo_.erase(undo_.begin());
        }
    }
    last_change_ = change;
    last_piece_ = piece;
}

} // namespace ui
