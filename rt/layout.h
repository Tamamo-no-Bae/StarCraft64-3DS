#pragma once
#include <stdint.h>
/* compose the 3DS screens from the N64 framebuffer; returns 1 in-game (HUD on the top screen) */
int layout_compose(uint32_t fb, int w, int h, uint16_t *bottom /* 320x240 */, uint16_t *top /* 400x240 */);
void layout_set_source(const void *p);   /* compose from this copy of the picture (NULL = RDRAM) */
