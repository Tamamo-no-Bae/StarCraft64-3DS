/* Platform layer interface (plat_win.c for the PC host, plat_3ds.c for the 3DS). */
#pragma once
#include <stdint.h>

typedef struct PlatSem PlatSem;
PlatSem *plat_sem_new(int init);
void plat_sem_wait(PlatSem *s);
void plat_sem_post(PlatSem *s);
void plat_thread_start(void (*fn)(void *), void *arg, int stack_kb);
uint64_t plat_time_us(void);
void plat_sleep_us(uint64_t us);
void plat_log(const char *fmt, ...);
void plat_fatal(const char *fmt, ...);

/* ROM access (big-endian bytes as in the .z64 file) */
void plat_rom_read(uint32_t off, void *dst, uint32_t len);
uint32_t plat_rom_size(void);

/* video: called on every VI retrace with the RDRAM framebuffer (16-bit RGBA5551 or 32-bit) */
void plat_vi_tick(void);   /* every retrace (test limits) */
void plat_present(uint32_t fb_addr, int width, int height, int bpp);
int plat_fb_busy(uint32_t fb);   /* the screen thread still reads this colour image */

/* audio: stereo 16-bit native-endian frames */
void plat_audio_push(const int16_t *frames, int nframes, int rate);

/* input: N64 controller state */
typedef struct { uint16_t buttons; int8_t x, y; } PadState;
void plat_read_pad(PadState *p);

/* save data (FlashRAM image) */
int plat_save_read(void *buf, int len);
void plat_save_write(const void *buf, int len);
int plat_aux_read(void *buf, int len);
void plat_aux_write(const void *buf, int len);

/* optional data file next to the game (PC: current dir, 3DS: sdmc:/3ds/sc64/); malloc'd, NULL if missing */
void *plat_load_file(const char *name, uint32_t *size);
int plat_read_at(const char *name, uint32_t off, void *buf, int n);   /* part of a data file (kept open); bytes read, -1 = no file */
