// HDMI output for the menu on the RP2350's HSTX pins (LCD_HSTX boards: the DVI
// board and the Olimex RP2040-PICO-PC with a Pico 2). lcddvi.c draws into a
// 320x240 RGB332 framebuffer; this sends it out as 640x480p60 with every
// pixel doubled in both directions.
//
// Built as PicoGameDos' boards/dvi/lcd.c (same author), which works on both
// boards, itself after pico-examples' hstx/dvi_out_hstx_encoder
// (BSD-3-Clause):
// - Two DMA channels chained ping-pong, each reloaded from an interrupt on
//   core 1 with the line after next. Every line is one piece: a blank line
//   its command list, a visible line a row buffer holding the line's head
//   (sync, porches, the TMDS command) and then 320 words, each a BGR555
//   pixel in both halves (two output pixels).
// - A reload that comes too late lets the chain replay a stale piece; the
//   interrupt then sees its channel busy again or both channels finished,
//   and restarts the stream from the top of a frame.
// - Core 1 converts the next framebuffer row into the free row buffer while
//   the current row's second line is being sent.
// The menu runs from RAM, so the picture keeps running while core 0 writes
// flash.

#include <string.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/resets.h"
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

// Exactly this long: a word more would be taken as pixels
#define HEAD_WORDS 9
static const uint32_t vactive_head[HEAD_WORDS] = {
    HSTX_CMD_RAW_REPEAT | H_FRONT, SYNC_V1_H1,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_SYNC, SYNC_V1_H0,
    HSTX_CMD_NOP,
    HSTX_CMD_RAW_REPEAT | H_BACK, SYNC_V1_H1,
    HSTX_CMD_TMDS | H_ACTIVE};

#define LINE_WORDS (HEAD_WORDS + H_ACTIVE / 2)

static const uint8_t *fb;
static int fb_width, fb_height;

// Row r is sent from row_buf[r & 1] on lines 2r and 2r+1
static uint32_t row_buf[2][LINE_WORDS];

// RGB332 to BGR555, the same pixel in both halves of the word
static uint32_t palette[256];

static uint ch_a, ch_b;
static bool pong;          // the channel that finishes next: 0 ch_a, 1 ch_b
static uint line;          // the line the next posted piece sends
static volatile uint32_t restarts;

static void __not_in_flash_func(fill_row)(int row)
{
  const uint8_t *src = &fb[row * fb_width];
  uint32_t *dst = &row_buf[row & 1][HEAD_WORDS];

  for (int i = 0; i < fb_width; i++)
  {
    dst[i] = palette[src[i]];
  }
}

// Queue the piece for `line` on channel i (0 ch_a, 1 ch_b), then move on a line
static void __not_in_flash_func(post)(int i)
{
  dma_channel_hw_t *ch = &dma_hw->ch[i ? ch_b : ch_a];

  if (line >= V_FRONT && line < V_FRONT + V_SYNC)
  {
    ch->read_addr = (uintptr_t)vblank_vsync_on;
    ch->transfer_count = count_of(vblank_vsync_on);
  }
  else if (line < V_BLANK)
  {
    ch->read_addr = (uintptr_t)vblank_vsync_off;
    ch->transfer_count = count_of(vblank_vsync_off);
    if (line == V_BLANK - 1)
    {
      fill_row(0);
    }
  }
  else
  {
    uint l = line - V_BLANK;
    int row = l / 2;

    ch->read_addr = (uintptr_t)row_buf[row & 1];
    ch->transfer_count = LINE_WORDS;

    // Row r's second line: the line before it (row r-1, the other buffer)
    // has been sent, so that buffer can take row r+1
    if ((l & 1) && row + 1 < fb_height)
    {
      fill_row(row + 1);
    }
  }

  line = (line + 1) % V_TOTAL;
}

static void __not_in_flash_func(hstx_setup)(void)
{
  // BGR555: blue (14:10), green (9:5) and red (4:0) rotated to bits 7:3 of
  // lanes 0, 1, 2
  hstx_ctrl_hw->expand_tmds = 4 << HSTX_CTRL_EXPAND_TMDS_L2_NBITS_LSB | 29 << HSTX_CTRL_EXPAND_TMDS_L2_ROT_LSB |
                              4 << HSTX_CTRL_EXPAND_TMDS_L1_NBITS_LSB | 2 << HSTX_CTRL_EXPAND_TMDS_L1_ROT_LSB |
                              4 << HSTX_CTRL_EXPAND_TMDS_L0_NBITS_LSB | 7 << HSTX_CTRL_EXPAND_TMDS_L0_ROT_LSB;
  // Two pixels per word; control words go out raw
  hstx_ctrl_hw->expand_shift = 2 << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB |
                               16 << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB |
                               1 << HSTX_CTRL_EXPAND_SHIFT_RAW_N_SHIFTS_LSB |
                               0 << HSTX_CTRL_EXPAND_SHIFT_RAW_SHIFT_LSB;

  // HSTX bit n is GPIO HSTX_FIRST_PIN + n; each pair is -,+ (- inverted).
  // Bits 0/1 carry the clock, pair p bits 2+2p/3+2p, lane l on HSTX_PAIR(l).
  hstx_ctrl_hw->bit[0] = HSTX_CTRL_BIT0_CLK_BITS | HSTX_CTRL_BIT0_INV_BITS;
  hstx_ctrl_hw->bit[1] = HSTX_CTRL_BIT0_CLK_BITS;
  for (uint lane = 0; lane < 3; lane++)
  {
    uint32_t sel = (lane * 10) << HSTX_CTRL_BIT0_SEL_P_LSB | (lane * 10 + 1) << HSTX_CTRL_BIT0_SEL_N_LSB;
    uint pair = HSTX_PAIR(lane);
    hstx_ctrl_hw->bit[2 + 2 * pair] = sel | HSTX_CTRL_BIT0_INV_BITS;
    hstx_ctrl_hw->bit[3 + 2 * pair] = sel;
  }

  // 10 bits per pixel: 5 shifts of 2 bits, a new pixel every 5 clocks
  hstx_ctrl_hw->csr = HSTX_CTRL_CSR_EXPAND_EN_BITS | 5u << HSTX_CTRL_CSR_CLKDIV_LSB |
                      5u << HSTX_CTRL_CSR_N_SHIFTS_LSB | 2u << HSTX_CTRL_CSR_SHIFT_LSB | HSTX_CTRL_CSR_EN_BITS;
}

