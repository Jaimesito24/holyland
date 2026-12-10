/* hud_layout.h: PC-only. The player's HUD layout (port/platform/hud_layout.c): where each piece of the HUD is, as the
   HUD layout editor (F1 → Interface → Edit HUD Layout, port/ui/hud_editor.hpp) leaves it. Kept in settings.json's
   "hud_layout".

   A piece stays in its own place (where its code puts it: its corner setting) until the player moves it. A moved piece
   keeps an anchor, one of nine points of the HUD area (its corners, the middles of its sides, its centre), and the
   distance from that point to the piece's own point of the same kind (its top right corner for the top right anchor),
   in HUD pixels; the gauges and the enemy bar also keep a size. So a piece moved to a corner stays in that corner at
   any picture shape, and one is always kept inside the area.

   The HUD area is the part of the picture the HUD lays out in (port_hud_fraction: the whole picture, or its 16:9 or
   4:3 middle). A HUD pixel is the game's: a 640th of a 4:3 picture's width across (the picture's height / 480) and a
   448th of its height down, whatever the picture's shape, since the game's 2D keeps its 4:3 shape in widescreen
   (port/platform/gs.c). The area is 448 HUD pixels high and 640 wide at 4:3, 768 at 16:10, 853 at 16:9.

   Each piece's code reports the box it was drawn in (port_hud_drawn), for the editor. The layout is changed by the
   editor on the game's thread and read where the pieces are drawn (the game's thread, and the frame-rate counter's
   from the pictures' own thread too): under a lock. */
#ifndef PORT_HUD_LAYOUT_H
#define PORT_HUD_LAYOUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The pieces the player can move */
typedef enum {
    PORT_HUD_GAUGES,      /* the game's health and magic gauges (ui/hud.c through game/hud_layout.c) */
    PORT_HUD_MINIMAP,     /* the automap's minimap (port/overlay/automap_view.cpp) */
    PORT_HUD_QUICK_SLOTS, /* the hands mod's cards (game/hands_cross.c) */
    PORT_HUD_ENEMY_BAR,   /* the extended stats' health bar of the creature last hit (game/stats_bar.c) */
    PORT_HUD_TIMERS,      /* the extended stats' ailment timers (port/overlay/stats_timers.cpp) */
    PORT_HUD_HIT_LOG,     /* the extended stats' hit log (port/overlay/stats_panel.cpp) */
    PORT_HUD_FPS,         /* the frame-rate counter (port/platform/video.c) */
    PORT_HUD_PIECE_COUNT
} PortHudPiece;

#define PORT_HUD_WIDTH_43 640.0f /* the HUD area across at 4:3, in HUD pixels */
#define PORT_HUD_HEIGHT 448.0f   /* and down, at any shape */
#define PORT_HUD_MARGIN 16.0f    /* the game's own margin: its gauges' frame is 16 in from the top and the left */
#define PORT_HUD_SCALE_MIN 0.5f  /* a piece's own size (the gauges', the enemy bar's), 1 the game's */
#define PORT_HUD_SCALE_MAX 2.0f

/* An anchor: x 0 left, 1 middle, 2 right; y 0 top, 1 middle, 2 bottom */
#define PORT_HUD_ANCHOR(x, y) ((x) + 3 * (y))
#define PORT_HUD_ANCHOR_COUNT 9

typedef struct {
    int moved;   /* 0: in its own place; 1: the player's, below */
    int anchor;  /* PORT_HUD_ANCHOR */
    float x, y;  /* the piece's point from the area's (both of the anchor's kind), in HUD pixels */
    float scale; /* its size, for the pieces that keep one (port_hud_piece_scaled): 1 the game's */
} PortHudPlace;

/* The piece's name in settings.json ("gauges") and the editor's ("Health and Magic") */
const char *port_hud_piece_key(int piece);
const char *port_hud_piece_name(int piece);
/* Whether the layout keeps the piece's size (the gauges, the enemy bar; the minimap's and the quick slots' are their
   own settings) */
int port_hud_piece_scaled(int piece);

