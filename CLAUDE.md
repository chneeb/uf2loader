# CLAUDE.md

uf2loader is an SD card bootloader for the PicoCalc (RP2040 and RP2350): a
small resident stage in flash loads a menu (a RAM-only UF2) from the SD card,
and the menu installs app UF2s from the card into flash and starts them.

Remotes and branches: `origin` = the user's fork (github.com/chneeb/uf2loader),
upstream is github.com/pelrun/uf2loader. `main` is the PicoCalc line. The board
ports live on `restouch-port` (Waveshare Pico-ResTouch-LCD-2.8) and
`pizero-port` (Waveshare RP2040-PiZero, built on top of `restouch-port`); each
has its own CLAUDE.md. Fixes that aren't board specific are brought to `main`
one by one (cherry-pick or partial apply), not by merging a port branch.

## Layout

```
stage3/          Resident bootloader, 8K max (linker scripts memmap_2040/2350.ld)
  stage3.c       Boot mode (keyboard at power-on), mounts SD, loads BOOTxxxx.UF2 into RAM
  uf2.c          UF2 → RAM loader for the menu
  boot2_custom.S RP2040: boot2 that jumps to stage3 at the top of flash
  partitions.json.in  RP2350: partition table (app partition from 8K to end of flash)
ui/              Menu (BOOT2040.UF2 / BOOT2350.UF2, no_flash RAM image)
  main.c         Init, SD card detect, USB MSC, main loop
  text_directory_ui.c  File list, folders, paging, status bar
  uf2.c          Writes an app UF2 into flash (+ proginfo into its vector table)
  key_event.c    PicoCalc I2C keyboard
  config.h       PicoCalc pins (SD on spi0, LCD on spi1)
  lib/           FatFs, sdmmc SPI driver, usb_msc, binary_info_reader
common/
  bootloader/    proginfo.c: magic + flash_end in the app's vector table, stage3 commands
  lcdspi/        ILI9488 LCD driver
  petit_fatfs/   Petit FatFs + SPI disk driver used by stage3
  i2ckbd/        PicoCalc keyboard
diag/            Diagnostic app
```

## Build

Pico SDK in `~/Source/pico-sdk` (not set in the environment, pass
`PICO_SDK_PATH`). `PICO_BOARD` is global to a configure, so each chip needs its
own build dir:

```bash
PICO_SDK_PATH=~/Source/pico-sdk cmake -S . -B build/pico -DPICO_BOARD=pico
make -C build/pico -j$(nproc)
# Pico 2: -DPICO_BOARD=pico2 and build/pico2
```

Check both `pico` and `pico2` after changes.

Outputs go to `<build dir>/../output/` (`CMAKE_ARCHIVE_OUTPUT_DIRECTORY` in the
top CMakeLists.txt), so `build/pico` and `build/pico2` share `build/output/`;
with `-B build` it is `output/` in the repo. Both are gitignored.
- `bootloader_pico.uf2` / `bootloader_pico2.uf2`: stage3, flash with BOOTSEL.
- `BOOT2040.uf2` / `BOOT2350.uf2`: the menu, goes in the SD card root. stage3
  loads it from the card each time, so testing a menu change only needs the
  file copied to the card, no flashing.
- Apps go in `pico1-apps/` / `pico2-apps/` on the card.

## Rules for changes

- **stage3 has 8K of flash** (`_bootloader_app_size`). Check the size of the
  loadable sections (`arm-none-eabi-objdump -h`) after changes.
- The menu runs entirely from RAM; stage3 runs from flash.
- Menu drawing logic can be tested on the host: compile `ui/text_directory_ui.c`
  with stub headers that record which rows are drawn (fake lcdspi, FatFs and
  keyboard), then feed key presses.

## Menu

- The root folder (`pico1-apps` / `pico2-apps`) starts with `[Current App]`
  (starts the app already in flash). Subfolders start with `..` instead.
  Without the SD card, or in USB drive mode, only `[Current App]` is listed.
- Folders are listed with a trailing `/`; Enter opens them, Backspace or `..`
  goes up, but not above the root folder.
- Pages are 16-entry slices of one list (`ITEMS_PER_PAGE`); Up on the first
  entry wraps to the last page. A full redraw (page change or new directory,
  `update_required`) clears the list area and resets `last_selected_index`.

## Boot flow

1. stage3 reads the keyboard within 0.5 s of reset: Up/F1/F5 → menu,
   Down/F3 → BOOTSEL.
2. A command from the menu (watchdog scratch[0..2], `bl_stage3_command()`) can
   also select the mode, e.g. `BOOT_RAM` with a filename.
3. Default: start the app in flash. Menu: mount SD with Petit FatFs, load
   `BOOTxxxx.UF2` into RAM and jump to it. Failure → BOOTSEL.
4. The menu writes the selected app into flash and starts it with
   `watchdog_reboot(0, 0, 0)`.

## What apps need to know

- **RP2040:** stage3 sits in the top 16K of a 2 MB flash; apps must not write there.
- **RP2350:** the app runs from a partition at 8K that the bootrom maps to
  `0x10000000` via the QMI ATRANS registers. `flash_range_erase/program` take
  physical offsets, so `addr - XIP_BASE` writes 8K too low.
- **Usable flash:** the menu stores magic `0xe98cc638` and the end address of
  the app area in an unused vector table slot of the installed app:
  `XIP_BASE+0x110`/`+0x114` on RP2040, `XIP_BASE+0x20`/`+0x24` on RP2350.
- **Watchdog:** apps are started with `watchdog_reboot(0, 0, 0)`, which
  `watchdog_caused_reboot()` reports as true. Apps that use a watchdog reboot as
  their own signal should check `watchdog_enable_caused_reboot()` instead.

## ESP32 / ESP32-S3

uf2loader doesn't port to the ESP32: it depends on the RP2040 boot2 and the
RP2350 partition table/ATRANS mapping, loading the menu into RAM, UF2 blocks,
watchdog scratch registers and the app's vector table. On the ESP32 the same
job is done with ESP-IDF's partition table and OTA API (menu in `factory`,
apps written to `ota_0`, `esp_ota_set_boot_partition()`).

Use **Launcher** (github.com/bmorcelli/Launcher, MIT) for that: actively
maintained (3.0.0 in Nov 2026), ESP32/S2/S3/C3/C5/C6/P4, installs `.bin` from
SD or over the network, a new board needs two files under `boards/`.
M5Stack-SD-Updater is unmaintained (last release Oct 2023). Only the menu
logic of `ui/text_directory_ui.c` would be worth reusing.

## Open items

- After `..` or Backspace the cursor goes to the top of the parent folder;
  it should land on the folder that was just left.
- RP2040 boards with more than 2 MB: stage3 is placed for 2 MB
  (`BOOTLOADER_START=0x101fc000`, `_flash_size = 2m`) while `stage3/uf2.c` sets
  the app's flash end from `PICO_FLASH_SIZE_BYTES`. The fix is the stage3
  CMake/linker part of `11b8dba` on `pizero-port` (not its double-reset code).
- Possibly take `UF2LOADER_USB_MSC` (`4a30e4e` on `restouch-port`), a build
  option to turn off USB drive mode.
- `ui_clear_directory_list()` clears `entries[entry_count]` in its loop instead
  of `entries[i]` (harmless, the list is reloaded afterwards).
