/* hud_layout.c: PC-only. The player's HUD layout (port/include/port/hud_layout.h): the pieces' places, the HUD area's
   arithmetic, what was drawn where, the editor's hold on the game, settings.json's "hud_layout". */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "port/host.h"
#include "port/hud_layout.h"
#include "port/platform.h"
#include "port/settings.h"

/* ---- The pieces ---------------------------------------------------------------------------------------------- */
static const struct {
    const char *key;  /* settings.json's */
    const char *name; /* the editor's */
    int scaled;       /* the layout keeps its size */
} pieces[PORT_HUD_PIECE_COUNT] = {
    [PORT_HUD_GAUGES] = {"gauges", "Health and Magic", 1},
    [PORT_HUD_MINIMAP] = {"minimap", "Minimap (Compass)", 0}, /* (its ring's N E S W: the compass players see) */
    [PORT_HUD_QUICK_SLOTS] = {"quick_slots", "Quick Slots", 0},
    [PORT_HUD_ENEMY_BAR] = {"enemy_bar", "Enemy Health Bar", 1},
    [PORT_HUD_TIMERS] = {"timers", "Ailment Timers", 0},
    [PORT_HUD_HIT_LOG] = {"hit_log", "Hit Log", 0},
    [PORT_HUD_FPS] = {"fps_counter", "FPS Counter", 0},
};

static const char *const anchor_names[PORT_HUD_ANCHOR_COUNT] = {
    "top left", "top", "top right", "left", "middle", "right", "bottom left", "bottom", "bottom right",
};

static int valid(int piece) {
    return piece >= 0 && piece < PORT_HUD_PIECE_COUNT;
}

const char *port_hud_piece_key(int piece) {
    return valid(piece) ? pieces[piece].key : "";
}

const char *port_hud_piece_name(int piece) {
    return valid(piece) ? pieces[piece].name : "";
}

int port_hud_piece_scaled(int piece) {
    return valid(piece) && pieces[piece].scaled;
}

/* ---- The layout, under its lock (the frame-rate counter reads it from the pictures' thread too) ------------------ */
static int lock;
static PortHudPlace layout[PORT_HUD_PIECE_COUNT];
static unsigned changes;

static void take(void) {
    while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {
    }
}

static void give(void) {
    __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
}

static PortHudPlace own_place(void) {
    PortHudPlace place = {0, PORT_HUD_ANCHOR(0, 0), 0.0f, 0.0f, 1.0f};

    return place;
}

static float clamp(float value, float low, float high) {
    return value < low ? low : value > high ? high : value;
}

PortHudPlace port_hud_place(int piece) {
    PortHudPlace place = own_place();

    if (valid(piece)) {
        take();
        if (layout[piece].moved) {
            place = layout[piece];
        }
        give();
    }
    return place;
}

void port_hud_set_place(int piece, PortHudPlace place) {
    if (!valid(piece)) {
        return;
    }
    place.moved = 1;
    place.anchor = place.anchor >= 0 && place.anchor < PORT_HUD_ANCHOR_COUNT ? place.anchor : PORT_HUD_ANCHOR(0, 0);
    place.scale = pieces[piece].scaled && place.scale > 0.0f ? clamp(place.scale, PORT_HUD_SCALE_MIN, PORT_HUD_SCALE_MAX)
                                                            : 1.0f;
    place.x = isfinite(place.x) ? clamp(place.x, -4000.0f, 4000.0f) : 0.0f;
    place.y = isfinite(place.y) ? clamp(place.y, -4000.0f, 4000.0f) : 0.0f;
    take();
    layout[piece] = place;
    changes++;
    give();
}

void port_hud_reset(int piece) {
    if (!valid(piece)) {
        return;
    }
    take();
    layout[piece] = own_place();
    changes++;
    give();
}

