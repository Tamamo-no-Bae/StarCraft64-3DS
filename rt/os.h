#pragma once
#include <stdint.h>
void os_start(void);
void os_schedule(void);
int os_send(uint32_t mq, uint32_t msg, int jam);
void os_event(int e);
void os_dump(void);
void gfx_run(uint32_t task);
void audio_run(uint32_t task);
extern uint64_t g_vi_count;
