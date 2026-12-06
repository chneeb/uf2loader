// HSTX diagnostic for the DVI/Olimex boards (UF2LOADER_HSTX_DIAG): copied
// to the SD card as BOOT2350.UF2 in place of the menu, stage3 loads it into
// RAM like the menu. It starts the menu's HDMI output (lcdspi: lcddvi.c +
// lcdhstx.c), draws colour bars and nothing else (no SD card, no USB host),
// then prints the clocks, HSTX, pins and the stream's frame and restart
// counts once a second over USB (the Pico's own port as a serial device).

#include <stdio.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/structs/hstx_ctrl.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/structs/pads_bank0.h"
#include "hardware/vreg.h"

#include "lcdspi.h"
#include "lcdhstx.h"
#include "board_config.h"

static void bars(void)
{
  static const int colours[8] = {WHITE, YELLOW, CYAN, GREEN, MAGENTA, RED, BLUE, GRAY};
  for (int i = 0; i < 8; i++)
  {
    draw_rect_spi(i * LCD_WIDTH / 8, 0, (i + 1) * LCD_WIDTH / 8 - 1, LCD_HEIGHT - 1, colours[i]);
  }
  draw_rect_spi(0, 0, LCD_WIDTH - 1, 3, WHITE);
  draw_rect_spi(0, LCD_HEIGHT - 4, LCD_WIDTH - 1, LCD_HEIGHT - 1, WHITE);
  lcd_set_cursor(120, 110);
  lcd_print_string_color("HSTX DIAG", BLACK, WHITE);
}

static void report(void)
{
  static uint32_t last_frames;
  uint32_t f = hstx_frames();

  printf("\n--- %lu s: frames %lu (+%lu), restarts %lu, vreg %d\n", (unsigned long)(time_us_32() / 1000000),
         (unsigned long)f, (unsigned long)(f - last_frames), (unsigned long)lcd_restarts(), (int)vreg_get_voltage());
  last_frames = f;
  printf("clk kHz: sys %lu hstx %lu usb %lu peri %lu\n",
         (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS),
         (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_HSTX),
         (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_USB),
         (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_PERI));
  printf("hstx csr %08lx expand_tmds %08lx expand_shift %08lx\n", (unsigned long)hstx_ctrl_hw->csr,
         (unsigned long)hstx_ctrl_hw->expand_tmds, (unsigned long)hstx_ctrl_hw->expand_shift);
  printf("hstx bit:");
  for (int i = 0; i < 8; i++)
  {
    printf(" %08lx", (unsigned long)hstx_ctrl_hw->bit[i]);
  }
  printf("\ngpio funcsel/pad:");
  for (int i = HSTX_FIRST_PIN; i < HSTX_FIRST_PIN + 8; i++)
  {
    printf(" %d:%lu/%03lx", i, (unsigned long)(io_bank0_hw->io[i].ctrl & IO_BANK0_GPIO0_CTRL_FUNCSEL_BITS),
           (unsigned long)pads_bank0_hw->io[i]);
  }
  printf("\ndma busy:");
  for (int ch = 0; ch < 4; ch++)
  {
    printf(" %d:%d", ch, (int)!!(dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS));
  }
  printf("\n");
}

int main(void)
{
  lcd_init();  // HDMI on core 1, clk_sys changed: before USB starts
  bars();

  stdio_init_all();
  for (int i = 0; i < 100 && !stdio_usb_connected(); i++)
  {
    sleep_ms(100);
  }
  printf("\nuf2loader HSTX diag, board " BOARD_DIAG_NAME ", " __DATE__ " " __TIME__ "\n");

  while (true)
  {
    report();
    sleep_ms(1000);
  }
}
