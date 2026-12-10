/* hud_layout.c: PC-only. The game's side of the player's HUD layout (port/include/port/hud_layout.h, PLAN 7.13).

   The game's health and magic gauges (ui/hud.c, patched: three lines): Hud_Draw's widescreen mark comes from
   HudLayout_BeginGauges, and its sprites go through HudLayout_QueueSprite. With the gauges where the game puts them,
   nothing changes: the mark is PORT_WIDESCREEN_HUD_LEFT and the sprites go out as they are. Moved, each sprite is moved
   and sized from the gauges' frame (Hud_InitSprite's 218 x 90 at 16, 16, round every other sprite) to where the player
   put it, squeezed across for widescreen here, and marked as the 3D world, which the GS front end leaves alone.

   The pieces drawn as HudPackets (the quick slots, game/hands_cross.c; the enemy health bar, game/stats_bar.c) take
   their place from HudLayout_Place the same way.

   The editor's hold (core/game_loop.c, patched: one line after Quick_PollGame, at the end of each frame of play):
   HudLayout_HoldWhileEditing grants the editor's request when the player is in control (Quick_WhyNotInPlay), or
   refuses it with why. While the editor is open it holds the game still and draws it again each frame (30 a second),
   as the game's own pause draws its two frames (GameLoop_UpdatePause): the draw list cleared first, since the draw
   fills it again (MapObject_DrawAll, Entity_DrawAll, Effect_DrawAll: a model put in twice would loop the list). So
   the pieces move on the screen as the player drags them, and nothing in the world moves but the water's and the
   lava's waves (Wobble_AdvanceSines, in each draw). The play time is stopped meanwhile, as the pause stops it. */
#include "common.h"
#include "core/game.h"
#include "gfx/packet.h"
#include "port/host.h"
#include "port/hud_layout.h"
#include "port/platform.h"
#include "hud_layout.h"

void GsDraw_QueueTexturedSprite(void *);
void Display_SwapBuffers(int);
void Packet_SendChain(void);
void Packet_SwapBuffers(void);
void Packet_WaitForSend(void);
void DrawList_Clear(void);
void Wobble_StepOscillators(void);
void GameLoop_DrawFrame(int);
void PlayTime_Update(void);
void PlayTime_Resume(PlayTime);
void Input_PauseRumble(void);
void Input_ResumeRumble(void);
const char *Quick_WhyNotInPlay(void); /* game/quicksave.c */
void Automap_Held(void);              /* game/automap.c */
extern PlayTime current_play_time;

/* ---- The gauges ------------------------------------------------------------------------------------------------- */
/* their frame (hud_sprites[0]: 0xDA x 0x5A, which Hud_InitSprite moves 16 in), round every sprite Hud_Draw draws */
#define GAUGES_X 16.0f
#define GAUGES_Y 16.0f
#define GAUGES_W 218.0f
#define GAUGES_H 90.0f
/* the 640 x 448 frame's top left in GS pixels (Hud_InitSprite) */
#define FRAME_X0 1728.0f
#define FRAME_Y0 1824.0f

static struct {
    int on;       /* between HudLayout_BeginGauges and _EndGauges, the gauges moved */
    float x, y;   /* where the frame's top left goes, in the frame's 640 x 448 */
    float sx, sy; /* each of the game's pixels across and down becomes this many of the frame's */
} gauges;

int HudLayout_BeginGauges(void) {
    PortHudPlace place = port_hud_place(PORT_HUD_GAUGES);
    PortHudExtent area;
    float w, h, x0, y0;

    if (!place.moved) {
        gauges.on = 0;
        port_hud_drawn(PORT_HUD_GAUGES, GAUGES_X, GAUGES_Y, GAUGES_W, GAUGES_H);
        return PORT_WIDESCREEN_HUD_LEFT;
    }
    area = port_hud_extent();
    w = GAUGES_W * place.scale;
    h = GAUGES_H * place.scale;
    port_hud_place_box(&place, area.width, w, h, &x0, &y0);
    port_hud_drawn(PORT_HUD_GAUGES, x0, y0, w, h);
    gauges.on = 1;
    gauges.x = area.left + x0 * area.squeeze;
    gauges.y = y0;
    gauges.sx = place.scale * area.squeeze;
    gauges.sy = place.scale;
    return PORT_WIDESCREEN_3D;
}

