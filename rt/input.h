#pragma once
#include "plat.h"
void input_touch(int down, int x, int y, int lheld);   /* touch state in 320x240 picture space */
void input_apply(PadState *p);                          /* called at each controller read */
void input_l(int held);                                 /* 3DS L as touch modifier / Z */
