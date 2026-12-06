// uf2loader: PicoGameDos' boards/dvi/board.h for its display driver (lcd.c,
// hdmi.c): the HSTX pins come from boards/dvi.h.
#pragma once
#include "board_config.h"

#ifndef PGD_SYS_CLK_MHZ
#error "PGD_SYS_CLK_MHZ must be set (common/lcdspi/CMakeLists.txt)"
#endif
