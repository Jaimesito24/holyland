/* hud_layout.h: PC-only. The game's side of the player's HUD layout (game/hud_layout.c, port/include/port/hud_layout.h,
   PLAN 7.13). */
#ifndef GAME_HUD_LAYOUT_H
#define GAME_HUD_LAYOUT_H

#include "hud_packet.h"

/* (ui/hud.c's Hud_Draw, patched) the widescreen mark for the gauges, which also starts or stops moving them: their
   sprites then go through HudLayout_QueueSprite (hud.c's GsDraw_QueueTexturedSprite) */
int HudLayout_BeginGauges(void);
int HudLayout_EndGauges(void);
void HudLayout_QueueSprite(void *sprite);

/* The place of a piece drawn as a HudPacket (the quick slots, the enemy health bar). On entry *place is where its own
   code puts it (in the HUD's 640 x 448, at its own scale, no squeeze), own_mark how --widescreen moves it from there,
   and w x h its size at that scale in HUD pixels. Moved by the player, *place becomes where the player put it,
   squeezed for widescreen already, and the mark returned is PORT_WIDESCREEN_3D (left as it is); else own_mark. The
   box it is drawn in is reported to the layout either way. */
int HudLayout_Place(int piece, HudPlace *place, float w, float h, int own_mark);

/* (core/game_loop.c's GameLoop_Run, patched, after each frame) the editor's hold: see game/hud_layout.c */
void HudLayout_HoldWhileEditing(void);

#endif
