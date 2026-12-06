// uf2loader: what PicoGameDos' display driver takes from its plat.h. The
// menu's 320x240 framebuffer fills the 640x480 picture (no border).
#pragma once
#define PLAT_SCREEN_W 320
#define PLAT_SCREEN_H 240
#define PLAT_AUDIO_RATE 22050   // hdmi.c: the (silent) audio stream
