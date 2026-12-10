// The HUD layout editor (hud_editor.hpp): the request to the game, the input, and the document's parts (the HUD area,
// the grid and the snapping guides, a box for each piece, the panel) written from HudEditModel each picture
#include "hud_editor.hpp"

#include <SDL3/SDL.h>

#include <RmlUi/Core.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "hud_edit_model.hpp"
#include "key_glyphs.hpp"
#include "pad_glyphs.hpp"
#include "rows_rml.hpp"

extern "C" {
#include "port/automap.h"
#include "port/hands.h"
#include "port/hud_layout.h"
#include "port/menu_sounds.h"
#include "port/platform.h"
#include "port/player_ui.h"
#include "port/present_vk.h"
#include "port/settings.h"
}

namespace ui {

namespace {

constexpr uint64_t SHOWN_VBLANKS = 30; // a piece drawn within this many vblanks shows (the game draws every other one)
constexpr uint64_t ASK_MS = 1000;      // the game grants the request within a frame in play: past this, not in play
constexpr float NUDGE_FAST = 10.0f;    // HUD pixels for Shift + an arrow
constexpr uint64_t PAD_DELAY_MS = 300; // a held d-pad nudges again after this
constexpr uint64_t PAD_REPEAT_MS = 40; // and every this
constexpr float STICK_SPEED = 320.0f;  // HUD pixels a second with the left stick all the way
constexpr float STICK_DEAD = 0.25f;

const char *const anchor_names[PORT_HUD_ANCHOR_COUNT] = {
    "top left", "top", "top right", "left", "middle", "right", "bottom left", "bottom", "bottom right",
};

// The game's layout (port/include/port/hud_layout.h) and the sizes kept in the pieces' own settings
class GameLayout final : public HudLayoutAccess {
public:
    PortHudPlace place(int piece) const override {
        return port_hud_place(piece);
    }
    void set_place(int piece, const PortHudPlace &place) override {
        port_hud_set_place(piece, place);
    }
    void reset(int piece) override {
        port_hud_reset(piece);
    }
    bool drawn(int piece, HudBox &box) const override {
        float b[4];
        uint64_t at = port_hud_drawn_box(piece, b), now = port_vblank_count();
        if (at == 0 || now > at + SHOWN_VBLANKS || !(b[2] > 0.0f) || !(b[3] > 0.0f)) {
            return false;
        }
        box = HudBox{b[0], b[1], b[2], b[3]};
        return true;
    }
    bool own_size(int piece, HudSizeRange &range) const override {
        if (piece == PORT_HUD_MINIMAP) {
            range = {10.0f, 45.0f, 1.0f}; // (as the menu's Minimap Size: percent of the picture's height)
            return true;
        }
        if (piece == PORT_HUD_QUICK_SLOTS) {
            range = {PORT_HANDS_SCALE_MIN * 100.0f, PORT_HANDS_SCALE_MAX * 100.0f, 5.0f}; // (the menu's HUD Size)
            return true;
        }
        return false;
    }
    float get_own_size(int piece) const override {
        return piece == PORT_HUD_MINIMAP ? float(port_automap.minimap_size) : std::round(port_hands.scale * 100.0f);
    }
    void set_own_size(int piece, float percent) override {
        if (piece == PORT_HUD_MINIMAP) {
            port_automap.minimap_size = int(std::lround(percent));
            port_automap_settings_changed();
        } else if (piece == PORT_HUD_QUICK_SLOTS) {
            port_hands_set_scale(percent / 100.0f);
        }
    }
};

enum class Phase { idle, asking, open };

} // namespace

struct HudEditor::State {
    Rml::Context *context = nullptr;
    Rml::ElementDocument *document = nullptr;
    GameLayout layout;
    HudEditModel model{layout};
    Phase phase = Phase::idle;
    uint64_t asked_ms = 0;
    // the HUD area in the window's pixels (each picture), for the pointer
    PortHudToWindow to = {0.0f, 0.0f, 1.0f, 1.0f};
    int width = 0, height = 0;
    float mouse_x = -1.0f, mouse_y = -1.0f; // the pointer, in the window's pixels
    int hover = -1;                         // the piece under it
    // the panel, dragged by anything in it but its buttons: its top left (pixels; -1: its own place), the grab
    bool panel_held = false;
    float panel_x = -1.0f, panel_y = -1.0f, grab_x = 0.0f, grab_y = 0.0f;
    // the input in use, for the prompts; the controller's held direction and its stick
    bool pad = false;
    PadFamily family = PadFamily::xbox;
    int pad_held = -1; // an SDL d-pad button, or -1
    uint64_t pad_next_ms = 0;
    uint64_t stick_ms = 0;
    float stick_x = 0.0f, stick_y = 0.0f; // the stick's moves not yet a whole HUD pixel
    // what each part was last given
    std::string area_rml, boxes_rml, piece_rml, size_rml, buttons_rml, keys_rml, panel_style;
};

namespace {

using State = HudEditor::State;

std::string escaped(std::string_view text) {
    std::string out;
    rml_escaped(out, text);
    return out;
}

void set_part(State &s, const char *id, std::string &last, std::string now) {
    if (now == last) {
        return;
    }
    if (Rml::Element *part = s.document->GetElementById(id)) {
        part->SetInnerRML(now);
    }
    last = std::move(now);
}

float hud_x(const State &s, float x) {
    return (x - s.to.x0) / s.to.ux;
}

float hud_y(const State &s, float y) {
    return (y - s.to.y0) / s.to.uy;
}

// The first controller open, or nullptr
SDL_Gamepad *first_pad() {
    SDL_Gamepad *pad = nullptr;
    int count = 0;
    SDL_JoystickID *pads = SDL_GetGamepads(&count);
    for (int i = 0; pads != nullptr && i < count && pad == nullptr; i++) {
        pad = SDL_GetGamepadFromID(pads[i]);
    }
    SDL_free(pads);
    return pad;
}

// The attribute data-action of the element or its nearest parent that has one
bool action_at(Rml::Element *element, std::string &action) {
    for (; element != nullptr; element = element->GetParentNode()) {
        if (Rml::Variant *value = element->GetAttribute("data-action")) {
            action = value->Get<Rml::String>();
            return true;
        }
    }
    return false;
}

Rml::Element *panel_of(Rml::Element *element) {
    for (; element != nullptr; element = element->GetParentNode()) {
        if (element->GetId() == "panel") {
            return element;
        }
    }
    return nullptr;
}

// ---- Opening and closing ------------------------------------------------------------------------------------------------
void open_now(State &s) {
    s.phase = Phase::open;
    s.model.begin(port_hud_extent().width);
    s.panel_x = s.panel_y = -1.0f;
    s.panel_held = false;
    s.pad_held = -1;
    s.stick_x = s.stick_y = 0.0f;
    s.stick_ms = SDL_GetTicks();
    s.document->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
    s.document->PullToFront();
    port_menu_sound(PORT_MENU_SOUND_CONFIRM);
    std::fprintf(stderr, "[ui] the HUD layout editor opens\n");
}

void not_now(State &s, const char *why) {
    s.phase = Phase::idle;
    std::string text = "The HUD layout can be edited only in play";
    text += why != nullptr ? std::string(": ") + why + "." : " (not in the game's menus, messages or events).";
    port_player_ui_notice(text.c_str(), 5000);
    port_menu_sound(PORT_MENU_SOUND_REFUSED);
    std::fprintf(stderr, "[ui] the HUD layout editor did not open: %s\n", why != nullptr ? why : "not in play");
}

// Done (keep) or Cancel: the game goes on
void finish(State &s, bool keep) {
    if (s.phase != Phase::open) {
        return;
    }
    if (!keep) {
        s.model.cancel();
    }
    s.model.release();
    port_settings_changed();
    port_settings_save();
    port_hud_edit_end();
    s.phase = Phase::idle;
    s.panel_held = false;
    s.pad_held = -1;
    s.document->Hide();
    port_menu_sound(keep ? PORT_MENU_SOUND_CONFIRM : PORT_MENU_SOUND_BACK);
    std::fprintf(stderr, "[ui] the HUD layout editor closes (%s)\n", keep ? "done" : "cancelled");
}

// ---- Input --------------------------------------------------------------------------------------------------------------
void act(State &s, const std::string &action) {
    HudEditModel &m = s.model;
    if (action == "done") {
        finish(s, true);
    } else if (action == "cancel") {
        finish(s, false);
    } else if (action == "grid") {
        m.set_grid(!m.grid());
    } else if (action == "reset") {
        m.reset_chosen();
    } else if (action == "reset-all") {
        m.reset_all();
    } else if (action == "undo") {
        m.undo();
    } else if (action == "smaller") {
        m.resize(-1);
    } else if (action == "larger") {
        m.resize(1);
    } else if (action == "previous") {
        m.choose_next(-1);
    } else if (action == "next") {
        m.choose_next(1);
    }
}

bool key_down(State &s, const SDL_KeyboardEvent &key) {
    HudEditModel &m = s.model;
    bool shift = (key.mod & SDL_KMOD_SHIFT) != 0, command = (key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
    float step = shift ? NUDGE_FAST : 1.0f;
    if (key.scancode == SDL_SCANCODE_F11) {
        return false; // (full screen: port/overlay/overlay.cpp's key, the editor open or not)
    }
    s.pad = false;
    switch (key.scancode) {
    case SDL_SCANCODE_F1:
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:
        if (!key.repeat) {
            finish(s, true);
        }
        break;
    case SDL_SCANCODE_ESCAPE:
        if (!key.repeat) {
            finish(s, false);
        }
        break;
    case SDL_SCANCODE_LEFT:
    case SDL_SCANCODE_A:
        m.nudge(-step, 0.0f);
        break;
    case SDL_SCANCODE_RIGHT:
    case SDL_SCANCODE_D:
        m.nudge(step, 0.0f);
        break;
    case SDL_SCANCODE_UP:
    case SDL_SCANCODE_W:
        m.nudge(0.0f, -step);
        break;
    case SDL_SCANCODE_DOWN:
    case SDL_SCANCODE_S:
        m.nudge(0.0f, step);
        break;
    case SDL_SCANCODE_TAB:
        m.choose_next(shift ? -1 : 1);
        break;
    case SDL_SCANCODE_MINUS:
    case SDL_SCANCODE_KP_MINUS:
    case SDL_SCANCODE_LEFTBRACKET:
        m.resize(-1);
        break;
    case SDL_SCANCODE_EQUALS:
    case SDL_SCANCODE_KP_PLUS:
    case SDL_SCANCODE_RIGHTBRACKET:
        m.resize(1);
        break;
    case SDL_SCANCODE_R:
    case SDL_SCANCODE_DELETE:
        if (!key.repeat) {
            m.reset_chosen();
        }
        break;
    case SDL_SCANCODE_G:
        if (!key.repeat) {
            m.set_grid(!m.grid());
        }
        break;
    case SDL_SCANCODE_Z:
    case SDL_SCANCODE_BACKSPACE:
        if (!key.repeat || command) {
            m.undo();
        }
        break;
    default:
        break; // (every other key too is the editor's while it is open: the game is held)
    }
    return true;
}

void pointer_down(State &s, float x, float y) {
    s.context->ProcessMouseMove(int(x), int(y), 0);
    Rml::Element *over = s.context->GetHoverElement();
    std::string action;
    if (action_at(over, action)) {
        act(s, action);
    } else if (Rml::Element *panel = panel_of(over)) {
        Rml::Vector2f at = panel->GetAbsoluteOffset(Rml::BoxArea::Border);
        s.panel_held = true;
        s.grab_x = x - at.x;
        s.grab_y = y - at.y;
    } else {
        s.model.press(hud_x(s, x), hud_y(s, y));
    }
}

void pointer_move(State &s, float x, float y) {
    s.mouse_x = x;
    s.mouse_y = y;
    if (s.panel_held) {
        s.panel_x = x - s.grab_x;
        s.panel_y = y - s.grab_y;
    } else if (s.model.dragging()) {
        s.model.drag(hud_x(s, x), hud_y(s, y), (SDL_GetModState() & SDL_KMOD_SHIFT) != 0);
    }
    s.context->ProcessMouseMove(int(x), int(y), 0);
}

void nudge_toward(State &s, int dpad) {
    switch (dpad) {
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: s.model.nudge(-1.0f, 0.0f); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: s.model.nudge(1.0f, 0.0f); break;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: s.model.nudge(0.0f, -1.0f); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: s.model.nudge(0.0f, 1.0f); break;
    default: break;
    }
}

void pad_down(State &s, const SDL_GamepadButtonEvent &button) {
    HudEditModel &m = s.model;
    s.pad = true;
    s.family = pad_family(SDL_GetGamepadTypeForID(button.which));
    switch (button.button) {
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        nudge_toward(s, button.button);
        s.pad_held = button.button;
        s.pad_next_ms = SDL_GetTicks() + PAD_DELAY_MS;
        break;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: m.choose_next(-1); break;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: m.choose_next(1); break;
    case SDL_GAMEPAD_BUTTON_WEST: m.resize(-1); break;
    case SDL_GAMEPAD_BUTTON_NORTH: m.resize(1); break;
    case SDL_GAMEPAD_BUTTON_BACK: m.reset_chosen(); break;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: m.set_grid(!m.grid()); break;
    case SDL_GAMEPAD_BUTTON_EAST: finish(s, false); break;
    case SDL_GAMEPAD_BUTTON_SOUTH:
    case SDL_GAMEPAD_BUTTON_START: finish(s, true); break;
    default: break;
    }
}

// Each picture: a held d-pad direction nudges again; the left stick moves the chosen piece at its speed
void pad_moves(State &s) {
    uint64_t now = SDL_GetTicks();
    if (s.pad_held >= 0 && now >= s.pad_next_ms) {
        s.pad_next_ms = now + PAD_REPEAT_MS;
        nudge_toward(s, s.pad_held);
    }
    float seconds = std::min(float(now - s.stick_ms) / 1000.0f, 0.1f);
    s.stick_ms = now;
    SDL_Gamepad *pad = first_pad();
    if (pad == nullptr) {
        return;
    }
    auto axis = [pad](SDL_GamepadAxis which) {
        float value = float(SDL_GetGamepadAxis(pad, which)) / 32767.0f;
        float size = std::fabs(value);
        return size < STICK_DEAD ? 0.0f : std::copysign((size - STICK_DEAD) / (1.0f - STICK_DEAD), value);
    };
    float x = axis(SDL_GAMEPAD_AXIS_LEFTX), y = axis(SDL_GAMEPAD_AXIS_LEFTY);
    if (x == 0.0f && y == 0.0f) {
        s.stick_x = s.stick_y = 0.0f;
        return;
    }
    s.pad = true;
    s.stick_x += x * std::fabs(x) * STICK_SPEED * seconds; // (slow near the middle, for fine placing)
    s.stick_y += y * std::fabs(y) * STICK_SPEED * seconds;
    float dx = std::trunc(s.stick_x), dy = std::trunc(s.stick_y);
    if (dx != 0.0f || dy != 0.0f) {
        s.stick_x -= dx;
        s.stick_y -= dy;
        s.model.nudge(dx, dy);
    }
}

// ---- The document -------------------------------------------------------------------------------------------------------
void line(std::string &out, const char *kind, float x, float y, float w, float h) {
    char text[160];
    std::snprintf(text, sizeof(text), "<div class=\"%s\" style=\"left: %.0fpx; top: %.0fpx; width: %.0fpx; height: %.0fpx;\"/>",
                  kind, std::floor(x), std::floor(y), std::max(1.0f, std::round(w)), std::max(1.0f, std::round(h)));
    out += text;
}

// The HUD area's edge, the grid (and the middle lines) when it is on, the lines the held piece snapped to
std::string area_rml(const State &s, float area_width) {
    const PortHudToWindow &to = s.to;
    const HudEditModel &m = s.model;
    float w = area_width * to.ux, h = PORT_HUD_HEIGHT * to.uy;
    std::string out;
    line(out, "area", to.x0, to.y0, w, h);
    if (m.grid()) {
        for (float gx = HudEditModel::GRID; gx < area_width - 1.0f; gx += HudEditModel::GRID) {
            line(out, "grid", to.x0 + gx * to.ux, to.y0, 1.0f, h);
        }
        for (float gy = HudEditModel::GRID; gy < PORT_HUD_HEIGHT - 1.0f; gy += HudEditModel::GRID) {
            line(out, "grid", to.x0, to.y0 + gy * to.uy, w, 1.0f);
        }
        line(out, "middle", to.x0 + area_width * 0.5f * to.ux, to.y0, 1.0f, h);
        line(out, "middle", to.x0, to.y0 + PORT_HUD_HEIGHT * 0.5f * to.uy, w, 1.0f);
    }
    if (m.guide_x() >= 0.0f) {
        line(out, "guide", to.x0 + m.guide_x() * to.ux - 1.0f, to.y0, 2.0f, h);
    }
    if (m.guide_y() >= 0.0f) {
        line(out, "guide", to.x0, to.y0 + m.guide_y() * to.uy - 1.0f, w, 2.0f);
    }
    return out;
}

// A box for each piece shown, with its name; the chosen one last (over the others)
std::string boxes_rml(const State &s) {
    const PortHudToWindow &to = s.to;
    int chosen = s.model.chosen();
    std::string out, last;
    for (int piece = 0; piece < PORT_HUD_PIECE_COUNT; piece++) {
        if (!s.model.shown(piece)) {
            continue;
        }
        HudBox b = s.model.box(piece);
        char head[224];
        std::snprintf(head, sizeof(head),
                      "<div class=\"box%s%s\" style=\"left: %.0fpx; top: %.0fpx; width: %.0fpx; height: %.0fpx;\"><name><t>",
                      piece == chosen ? " chosen" : "", piece == s.hover && piece != chosen ? " hover" : "",
                      std::floor(to.x0 + b.x * to.ux), std::floor(to.y0 + b.y * to.uy), std::round(b.w * to.ux),
                      std::round(b.h * to.uy));
        (piece == chosen ? last : out) += head + escaped(port_hud_piece_name(piece)) + "</t></name></div>";
    }
    return out + last;
}

std::string act_rml(const char *action, const char *label, const char *classes = "") {
    std::string out = "<act data-action=\"";
    out += action;
    out += "\"";
    if (*classes != '\0') {
        out += " class=\"";
        out += classes;
        out += "\"";
    }
    return out + ">" + label + "</act>";
}

std::string piece_rml(const State &s) {
    int chosen = s.model.chosen();
    std::string out = act_rml("previous", "&lt;", "arrow");
    if (chosen < 0) {
        out += "<pick class=\"none\">Click a piece to choose it</pick>";
    } else {
        PortHudPlace place = port_hud_place(chosen);
        out += "<pick>" + escaped(port_hud_piece_name(chosen)) + "<where>";
        out += place.moved ? std::string("Kept to the ") + anchor_names[place.anchor] : std::string("In its own place");
        out += "</where></pick>";
    }
    return out + act_rml("next", "&gt;", "arrow");
}

std::string size_rml(const State &s) {
    int chosen = s.model.chosen();
    if (chosen < 0 || !s.model.sizable(chosen)) {
        return "<cap>Size</cap><value class=\"off\">-</value>";
    }
    char value[64];
    std::snprintf(value, sizeof(value), "<value>%.0f%%%s</value>", double(s.model.size(chosen)),
                  chosen == PORT_HUD_MINIMAP ? " of the picture" : "");
    return "<cap>Size</cap>" + act_rml("smaller", "-", "step") + value + act_rml("larger", "+", "step");
}

std::string buttons_rml(const State &s) {
    const HudEditModel &m = s.model;
    int chosen = m.chosen();
    bool chosen_moved = chosen >= 0 && port_hud_place(chosen).moved;
    std::string out = "<row>";
    out += act_rml("grid", "Grid", m.grid() ? "lit" : "");
    out += act_rml("reset", "Reset Piece", chosen_moved ? "" : "off");
    out += act_rml("reset-all", "Reset All", port_hud_any_moved() ? "" : "off");
    out += act_rml("undo", "Undo", m.can_undo() ? "" : "off");
    out += "</row><row>";
    out += act_rml("cancel", "Cancel");
    out += act_rml("done", "Done", "main");
    return out + "</row>";
}

void prompt(std::string &out, const std::string &keys, const char *what) {
    out += "<prompt>" + keys + what + "</prompt>";
}

std::string keys_rml(const State &s) {
    std::string out;
    if (s.pad) {
        auto button = [&s](PadButton b) { return pad_glyph_rml(s.family, b); };
        prompt(out, button(PadButton::left_shoulder) + button(PadButton::right_shoulder), "Piece");
        prompt(out, button(PadButton::left_stick), "Move");
        prompt(out, button(PadButton::dpad_vertical) + button(PadButton::dpad_horizontal), "Nudge");
        prompt(out, button(PadButton::west) + button(PadButton::north), "Size");
        prompt(out, button(PadButton::back), "Reset");
        prompt(out, button(PadButton::right_stick), "Grid");
        prompt(out, button(PadButton::east), "Cancel");
        prompt(out, button(PadButton::south), "Done");
        return out;
    }
    prompt(out, key_glyph_rml("Mouse left"), "Drag");
    prompt(out, key_glyph_rml("Left Shift"), "Free");
    prompt(out, key_glyph_rml("Left") + key_glyph_rml("Up") + key_glyph_rml("Right") + key_glyph_rml("Down"), "Nudge");
    prompt(out, key_glyph_rml("Tab"), "Piece");
    prompt(out, key_glyph_rml("-") + key_glyph_rml("="), "Size");
    prompt(out, key_glyph_rml("Z"), "Undo");
    prompt(out, key_glyph_rml("Escape"), "Cancel");
    prompt(out, key_glyph_rml("Return"), "Done");
    return out;
}

// The panel where it was dragged, kept inside the window; else its own place (the style sheet's)
void place_panel(State &s) {
    Rml::Element *panel = s.document->GetElementById("panel");
    if (panel == nullptr) {
        return;
    }
    std::string style;
    if (s.panel_x >= 0.0f || s.panel_y >= 0.0f) {
        Rml::Vector2f size = panel->GetBox().GetSize(Rml::BoxArea::Border);
        s.panel_x = std::clamp(s.panel_x, 0.0f, std::max(0.0f, float(s.width) - size.x));
        s.panel_y = std::clamp(s.panel_y, 0.0f, std::max(0.0f, float(s.height) - size.y));
        char text[96];
        std::snprintf(text, sizeof(text), "%.0f %.0f", double(s.panel_x), double(s.panel_y));
        style = text;
    }
    if (style == s.panel_style) {
        return;
    }
    s.panel_style = style;
    if (style.empty()) {
        panel->RemoveProperty("left");
        panel->RemoveProperty("top");
        panel->RemoveProperty("margin-left");
        panel->RemoveProperty("margin-top");
        return;
    }
    panel->SetProperty("left", std::to_string(int(s.panel_x)) + "px");
    panel->SetProperty("top", std::to_string(int(s.panel_y)) + "px");
    panel->SetProperty("margin-left", "0px");
    panel->SetProperty("margin-top", "0px");
}

} // namespace

// ---- HudEditor ----------------------------------------------------------------------------------------------------------
HudEditor::HudEditor() : state_(std::make_unique<State>()) {
}

HudEditor::~HudEditor() = default;

bool HudEditor::load(Rml::Context &context) {
    state_->context = &context;
    state_->document = context.LoadDocument("hud_editor.rml");
    if (state_->document == nullptr) {
        std::fprintf(stderr, "[ui] the HUD layout editor's document did not load: no HUD layout editor\n");
        return false;
    }
    return true;
}

void HudEditor::start() {
    State &s = *state_;
    if (s.document == nullptr || s.phase != Phase::idle) {
        return;
    }
    port_hud_edit_request();
    s.phase = Phase::asking;
    s.asked_ms = SDL_GetTicks();
    SDL_Gamepad *pad = first_pad();
    s.pad = false;
    if (pad != nullptr) {
        s.family = pad_family(SDL_GetGamepadType(pad));
    }
}

void HudEditor::stop() {
    State &s = *state_;
    if (s.phase == Phase::open) {
        finish(s, false);
    } else if (s.phase == Phase::asking) {
        port_hud_edit_end();
        s.phase = Phase::idle;
    }
}

bool HudEditor::busy() const {
    return state_->phase != Phase::idle;
}

bool HudEditor::open() const {
    return state_->phase == Phase::open;
}

bool HudEditor::event(const SDL_Event &event, float pixels_per_unit) {
    State &s = *state_;
    if (s.phase == Phase::idle) {
        return false;
    }
    bool input = false;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_TEXT_EDITING:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        input = true;
        break;
    default:
        return false;
    }
    if ((event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) && event.key.scancode == SDL_SCANCODE_F11) {
        return false; // (full screen, the editor open or not)
    }
    if (s.phase == Phase::asking) {
        return input; // (the game has none of it until the editor opens or gives up)
    }
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        return key_down(s, event.key);
    case SDL_EVENT_MOUSE_MOTION:
        s.pad = false;
        pointer_move(s, event.motion.x * pixels_per_unit, event.motion.y * pixels_per_unit);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        s.pad = false;
        if (event.button.button == SDL_BUTTON_LEFT) {
            pointer_down(s, event.button.x * pixels_per_unit, event.button.y * pixels_per_unit);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.button == SDL_BUTTON_LEFT) {
            s.model.release();
            s.panel_held = false;
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        // the wheel over a piece: its size
        int piece = s.model.piece_at(hud_x(s, s.mouse_x), hud_y(s, s.mouse_y));
        if (piece >= 0 && event.wheel.y != 0.0f && !s.model.dragging()) {
            s.model.choose(piece);
            s.model.resize(event.wheel.y > 0.0f ? 1 : -1);
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        pad_down(s, event.gbutton);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (event.gbutton.button == s.pad_held) {
            s.pad_held = -1;
        }
        break;
    default:
        break;
    }
    return input;
}

void HudEditor::update(int width, int height) {
    State &s = *state_;
    if (s.phase == Phase::asking) {
        if (port_hud_editing()) {
            open_now(s);
        } else if (const char *why = port_hud_edit_refused()) {
            not_now(s, why);
        } else if (SDL_GetTicks() - s.asked_ms > ASK_MS) {
            port_hud_edit_end(); // (the request given up)
            not_now(s, nullptr);
        }
    }
    if (s.phase != Phase::open || width <= 0 || height <= 0) {
        return;
    }
    s.width = width;
    s.height = height;
    int px = 0, py = 0, pw = width, ph = height;
    port_video_fit(width, height, &px, &py, &pw, &ph);
    if (pw <= 0 || ph <= 0) {
        px = py = 0, pw = width, ph = height;
    }
    PortHudExtent area = port_hud_extent();
    s.to = port_hud_to_window(area, float(px), float(py), float(pw), float(ph));
    s.model.set_area_width(area.width);
    pad_moves(s);
    s.hover = s.model.dragging() || s.mouse_x < 0.0f ? -1 : s.model.piece_at(hud_x(s, s.mouse_x), hud_y(s, s.mouse_y));
    set_part(s, "lines", s.area_rml, area_rml(s, area.width));
    set_part(s, "boxes", s.boxes_rml, boxes_rml(s));
    set_part(s, "piece", s.piece_rml, piece_rml(s));
    set_part(s, "size", s.size_rml, size_rml(s));
    set_part(s, "buttons", s.buttons_rml, buttons_rml(s));
    set_part(s, "keys", s.keys_rml, keys_rml(s));
    place_panel(s);
}

} // namespace ui
