# PicoGameDos' DVI/HDMI driver

`lcd.c`, `lcd.h`, `hdmi.c`, `hdmi.h` and `audio.h` are PicoGameDos'
`boards/dvi/` (github.com/chneeb/PicoGameDos, same author, MIT), which works
on the DVI board and the Olimex RP2040-PICO-PC. Copied from PicoGameDos
b07816a with these changes only:

- `lcd_init` is `pgd_lcd_init` (the menu's lcdspi API has its own `lcd_init`).
- `hdmi.c`'s audio ring is in main RAM, not scratch X: stage3 loads the menu
  as one block below the scratch banks.

`board.h` and `plat.h` are uf2loader's stand-ins for PicoGameDos' headers.
`../lcdhstx.c` sets the clock and voltage and feeds the menu's framebuffer
through the driver's VGA path (8-bit indices through a 256-entry DAC).
