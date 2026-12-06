#include <pico.h>
#include <pico/time.h>
#include <pico/bootrom.h>
#include <pico/stdio.h>
#include <boot/picobin.h>
#include <hardware/flash.h>

#include "board_config.h"
#if defined(TP_IRQ_PIN)
#include <hardware/spi.h>
#elif !defined(DOUBLE_RESET_TIMEOUT_MS)
#include "i2ckbd.h"
#endif
#include "proginfo.h"

#include "pff.h"
#include "uf2.h"

#include "debug.h"

void _Noreturn infinite_loop(void)
{
  while (1)
  {
    tight_loop_contents();
  }
}

#if PICO_RP2040

#include "hardware/regs/m0plus.h"

#define LOADER "BOOT2040.UF2"

// This function jumps to the application entry point
// It must update the vector table and stack pointer before jumping
void _Noreturn launch_application_from(uint32_t *app_location)
{
  // https://vanhunteradams.com/Pico/Bootloader/Bootloader.html
  uint32_t *new_vector_table = app_location;
  volatile uint32_t *vtor    = (uint32_t *)(PPB_BASE + M0PLUS_VTOR_OFFSET);
  *vtor                      = (uint32_t)new_vector_table;
  asm volatile(
      "msr msp, %0\n"
      "bx %1\n"
      :
      : "r"(new_vector_table[0]), "r"(new_vector_table[1])
      :);

  infinite_loop();
}

void launch_application(void)
{
  if (bl_proginfo_valid())
  {
#if ENABLE_DEBUG
    stdio_deinit_all();
#endif
    launch_application_from((void *)XIP_BASE + 0x100);
  }
}

void launch_application_from_ram(void)
{
#if ENABLE_DEBUG
  stdio_deinit_all();
#endif
  launch_application_from((void *)(SRAM_BASE + 0x100));
}

#elif PICO_RP2350

#define LOADER "BOOT2350.UF2"

uint8_t __attribute__((aligned(1024))) workarea[4 * 1024];

uintptr_t app_start_offset = 0;
uint32_t app_size          = 0;

void launch_application(void)
{
  stdio_deinit_all();
  rom_chain_image(workarea, sizeof(workarea), (XIP_BASE + app_start_offset), app_size);
}

void launch_application_from_ram(void)
{
  rom_chain_image(workarea, sizeof(workarea), SRAM_BASE, 0x1000);
}

#endif

#define KEY_UP 0xb5
#define KEY_DOWN 0xb6
#define KEY_F1 0x81
#define KEY_F2 0x82
#define KEY_F3 0x83
#define KEY_F4 0x84
#define KEY_F5 0x85
#define KEY_ENTER 0x0A

#if defined(TP_IRQ_PIN)

// Touching the screen during power-on enters the menu. BOOTSEL mode is entered
// with the Pico's own BOOTSEL button, so there is no equivalent of BOOT_UPDATE.
// The XPT2046 only drives PENIRQ while it is powered down with PENIRQ enabled,
// and it keeps whatever mode it was last given across a reset of the Pico. An
// app that leaves its CS floating while it drives the LCD feeds it random
// commands, which can turn PENIRQ off, so put it back into that mode first.
static void touch_enable_penirq(void)
{
  uint8_t cmd[3] = {0xD0, 0, 0};  // X conversion, PD=00 (PENIRQ enabled)

  // Deselect the LCD and touch controller, then the SD card. They stay
  // deselected for the app, which may not drive them itself.
  board_sd_bus_init();
  gpio_init(SD_CS_PIN);
  gpio_put(SD_CS_PIN, 1);
  gpio_set_dir(SD_CS_PIN, GPIO_OUT);

  spi_init(TP_SPI_INST, 1000 * 1000);
  gpio_set_function(SD_SCLK_PIN, GPIO_FUNC_SPI);
  gpio_set_function(SD_MOSI_PIN, GPIO_FUNC_SPI);
  gpio_set_function(SD_MISO_PIN, GPIO_FUNC_SPI);

  gpio_put(TP_CS_PIN, 0);
  spi_write_blocking(TP_SPI_INST, cmd, sizeof(cmd));
  gpio_put(TP_CS_PIN, 1);

  spi_deinit(TP_SPI_INST);
  gpio_set_function(SD_SCLK_PIN, GPIO_FUNC_NULL);
  gpio_set_function(SD_MOSI_PIN, GPIO_FUNC_NULL);
  gpio_set_function(SD_MISO_PIN, GPIO_FUNC_NULL);
}

enum bootmode_e read_bootmode()
{
  touch_enable_penirq();

  // XPT2046 pulls PENIRQ low while the panel is pressed
  gpio_init(TP_IRQ_PIN);
  gpio_pull_up(TP_IRQ_PIN);
  sleep_ms(1);

  int end_time = time_us_32() + 500000; // 0.5s

  while (((int)time_us_32() - end_time) < 0)
  {
    if (!gpio_get(TP_IRQ_PIN))
    {
      return BOOT_SD;
    }
  }