/* The piece's place now; a piece not moved has moved 0 and scale 1 */
PortHudPlace port_hud_place(int piece);
void port_hud_set_place(int piece, PortHudPlace place); /* (moved 1; scale clamped) */
void port_hud_reset(int piece);                         /* back to its own place, at its own size */
void port_hud_reset_all(void);
/* 1 if any piece is moved */
int port_hud_any_moved(void);
/* Each change of the layout counts one: the editor sees what others changed */
unsigned port_hud_changes(void);

/* ---- The HUD area ---------------------------------------------------------------------------------------------- */
typedef struct {
    float width;   /* across, in HUD pixels (640 at 4:3; 768 at 16:10 with the HUD at the picture's edges) */
    float squeeze; /* the frame's 640ths of the picture a HUD pixel across (1 at 4:3, 0.75 at 16:9) */
    float left;    /* the area's left edge, in the frame's 640ths */
} PortHudExtent;

/* The area now, from the widescreen settings (port_widescreen_squeeze, port_hud_fraction) */
PortHudExtent port_hud_extent(void);
/* The area for a picture with that squeeze and HUD fraction (1 and 1 at 4:3) */
PortHudExtent port_hud_extent_of(float squeeze, float fraction);

/* Window (or ImGui) coordinates of HUD pixels, for the picture at px, py, pw x ph in them: window = x0 + hud * ux */
typedef struct {
    float x0, y0; /* the area's top left */
    float ux, uy; /* a HUD pixel across and down */
} PortHudToWindow;
PortHudToWindow port_hud_to_window(PortHudExtent area, float px, float py, float pw, float ph);

/* A piece's box w x h (HUD pixels) at a place in an area `area_width` wide: its top left in the area. Kept inside it
   (a piece wider than the area is centred). */
void port_hud_place_box(const PortHudPlace *place, float area_width, float w, float h, float *x0, float *y0);
/* The place of a box w x h with its top left at x0, y0: its anchor the nearest of the nine to its middle (the area in
   thirds), the distance from it, moved 1. The place's scale is left as it is. */
void port_hud_drop_box(PortHudPlace *place, float area_width, float x0, float y0, float w, float h);

/* ---- What was drawn ---------------------------------------------------------------------------------------------- */
/* (where a piece is drawn, each time) its box in the area, HUD pixels */
void port_hud_drawn(int piece, float x0, float y0, float w, float h);
/* The box the piece was last drawn in, and the vblank it was (0: never) */
uint64_t port_hud_drawn_box(int piece, float box[4]);

/* ---- The editor -------------------------------------------------------------------------------------------------- */
/* While the editor is open: the game is held still and drawn (game/hud_layout.c), the pieces that show only now and
   then show a sample, the quick slots do not fade. Also between KF4_HUD_EDIT=VBLANK:VBLANKS's vblanks (a test,
   headless, without the editor). */
int port_hud_editing(void);
/* (the editor) asks the game to hold for editing: granted at the end of its next frame in play (port_hud_edit_begin),
   refused (port_hud_edit_refused) when not in play */
void port_hud_edit_request(void);
int port_hud_edit_requested(void);
/* (the game, at the end of a frame) the request granted: editing from now; or refused, with why */
void port_hud_edit_begin(void);
void port_hud_edit_refuse(const char *why);
/* (the editor) the reason of the last refusal since it asked, or NULL; taking it clears it */
const char *port_hud_edit_refused(void);
/* (the editor) done: the game goes on */
void port_hud_edit_end(void);
/* (the game, at each frame's end) KF4_HUD_SET_AT=VBLANK:piece:anchor:x:y[:scale],...: places a piece at a vblank (a
   test of the layout without the editor) */
void port_hud_test_poll(void);

/* ---- settings.json ----------------------------------------------------------------------------------------------- */
/* "hud_layout": {"gauges": {"anchor": "top left", "x": 16, "y": 16, "scale": 1}, ...}, the moved pieces only. The
   arguments are cJSON objects (void here, so that the header needs no cJSON): the section, NULL when absent. */
void port_hud_layout_settings_read(const void *section);
void port_hud_layout_settings_write(void *section);

#ifdef __cplusplus
}
#endif

#endif
