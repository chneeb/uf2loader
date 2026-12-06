// PicoGameDos - DVI/HDMI display (lcd.c): 640x480 at 60 Hz from core 1,
// the 320x200 picture doubled in the middle, rows fetched just in time.
#pragma once
#include <stdint.h>

#define LCD_PANEL_W 320
#define LCD_PANEL_H 200
#define LCD_GAME_Y  0
#define LCD_SCANOUT 1   // the display pulls rows itself (lcd_set_rows); no core 1 loop in the firmware

// Starts the HSTX stream (and HDMI audio's packets) on core 1. The argument
// is unused (the panels' SPI clock).
void pgd_lcd_init(uint32_t max_hz);
uint32_t lcd_actual_hz(void);

// 16 colours, RGB 0-255.
void lcd_set_palette(const uint8_t rgb[16][3]);

// Where the rows come from: fill writes row y (0-199) as 160 bytes, two
// pixels a byte (left one in the high nibble); frame runs before row 0 of
// every display frame. Both are called on core 1 (keep them in RAM).
void lcd_set_rows(void (*fill)(int y, uint8_t *row), void (*frame)(void));
// Or rows that may be 640 pixels wide (the 640-pixel PC modes at full
// width): fill writes row y and returns 0 for 160 bytes (320 pixels, each
// sent twice) or 1 for 320 bytes (640 pixels, two a byte, left one in the
// high nibble).
#define LCD_WIDE_ROWS 1
void lcd_set_wide_rows(int (*fill)(int y, uint8_t *row), void (*frame)(void));
// LCD_VGA_ROWS: the wide fill may also return 2: 320 bytes of colour indices
// (VGA mode 13h), shown through dac (256 entries, 6 bits a channel)
#define LCD_VGA_ROWS 1
void lcd_set_vga_dac(const uint8_t (*dac)[3]);

// Times the stream had to be restarted (an interrupt came too late).
uint32_t lcd_restarts(void);

// Called on core 1 between rows when it is ahead: must return within
// ~110 us and run from RAM.
void lcd_set_idle(void (*idle)(void));