  return BOOT_DEFAULT;
}

#elif defined(DOUBLE_RESET_TIMEOUT_MS) && PICO_RP2350

#include "hardware/structs/powman.h"

// Pressing RUN twice in quick succession enters the menu. A flag is set for
// DOUBLE_RESET_TIMEOUT_MS after reset; a second reset within that time finds
// it still set. On the RP2350 the flag is powman's CHIP_RESET.DOUBLE_TAP,
// made for this (the boot ROM's own double tap to BOOTSEL, which only reads
// it when enabled in OTP): a RUN reset keeps it, a power cycle clears it.
// A flag in RAM did not survive a RUN reset here (Pico 2 on the Olimex).
enum bootmode_e read_bootmode()
{
  if (powman_hw->chip_reset & POWMAN_CHIP_RESET_DOUBLE_TAP_BITS)
  {
    hw_clear_bits(&powman_hw->chip_reset, POWMAN_PASSWORD_BITS | POWMAN_CHIP_RESET_DOUBLE_TAP_BITS);
    return BOOT_SD;
  }

  hw_set_bits(&powman_hw->chip_reset, POWMAN_PASSWORD_BITS | POWMAN_CHIP_RESET_DOUBLE_TAP_BITS);
  sleep_ms(DOUBLE_RESET_TIMEOUT_MS);
  hw_clear_bits(&powman_hw->chip_reset, POWMAN_PASSWORD_BITS | POWMAN_CHIP_RESET_DOUBLE_TAP_BITS);

  return BOOT_DEFAULT;
}

#elif defined(DOUBLE_RESET_TIMEOUT_MS)

// Pressing RUN twice in quick succession enters the menu. RAM keeps its
// contents across a reset by the RUN pin (not across a power cycle), so a flag
// that is set for DOUBLE_RESET_TIMEOUT_MS after reset and is not cleared by the
// startup code tells a second reset within that time from a single one.
#define DOUBLE_RESET_MAGIC 0xd0b1e5e7

static volatile uint32_t __attribute__((section(".uninitialized_data.double_reset"))) double_reset_flag;

enum bootmode_e read_bootmode()
{
  if (double_reset_flag == DOUBLE_RESET_MAGIC)
  {
    double_reset_flag = 0;
    return BOOT_SD;
  }

  double_reset_flag = DOUBLE_RESET_MAGIC;
  sleep_ms(DOUBLE_RESET_TIMEOUT_MS);
  double_reset_flag = 0;

  return BOOT_DEFAULT;
}

#else

enum bootmode_e read_bootmode()
{
  // TODO: if keyboard isn't available, return BOOT_UPDATE
  // so we can just do bootsel without having to turn the picocalc on

  init_i2c_kbd();

  int key;
  int end_time = time_us_32() + 500000; // 0.5s

  while (((int)time_us_32() - end_time) < 0)
  {
    key = read_i2c_kbd();
    switch (key)
    {
      case KEY_UP:
      case KEY_F1:
      case KEY_F5:
        return BOOT_SD;
      case KEY_DOWN:
      case KEY_F3:
        return BOOT_UPDATE;
      default:
        break;
    }
  }

  return BOOT_DEFAULT;
}

#endif

int main()
{
  char *filename = LOADER;

#ifdef ENABLE_DEBUG
  stdio_init_all();
#endif

  // FIXME: check SD card insert?

  enum bootmode_e mode = read_bootmode();

  uint32_t arg;
  if (bl_get_command(&mode, &arg))
  {
    if (mode == BOOT_RAM)
    {
      // Load something other than the UI
      filename = (char*)arg;
    }
  }

#if PICO_RP2350
  if (!bl_app_partition_get_info(workarea, sizeof(workarea), &app_start_offset, &app_size))
  {
    // Can't function without a partition table, so force drop into BOOTSEL
    mode = BOOT_UPDATE;
  }
#endif

  if (mode == BOOT_UPDATE)
  {
    DEBUG_PRINT("Entering BOOTSEL mode\n");
    reset_usb_boot(0, 0);
  }

  // Boot application from flash
  if (mode == BOOT_DEFAULT)
  {
    DEBUG_PRINT("Boot application from flash\n");
    launch_application();
  }

  // Load UI from SD card
  DEBUG_PRINT("Loading UI\n");

  FATFS fs;
  FRESULT fr = FR_NOT_READY;

  // seems to take a couple of attempts from cold start
  for (int retry = 5; retry > 0; retry--)
  {
    fr = pf_mount(&fs);

    if (fr == FR_OK)
    {
      break;
    }

    sleep_ms(500);
  }

  if (fr == FR_OK)
  {
    if (load_application_from_uf2(filename))
    {
      DEBUG_PRINT("Launch UI\n");
      // launch ui app now in ram
      launch_application_from_ram();
    }
  }

  // just fall back to bootsel here on failure until LCD is implemented
  // falling back to the application gave misleading feedback to users
  reset_usb_boot(0, 0);
}