void port_hud_reset_all(void) {
    int piece;

    for (piece = 0; piece < PORT_HUD_PIECE_COUNT; piece++) {
        port_hud_reset(piece);
    }
}

int port_hud_any_moved(void) {
    int piece, any = 0;

    take();
    for (piece = 0; piece < PORT_HUD_PIECE_COUNT; piece++) {
        any |= layout[piece].moved;
    }
    give();
    return any;
}

unsigned port_hud_changes(void) {
    return __atomic_load_n(&changes, __ATOMIC_RELAXED);
}

/* ---- The HUD area -------------------------------------------------------------------------------------------- */
PortHudExtent port_hud_extent_of(float squeeze, float fraction) {
    PortHudExtent area;

    squeeze = squeeze > 0.05f ? squeeze : 1.0f;
    fraction = fraction > 0.05f && fraction <= 1.0f ? fraction : 1.0f;
    area.width = PORT_HUD_WIDTH_43 * fraction / squeeze;
    area.squeeze = squeeze;
    area.left = PORT_HUD_WIDTH_43 * (1.0f - fraction) * 0.5f;
    return area;
}

PortHudExtent port_hud_extent(void) {
    return port_hud_extent_of(port_widescreen() ? port_widescreen_squeeze() : 1.0f, port_hud_fraction());
}

PortHudToWindow port_hud_to_window(PortHudExtent area, float px, float py, float pw, float ph) {
    PortHudToWindow to;

    to.ux = pw * area.squeeze / PORT_HUD_WIDTH_43;
    to.uy = ph / PORT_HUD_HEIGHT;
    to.x0 = px + area.left * pw / PORT_HUD_WIDTH_43;
    to.y0 = py;
    return to;
}

/* the anchor's point as a fraction of the area (and of the piece) across and down */
static float across(int anchor) {
    return (float)(anchor % 3) * 0.5f;
}

static float down(int anchor) {
    return (float)(anchor / 3) * 0.5f;
}

static float kept_in(float at, float size, float room) {
    if (size >= room) {
        return (room - size) * 0.5f;
    }
    return clamp(at, 0.0f, room - size);
}

void port_hud_place_box(const PortHudPlace *place, float area_width, float w, float h, float *x0, float *y0) {
    int anchor = place->anchor >= 0 && place->anchor < PORT_HUD_ANCHOR_COUNT ? place->anchor : 0;
    float fx = across(anchor), fy = down(anchor);

    *x0 = kept_in(fx * area_width + place->x - fx * w, w, area_width);
    *y0 = kept_in(fy * PORT_HUD_HEIGHT + place->y - fy * h, h, PORT_HUD_HEIGHT);
}

void port_hud_drop_box(PortHudPlace *place, float area_width, float x0, float y0, float w, float h) {
    float middle_x = x0 + w * 0.5f, middle_y = y0 + h * 0.5f;
    int ax = middle_x < area_width / 3.0f ? 0 : middle_x < area_width * 2.0f / 3.0f ? 1 : 2;
    int ay = middle_y < PORT_HUD_HEIGHT / 3.0f ? 0 : middle_y < PORT_HUD_HEIGHT * 2.0f / 3.0f ? 1 : 2;
    float fx = (float)ax * 0.5f, fy = (float)ay * 0.5f;

    place->moved = 1;
    place->anchor = PORT_HUD_ANCHOR(ax, ay);
    place->x = x0 + fx * w - fx * area_width;
    place->y = y0 + fy * h - fy * PORT_HUD_HEIGHT;
}

/* ---- What was drawn ------------------------------------------------------------------------------------------- */
static struct {
    float box[4];
    uint64_t vblank;
} drawn[PORT_HUD_PIECE_COUNT];

void port_hud_drawn(int piece, float x0, float y0, float w, float h) {
    uint64_t now = port_vblank_count();

    if (!valid(piece)) {
        return;
    }
    take();
    drawn[piece].box[0] = x0;
    drawn[piece].box[1] = y0;
    drawn[piece].box[2] = w;
    drawn[piece].box[3] = h;
    drawn[piece].vblank = now > 0 ? now : 1;
    give();
}

