#ifndef LCDHSTX_H
#define LCDHSTX_H

#include <stdint.h>

// Sends a width x height RGB332 framebuffer (width a multiple of 4, rows kept
// in memory as they are drawn) out of the HSTX pins as 640x480p60. Sets
// clk_sys to 252 MHz and starts core 1.
void hstx_out_start(const uint8_t *framebuf, int width, int height);

// Frames started and stream restarts (a late interrupt), for diagnostics
uint32_t hstx_frames(void);
uint32_t lcd_restarts(void);

#endif
