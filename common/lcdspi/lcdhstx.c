// HDMI output for the menu on the RP2350's HSTX pins (LCD_HSTX boards: the DVI
// board and the Olimex RP2040-PICO-PC with a Pico 2). lcddvi.c draws into a
// 320x240 RGB332 framebuffer; this sends it out as 640x480p60 with every
// pixel doubled in both directions.
//
// Follows pico-examples' hstx/dvi_out_hstx_encoder (BSD-3-Clause): two DMA
// channels chained ping-pong, each reloaded from an interrupt with the piece
// after next. A blank line is one piece (its command list), a visible line
// two: the command list with the sync and porches, then 640 pixels. The pin
// set-up (pairs -,+, lanes routed by HSTX_PAIR) is PicoGameDos' boards/dvi.
//
// Core 1 widens each framebuffer row into a 640-byte line buffer (each pixel
// twice) one row ahead of the scan, and takes the DMA interrupt. The menu runs
// from RAM, so the picture keeps running while core 0 writes flash.

#include <string.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/hstx_ctrl.h"
#include "hardware/structs/hstx_fifo.h"
#include "hardware/vreg.h"

#include "lcdhstx.h"
#include "board_config.h"

// 640x480p60: 25.2 MHz pixels, 10 bits each, 2 bits per HSTX clock
#define SYS_KHZ 252000
#define HSTX_HZ 126000000

#define H_FRONT  16
#define H_SYNC   96
#define H_BACK   48
#define H_ACTIVE 640
#define V_FRONT  10
#define V_SYNC   2
#define V_BACK   33
#define V_ACTIVE 480
#define V_BLANK  (V_FRONT + V_SYNC + V_BACK)
#define V_TOTAL  (V_BLANK + V_ACTIVE)

#define TMDS_CTRL_00 0x354u
#define TMDS_CTRL_01 0x0abu
#define TMDS_CTRL_10 0x154u
#define TMDS_CTRL_11 0x2abu

// Lane 0 carries hsync (bit 0) and vsync (bit 1), both active low
#define SYNC_V0_H0 (TMDS_CTRL_00 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V0_H1 (TMDS_CTRL_01 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H0 (TMDS_CTRL_10 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H1 (TMDS_CTRL_11 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))

#define HSTX_CMD_RAW        (0x0u << 12)
#define HSTX_CMD_RAW_REPEAT (0x1u << 12)
#define HSTX_CMD_TMDS       (0x2u << 12)
#define HSTX_CMD_NOP        (0xfu << 12)

static uint32_t vblank_vsync_off[] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, SYNC_V1_H1,
    HSTX_CMD_RAW_REPEAT | H_SYNC, SYNC_V1_H0,
    HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE), SYNC_V1_H1,
    HSTX_CMD_NOP};

static uint32_t vblank_vsync_on[] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, SYNC_V0_H1,
    HSTX_CMD_RAW_REPEAT | H_SYNC, SYNC_V0_H0,
    HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE), SYNC_V0_H1,
    HSTX_CMD_NOP};

static uint32_t vactive_head[] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, SYNC_V1_H1,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_SYNC, SYNC_V1_H0,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_BACK, SYNC_V1_H1,
    HSTX_CMD_TMDS | H_ACTIVE};

static const uint8_t *fb;
static int fb_width, fb_height;

// Two widened rows: row r is in line_buf[r & 1] for scanlines 2r and 2r+1
static uint32_t line_buf[2][H_ACTIVE / 4];

static uint dma_ch[2];
static bool dma_pong;
static uint v_scanline = 2;
static bool head_posted;

// Each RGB332 pixel twice: 4 source pixels make 2 words
static void __not_in_flash_func(widen_row)(int row)
{
  const uint32_t *src = (const uint32_t *)&fb[row * fb_width];
  uint32_t *dst = line_buf[row & 1];

  for (int i = 0; i < fb_width / 4; i++)
  {
    uint32_t p = src[i];
    uint32_t lo = (p & 0xff) | (p & 0xff00) << 8;
    uint32_t hi = (p >> 16 & 0xff) | (p >> 16 & 0xff00) << 8;
    dst[2 * i]     = lo | lo << 8;
    dst[2 * i + 1] = hi | hi << 8;
  }
}

static void __not_in_flash_func(dma_irq_handler)(void)
{
  uint ch_num = dma_ch[dma_pong];
  dma_channel_hw_t *ch = &dma_hw->ch[ch_num];

  dma_hw->intr = 1u << ch_num;
  dma_pong = !dma_pong;

  if (v_scanline >= V_FRONT && v_scanline < V_FRONT + V_SYNC)
  {
    ch->read_addr = (uintptr_t)vblank_vsync_on;
    ch->transfer_count = count_of(vblank_vsync_on);
  }
  else if (v_scanline < V_BLANK)
  {
    ch->read_addr = (uintptr_t)vblank_vsync_off;
    ch->transfer_count = count_of(vblank_vsync_off);
    if (v_scanline == V_BLANK - 1)
    {
      widen_row(0);
    }
  }
  else if (!head_posted)
  {
    ch->read_addr = (uintptr_t)vactive_head;
    ch->transfer_count = count_of(vactive_head);
    head_posted = true;
  }
  else
  {
    uint line = v_scanline - V_BLANK;
    int row = line * fb_height / V_ACTIVE;

    ch->read_addr = (uintptr_t)line_buf[row & 1];
    ch->transfer_count = H_ACTIVE / 4;
    head_posted = false;

    // The second scanline of a row: the other buffer is free for the next row
    if ((line & 1) && row + 1 < fb_height)
    {
      widen_row(row + 1);
    }
  }

  if (!head_posted)
  {
    v_scanline = (v_scanline + 1) % V_TOTAL;
#if HSTX_TEST
    // Test build: the Pico's LED toggles every 30 frames (1 Hz blink)
    static uint frames;
    if (v_scanline == 0 && ++frames % 30 == 0)
    {
      gpio_xor_mask(1u << PICO_DEFAULT_LED_PIN);
    }
#endif
  }
}