uint64_t port_hud_drawn_box(int piece, float box[4]) {
    uint64_t vblank;

    if (!valid(piece)) {
        return 0;
    }
    take();
    memcpy(box, drawn[piece].box, sizeof(drawn[piece].box));
    vblank = drawn[piece].vblank;
    give();
    return vblank;
}

/* ---- The editor's hold ------------------------------------------------------------------------------------------ */
static int editing;          /* (the game's thread) */
static uint64_t requested;   /* the vblank the editor asked at; 0: no request */
static const char *refusal;  /* why the last request was refused, until the editor takes it */
static char refusal_text[160];

/* KF4_HUD_EDIT=VBLANK:VBLANKS, read once: editing from VBLANK for VBLANKS (0: unset) */
static void test_edit(uint64_t *from, uint64_t *until) {
    static int read;
    static unsigned long long start, length;

    if (!read) {
        const char *spec = getenv("KF4_HUD_EDIT");

        read = 1;
        if (spec == NULL || sscanf(spec, "%llu:%llu", &start, &length) != 2) {
            start = length = 0;
        }
    }
    *from = start;
    *until = start + length;
}

int port_hud_editing(void) {
    uint64_t from, until, now;

    if (editing) {
        return 1;
    }
    test_edit(&from, &until);
    now = port_vblank_count();
    return until > from && now >= from && now < until;
}

void port_hud_edit_request(void) {
    requested = port_vblank_count() + 1;
    refusal = NULL;
}

int port_hud_edit_requested(void) {
    /* a request is served at the end of the game's next frame in play: one not served in half a second (the game in
       its own menus, a movie, the title screen: no frame of play ends) is given up by the editor */
    return requested != 0;
}

void port_hud_edit_begin(void) {
    requested = 0;
    editing = 1;
}

void port_hud_edit_refuse(const char *why) {
    requested = 0;
    snprintf(refusal_text, sizeof(refusal_text), "%s", why != NULL ? why : "not in play");
    refusal = refusal_text;
}

const char *port_hud_edit_refused(void) {
    const char *why = refusal;

    refusal = NULL;
    return why;
}

void port_hud_edit_end(void) {
    requested = 0;
    editing = 0;
}

/* ---- KF4_HUD_SET_AT ---------------------------------------------------------------------------------------------- */
static int piece_of(const char *key) {
    int piece;

    for (piece = 0; piece < PORT_HUD_PIECE_COUNT; piece++) {
        if (strcmp(key, pieces[piece].key) == 0) {
            return piece;
        }
    }
    return -1;
}

static int anchor_of(const char *name) {
    int anchor;

    for (anchor = 0; anchor < PORT_HUD_ANCHOR_COUNT; anchor++) {
        if (strcmp(name, anchor_names[anchor]) == 0) {
            return anchor;
        }
    }
    return -1;
}

