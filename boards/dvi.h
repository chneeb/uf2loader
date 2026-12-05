#ifndef BOARD_DVI_H
#define BOARD_DVI_H

// A Pico 2 with HDMI on the HSTX pins, as PicoGameDos' boards/dvi:
// - dvi:    the DVI board (pico-snes' / pico-scumm's, e.g. on a breadboard)
// - olimex: an Olimex RP2040-PICO-PC with a Pico 2 plugged in (rev D
//           schematic): HDMI lanes D1 and D2 swapped, SD card CS on GP22.
//           Its micro-USB socket only powers the board, the USB keyboard or
//           gamepad goes on the Pico's own port (OTG adapter or hub).
// Build with PICO_BOARD=pico2.

#include "pico.h"

#if !PICO_RP2350
#error "The DVI and Olimex boards need a Pico 2 (HSTX)"
#endif

// GPIOs for SPI interface (SD card), dedicated bus
#define SD_SPI_INST     spi0
#define SD_SCLK_PIN     6
#define SD_MOSI_PIN     7
#define SD_MISO_PIN     4
#if UF2LOADER_BOARD_OLIMEX
#define SD_CS_PIN       22   // GP5 is the UEXT connector's
#else
#define SD_CS_PIN       5
#endif
// No card detect pin
// 12.5 MHz as PicoGameDos and pico-snes on these boards
#define SD_SPI_BAUD     (12500 * 1000)

// The menu is shown over HDMI from a framebuffer (common/lcddvi), sent out by
// HSTX (common/lcdhstx.c)
#define LCD_DVI 1
#define LCD_HSTX 1

// HSTX on GPIO 12-19: clock -/+ on 12/13, then three pairs -/+ on 14/15,
// 16/17, 18/19. HSTX_PAIR(l) is the pair (0-2) carrying TMDS lane l (D0 blue,
// D1 green, D2 red): in order on the DVI board, D2 on 16/17 and D1 on 18/19
// on the Olimex.
#define HSTX_FIRST_PIN  12
#if UF2LOADER_BOARD_OLIMEX
#define HSTX_PAIR(l)    ((l) == 0 ? 0 : 3 - (l))
#else
#define HSTX_PAIR(l)    (l)
#endif

// Menu input from a USB keyboard or gamepad on the native USB port
#define USB_HOST_INPUT 1

// The menu is entered by pressing reset (RUN) twice within this time. The
// Olimex has a reset button on RUN; on the DVI board wire one from RUN to GND.
#define DOUBLE_RESET_TIMEOUT_MS 500

// Menu layout for the 320x240 framebuffer
#define UI_X 20
#define UI_Y 0
#define UI_WIDTH 280
#define UI_HEIGHT 240
#define ITEMS_PER_PAGE 13

#endif // BOARD_DVI_H