// Stop both channels, empty HSTX and start again at line 0
static void __not_in_flash_func(stream_start)(void)
{
  uint32_t mask = 1u << ch_a | 1u << ch_b;

  // RP2350-E5: clear EN before aborting, or the abort can retrigger the chain
  hw_clear_bits(&dma_hw->ch[ch_a].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
  hw_clear_bits(&dma_hw->ch[ch_b].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
  dma_hw->abort = mask;
  while ((dma_hw->ch[ch_a].ctrl_trig | dma_hw->ch[ch_b].ctrl_trig) & DMA_CH0_CTRL_TRIG_BUSY_BITS)
  {
  }
  dma_hw->ints1 = mask;

  reset_unreset_block_num_wait_blocking(RESET_HSTX);  // drops what the FIFO held
  hstx_setup();

  for (int i = 0; i < 2; i++)
  {
    uint ch = i ? ch_b : ch_a, chain = i ? ch_a : ch_b;
    dma_channel_config c = dma_channel_get_default_config(ch);
    channel_config_set_chain_to(&c, chain);
    channel_config_set_dreq(&c, DREQ_HSTX);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    dma_hw->ch[ch].write_addr = (uintptr_t)&hstx_fifo_hw->fifo;
    dma_hw->ch[ch].al1_ctrl = channel_config_get_ctrl_value(&c);
  }

  line = 0;
  pong = false;
  post(0);
  post(1);
  dma_hw->multi_channel_trigger = 1u << ch_a;
}

static void __not_in_flash_func(dma_irq_handler)(void)
{
  uint ch = pong ? ch_b : ch_a, other = pong ? ch_a : ch_b;

  dma_hw->ints1 = 1u << ch;

  // Running again, or the other one finished too: this reload comes too late
  // and the chain has replayed a stale piece
  if ((dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS) || (dma_hw->ints1 & 1u << other))
  {
    restarts = restarts + 1;
    stream_start();
    return;
  }

  post(pong);
  pong = !pong;

#if HSTX_TEST
  // Test build: the Pico's LED toggles every 30 frames (1 Hz blink), every
  // 4 frames (fast) for a second after a restart
  if (line == 0)
  {
    static uint frames, last_restarts, fast;
    if (restarts != last_restarts)
    {
      last_restarts = restarts;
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
  }
#endif
}

static void __not_in_flash_func(core1_main)(void)
{
  uint32_t mask = 1u << ch_a | 1u << ch_b;

  irq_set_exclusive_handler(DMA_IRQ_1, dma_irq_handler);
  dma_hw->inte1 = mask;
  irq_set_enabled(DMA_IRQ_1, true);

  stream_start();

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

  for (int c = 0; c < 256; c++)
  {
    // RGB332 to 5 bits per colour, the top bits repeated below
    uint32_t r = (c >> 5) & 7, g = (c >> 2) & 7, b = c & 3;
    uint32_t r5 = r << 2 | r >> 1, g5 = g << 2 | g >> 1, b5 = b << 3 | b << 1 | b >> 1;
    uint32_t p = b5 << 10 | g5 << 5 | r5;
    palette[c] = p | p << 16;
  }
  for (int i = 0; i < 2; i++)
  {
    memcpy(row_buf[i], vactive_head, sizeof(vactive_head));
  }

  // 1.35 V, as PicoGameDos and pico-snes on these boards: at 1.30 V and below
  // some Pico 2s (one of pico-snes' three, the user's on the Olimex) send a
  // picture the monitor shows as black. Above the SDK's limit, lifted for it.
  vreg_disable_voltage_limit();
  vreg_set_voltage(VREG_VOLTAGE_1_35);
  sleep_ms(100);

  // clk_sys 252 MHz, HSTX at half of it; clk_peri follows clk_sys, the USB PLL
  // stays at 48 MHz for the USB host
  set_sys_clock_khz(SYS_KHZ, true);
  clock_configure_int_divider(clk_hstx, 0, CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLK_SYS,
                              SYS_KHZ * 1000, SYS_KHZ * 1000 / HSTX_HZ);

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

  ch_a = dma_claim_unused_channel(true);
  ch_b = dma_claim_unused_channel(true);
  bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_W_BITS | BUSCTRL_BUS_PRIORITY_DMA_R_BITS;

  multicore_launch_core1(core1_main);
}