void port_hud_test_poll(void) {
    static const char *spec;
    static int read;
    uint64_t now = port_vblank_count();

    if (!read) {
        read = 1;
        spec = getenv("KF4_HUD_SET_AT");
    }
    if (spec == NULL || *spec == '\0') {
        return;
    }
    /* VBLANK:piece:anchor:x:y[:scale], separated by commas (anchor as in settings.json, _ for a space); each applied once
       its vblank has come */
    while (*spec != '\0') {
        char item[160], key[32], anchor[32];
        unsigned long long at;
        float x, y, scale = 1.0f;
        const char *end = strchr(spec, ',');
        size_t length = end != NULL ? (size_t)(end - spec) : strlen(spec);
        PortHudPlace place;
        int fields;

        snprintf(item, sizeof(item), "%.*s", (int)(length < sizeof(item) ? length : sizeof(item) - 1), spec);
        fields = sscanf(item, "%llu:%31[^:]:%31[^:]:%f:%f:%f", &at, key, anchor, &x, &y, &scale);
        for (char *c = anchor; fields >= 3 && *c != '\0'; c++) {
            *c = *c == '_' ? ' ' : *c; /* (top_right for top right: no space to quote in a shell) */
        }
        if (fields >= 5 && now < at) {
            return; /* (the next comes later) */
        }
        spec = end != NULL ? end + 1 : spec + length;
        if (fields < 5 || piece_of(key) < 0 || anchor_of(anchor) < 0) {
            fprintf(stderr, "[hud] KF4_HUD_SET_AT: cannot read \"%s\" (VBLANK:piece:anchor:x:y[:scale])\n", item);
            continue;
        }
        place.moved = 1;
        place.anchor = anchor_of(anchor);
        place.x = x;
        place.y = y;
        place.scale = scale;
        port_hud_set_place(piece_of(key), place);
        fprintf(stderr, "[hud] vblank %llu: %s at %s %.1f, %.1f (size %.2f)\n", (unsigned long long)now, key, anchor, x, y,
                (double)scale);
    }
}

/* ---- settings.json ------------------------------------------------------------------------------------------------ */
void port_hud_layout_settings_read(const void *section_arg) {
    const cJSON *section = section_arg;
    int piece;

    for (piece = 0; piece < PORT_HUD_PIECE_COUNT; piece++) {
        const cJSON *entry = cJSON_GetObjectItemCaseSensitive(section, pieces[piece].key);
        const cJSON *anchor = cJSON_GetObjectItemCaseSensitive(entry, "anchor");
        const cJSON *x = cJSON_GetObjectItemCaseSensitive(entry, "x");
        const cJSON *y = cJSON_GetObjectItemCaseSensitive(entry, "y");
        const cJSON *scale = cJSON_GetObjectItemCaseSensitive(entry, "scale");
        PortHudPlace place;

        if (!cJSON_IsObject(entry) || !cJSON_IsString(anchor) || anchor_of(anchor->valuestring) < 0 ||
            !cJSON_IsNumber(x) || !cJSON_IsNumber(y)) {
            port_hud_reset(piece);
            continue;
        }
        place.moved = 1;
        place.anchor = anchor_of(anchor->valuestring);
        place.x = (float)x->valuedouble;
        place.y = (float)y->valuedouble;
        place.scale = cJSON_IsNumber(scale) ? (float)scale->valuedouble : 1.0f;
        port_hud_set_place(piece, place);
    }
}

void port_hud_layout_settings_write(void *section_arg) {
    cJSON *section = section_arg;
    int piece;

    if (section == NULL) {
        return;
    }
    for (piece = 0; piece < PORT_HUD_PIECE_COUNT; piece++) {
        PortHudPlace place = port_hud_place(piece);
        cJSON *entry;

        cJSON_DeleteItemFromObjectCaseSensitive(section, pieces[piece].key);
        if (!place.moved) {
            continue;
        }
        entry = cJSON_CreateObject();
        if (entry == NULL) {
            continue;
        }
        cJSON_AddItemToObject(entry, "anchor", cJSON_CreateString(anchor_names[place.anchor]));
        /* (to a tenth of a HUD pixel: the file stays readable) */
        cJSON_AddItemToObject(entry, "x", cJSON_CreateNumber(floor(place.x * 10.0f + 0.5f) / 10.0));
        cJSON_AddItemToObject(entry, "y", cJSON_CreateNumber(floor(place.y * 10.0f + 0.5f) / 10.0));
        if (pieces[piece].scaled) {
            cJSON_AddItemToObject(entry, "scale", cJSON_CreateNumber(floor(place.scale * 100.0f + 0.5f) / 100.0));
        }
        cJSON_AddItemToObject(section, pieces[piece].key, entry);
    }
}
