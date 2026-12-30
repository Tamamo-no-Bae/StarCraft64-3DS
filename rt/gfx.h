#pragma once
#include <stdint.h>
typedef struct { int x0, y0, x1, y1; } HudRect;
#define GFX_NHUD 5   /* 0 status panel (portrait/name/hp/upgrades), 1 minimap, 2 right panel, 3 top bar */
extern const HudRect gfx_hud_rects[GFX_NHUD];
const uint16_t *gfx_hud_under(uint32_t fb, int region);   /* map pixels under the region, or NULL */
int gfx_hud_filled(uint32_t fb, int region);   /* the region was filled with HUD_CARD_KEY before its layer */
#define HUD_CARD_KEY 0x0001u   /* opaque black */
void gfx_hud_invalidate(void);
int gfx_hud_box(uint32_t fb, int region, HudRect *out);   /* content box of the layer (0 if empty) */

const uint16_t *gfx_cursor_under(uint32_t fb, int *x, int *y, int *h);   /* 48-wide picture under the cursor layer, or NULL */
