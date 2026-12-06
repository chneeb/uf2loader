// HDMI output for the menu on the RP2350's HSTX pins (LCD_HSTX boards: the DVI
// board and the Olimex RP2040-PICO-PC with a Pico 2). lcddvi.c draws into a
// 320x240 RGB332 framebuffer; PicoGameDos' display driver (pgd_dvi/, its
// boards/dvi, which works on both boards) sends it out as 640x480p60 HDMI
// with every pixel doubled in both directions. Full HDMI: AVI InfoFrame and a
// silent audio stream, as PicoGameDos.
//
// The driver pulls each row on core 1 just before it is sent; the menu's rows
// go through its VGA path: a byte a pixel (RGB332) through a 256-entry DAC.
// Clock and core voltage are PicoGameDos' (src/pico_main.c): at 384 MHz
// 1.35 V, HSTX from the USB PLL and USB from the system PLL; at 252 MHz
// 1.20 V and HSTX from clk_sys / 2.
//
// The menu runs from RAM, so the picture keeps running while core 0 writes
// flash.

#include <string.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/vreg.h"

#include "lcdhstx.h"
#include "board_config.h"
#include "pgd_dvi/lcd.h"

static const uint8_t *fb;
static int fb_width;

// RGB332 to 6 bits per channel (VGA DAC values)
static uint8_t dac[256][3];

static int __not_in_flash_func(fill_row)(int y, uint8_t *row)
{
  memcpy(row, &fb[y * fb_width], fb_width);
  return 2;  // a colour index a pixel, through the DAC
}

static volatile uint32_t frames_sent;

uint32_t hstx_frames(void) { return frames_sent; }

static void __not_in_flash_func(frame_start)(void)
{
  frames_sent = frames_sent + 1;
#if HSTX_TEST
  // Test build: the Pico's LED toggles every 30 frames (1 Hz blink), every
  // 4 frames (fast) for a second after the stream restarted
  static uint32_t frames, last_restarts, fast;
  uint32_t r = lcd_restarts();
  if (r != last_restarts)
  {
    last_restarts = r;
    fast = 60;
  }
  frames++;
  bool toggle;
  if (fast)
  {
    fast--;
    toggle = frames % 4 == 0;
  }
  else
  {
    toggle = frames % 30 == 0;
  }
  if (toggle)
  {
    gpio_xor_mask(1u << PICO_DEFAULT_LED_PIN);
  }
#endif
}

void hstx_out_start(const uint8_t *framebuf, int width, int height)
{
  (void)height;  // pgd_dvi/plat.h: 240 rows
  fb = framebuf;
  fb_width = width;

  for (int c = 0; c < 256; c++)
  {
    uint32_t r = (c >> 5) & 7, g = (c >> 2) & 7, b = c & 3;
    dac[c][0] = (uint8_t)(r << 3 | r);
    dac[c][1] = (uint8_t)(g << 3 | g);
    dac[c][2] = (uint8_t)(b << 4 | b << 2 | b);
  }

  // As PicoGameDos: 1.35 V from 384 MHz (one of pico-snes' Pico 2s and the
  // user's Olimex went black at 1.30 V there), else 1.20 V
#if PGD_SYS_CLK_MHZ >= 384
  vreg_disable_voltage_limit();
  vreg_set_voltage(VREG_VOLTAGE_1_35);
  sleep_ms(100);
#else
  vreg_set_voltage(VREG_VOLTAGE_1_20);
  sleep_ms(10);
#endif
  set_sys_clock_khz(PGD_SYS_CLK_MHZ * 1000, true);
  // clk_peri (SPI) from clk_sys at <= 150 MHz
  uint32_t sys_hz = clock_get_hz(clk_sys), div = (sys_hz + 149999999) / 150000000;
  clock_configure_int_divider(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS, sys_hz, div);

#if HSTX_TEST
  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
#endif

  lcd_set_vga_dac((const uint8_t(*)[3])dac);
  lcd_set_wide_rows(fill_row, frame_start);
  pgd_lcd_init(0);  // HSTX clock and pins, then the stream on core 1
}