int HudLayout_EndGauges(void) {
    gauges.on = 0;
    return PORT_WIDESCREEN_3D;
}

/* a corner's place (12.4 GS pixels) moved from the gauges' frame at `from` to `to` (the frame's pixels), sized */
static u16 moved(u16 at, float frame0, float from, float to, float scale) {
    float placed = to + ((float)at / 16.0f - frame0 - from) * scale;
    int fixed = (int)((placed + frame0) * 16.0f + 0.5f);

    return (u16)(fixed < 0 ? 0 : fixed > 0xFFFF ? 0xFFFF : fixed);
}

void HudLayout_QueueSprite(void *sprite_arg) {
    ScreenSprite sprite;
    int i;

    if (!gauges.on) {
        GsDraw_QueueTexturedSprite(sprite_arg);
        return;
    }
    sprite = *(ScreenSprite *)sprite_arg;
    for (i = 0; i < 2; i++) {
        sprite.vertex[i].x = moved(sprite.vertex[i].x, FRAME_X0, GAUGES_X, gauges.x, gauges.sx);
        sprite.vertex[i].y = moved(sprite.vertex[i].y, FRAME_Y0, GAUGES_Y, gauges.y, gauges.sy);
    }
    GsDraw_QueueTexturedSprite(&sprite);
}

/* ---- The HudPacket pieces --------------------------------------------------------------------------------------- */
int HudLayout_Place(int piece, HudPlace *place, float w, float h, int own_mark) {
    PortHudPlace player = port_hud_place(piece);
    PortHudExtent area = port_hud_extent();
    float x0, y0, scale;

    if (!player.moved) {
        /* where its own place shows in the area: the HUD's sides keep to the area's sides, the rest to its middle (the
           GS front end's squeeze keeps the 4:3 HUD's pixels; port/platform/gs.c) */
        x0 = own_mark == PORT_WIDESCREEN_HUD_LEFT    ? place->x
             : own_mark == PORT_WIDESCREEN_HUD_RIGHT ? area.width - (PORT_HUD_WIDTH_43 - place->x)
                                                     : area.width * 0.5f + (place->x - PORT_HUD_WIDTH_43 * 0.5f);
        port_hud_drawn(piece, x0, place->y, w, h);
        return own_mark;
    }
    scale = port_hud_piece_scaled(piece) ? player.scale : 1.0f;
    port_hud_place_box(&player, area.width, w * scale, h * scale, &x0, &y0);
    port_hud_drawn(piece, x0, y0, w * scale, h * scale);
    place->x = area.left + x0 * area.squeeze;
    place->y = y0;
    place->scale *= scale;
    place->squeeze = area.squeeze;
    return PORT_WIDESCREEN_3D;
}

/* ---- The editor's hold -------------------------------------------------------------------------------------------- */
void HudLayout_HoldWhileEditing(void) {
    PlayTime play_time;

    port_hud_test_poll();
    if (port_hud_edit_requested()) {
        const char *why = Quick_WhyNotInPlay();

        if (why != NULL) {
            port_hud_edit_refuse(why);
        } else {
            port_hud_edit_begin();
        }
    }
    if (!port_hud_editing()) {
        return;
    }
    port_event("hud layout: the game held for the editor");
    PlayTime_Update();
    play_time = current_play_time;
    Input_PauseRumble();
    while (port_hud_editing()) {
        Display_SwapBuffers(0);
        Packet_SendChain();
        Packet_SwapBuffers();
        DrawList_Clear();
        Wobble_StepOscillators();
        GameLoop_DrawFrame(0);
        Packet_WaitForSend();
        Automap_Held(); /* (the minimap hides once the game's frames stop, as in its menus) */
        port_hud_test_poll();
    }
    Input_ResumeRumble();
    PlayTime_Resume(play_time);
    port_event("hud layout: the game goes on");
}
