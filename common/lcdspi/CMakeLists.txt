# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)

project(lcdspi
        VERSION 0.0.1
        DESCRIPTION "lcdspi for picocalc"
        )

add_library(lcdspi INTERFACE)

if (UF2LOADER_BOARD STREQUAL "pizero")
  # HDMI from a framebuffer instead of an SPI panel, libdvi comes from ui/lib/PicoDVI
  target_sources(lcdspi INTERFACE
          lcddvi.c
          )

  target_link_libraries(lcdspi INTERFACE pico_stdlib pico_multicore hardware_spi hardware_vreg
                        libdvi board_config)
elseif (UF2LOADER_BOARD STREQUAL "dvi" OR UF2LOADER_BOARD STREQUAL "olimex")
  # The same framebuffer drawing, sent out by HSTX on the RP2350
  target_sources(lcdspi INTERFACE
          lcddvi.c
          lcdhstx.c
          pgd_dvi/lcd.c
          pgd_dvi/hdmi.c
          )

  # 252 MHz (1.20 V, HSTX from clk_sys / 2), or PicoGameDos' 384 (1.35 V,
  # HSTX from the USB PLL). On the Olimex a wireless keyboard receiver only
  # worked at 252.
  set(UF2LOADER_HSTX_MHZ "252" CACHE STRING "DVI/Olimex menu: system clock in MHz (252 or 384)")
  target_compile_definitions(lcdspi INTERFACE PGD_SYS_CLK_MHZ=${UF2LOADER_HSTX_MHZ})

  target_link_libraries(lcdspi INTERFACE pico_stdlib pico_multicore hardware_spi hardware_vreg
                        hardware_dma hardware_clocks hardware_pll hardware_resets board_config)

  option(UF2LOADER_HSTX_TEST "Colour bars for 10 s at start, LED blinks from the HDMI interrupt" OFF)
  if (UF2LOADER_HSTX_TEST)
    target_compile_definitions(lcdspi INTERFACE HSTX_TEST=1)
  endif()
else()
  target_sources(lcdspi INTERFACE
          lcdspi.c
          )

  target_link_libraries(lcdspi INTERFACE  pico_stdlib hardware_spi board_config)
endif()

target_include_directories(lcdspi INTERFACE ${CMAKE_CURRENT_LIST_DIR})