static void hstx_setup(void)
{
  // RGB332: red 7:5, green 4:2, blue 1:0, each rotated to the top of its lane
  hstx_ctrl_hw->expand_tmds = 2 << HSTX_CTRL_EXPAND_TMDS_L2_NBITS_LSB | 0 << HSTX_CTRL_EXPAND_TMDS_L2_ROT_LSB |
                              2 << HSTX_CTRL_EXPAND_TMDS_L1_NBITS_LSB | 29 << HSTX_CTRL_EXPAND_TMDS_L1_ROT_LSB |
                              1 << HSTX_CTRL_EXPAND_TMDS_L0_NBITS_LSB | 26 << HSTX_CTRL_EXPAND_TMDS_L0_ROT_LSB;
  // A pixel per byte, 4 per word; control words go out raw
  hstx_ctrl_hw->expand_shift = 4 << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB |
                               8 << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB |
                               1 << HSTX_CTRL_EXPAND_SHIFT_RAW_N_SHIFTS_LSB |
                               0 << HSTX_CTRL_EXPAND_SHIFT_RAW_SHIFT_LSB;

  // HSTX bit n is GPIO HSTX_FIRST_PIN + n; each pair is -,+ (- inverted).
  // Bits 0/1 carry the clock, pair p bits 2+2p/3+2p, lane l on HSTX_PAIR(l).
  hstx_ctrl_hw->csr = 0;
  hstx_ctrl_hw->bit[0] = HSTX_CTRL_BIT0_CLK_BITS | HSTX_CTRL_BIT0_INV_BITS;
  hstx_ctrl_hw->bit[1] = HSTX_CTRL_BIT0_CLK_BITS;
  for (uint lane = 0; lane < 3; lane++)
  {
    uint32_t sel = (lane * 10) << HSTX_CTRL_BIT0_SEL_P_LSB | (lane * 10 + 1) << HSTX_CTRL_BIT0_SEL_N_LSB;
    uint pair = HSTX_PAIR(lane);
    hstx_ctrl_hw->bit[2 + 2 * pair] = sel | HSTX_CTRL_BIT0_INV_BITS;
    hstx_ctrl_hw->bit[3 + 2 * pair] = sel;
  }

  // 10 bits per pixel: 5 shifts of 2 bits, a new word every 5 clocks
  hstx_ctrl_hw->csr = HSTX_CTRL_CSR_EXPAND_EN_BITS | 5u << HSTX_CTRL_CSR_CLKDIV_LSB |
                      5u << HSTX_CTRL_CSR_N_SHIFTS_LSB | 2u << HSTX_CTRL_CSR_SHIFT_LSB | HSTX_CTRL_CSR_EN_BITS;
}

static void __not_in_flash_func(core1_main)(void)
{
  for (uint i = 0; i < 2; i++)
  {
    dma_channel_config c = dma_channel_get_default_config(dma_ch[i]);
    channel_config_set_chain_to(&c, dma_ch[!i]);
    channel_config_set_dreq(&c, DREQ_HSTX);
    dma_channel_configure(dma_ch[i], &c, &hstx_fifo_hw->fifo, vblank_vsync_off, count_of(vblank_vsync_off), false);
  }

  uint32_t mask = 1u << dma_ch[0] | 1u << dma_ch[1];
  dma_hw->ints1 = mask;
  dma_hw->inte1 = mask;
  irq_set_exclusive_handler(DMA_IRQ_1, dma_irq_handler);
  irq_set_enabled(DMA_IRQ_1, true);

  dma_channel_start(dma_ch[0]);

  while (true)
  {
    __wfi();
  }
}

void hstx_out_start(const uint8_t *framebuf, int width, int height)
{
  fb = framebuf;
  fb_width = width;
  fb_height = height;

  // clk_sys 252 MHz, HSTX at half of it; clk_peri follows clk_sys, the USB PLL
  // stays at 48 MHz for the USB host
  vreg_set_voltage(VREG_VOLTAGE_1_20);
  sleep_ms(10);
  set_sys_clock_khz(SYS_KHZ, true);
  clock_configure_int_divider(clk_hstx, 0, CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLK_SYS,
                              SYS_KHZ * 1000, SYS_KHZ * 1000 / HSTX_HZ);

  hstx_setup();

  // Fast edges and full drive for 252 Mbit/s through the series resistors
  for (int i = HSTX_FIRST_PIN; i < HSTX_FIRST_PIN + 8; i++)
  {
    gpio_set_function(i, GPIO_FUNC_HSTX);
    gpio_set_slew_rate(i, GPIO_SLEW_RATE_FAST);
    gpio_set_drive_strength(i, GPIO_DRIVE_STRENGTH_12MA);
  }

#if HSTX_TEST
  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
#endif

  dma_ch[0] = dma_claim_unused_channel(true);
  dma_ch[1] = dma_claim_unused_channel(true);
  bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_W_BITS | BUSCTRL_BUS_PRIORITY_DMA_R_BITS;

  multicore_launch_core1(core1_main);
}
