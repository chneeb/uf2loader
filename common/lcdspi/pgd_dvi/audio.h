// PicoGameDos - HDMI audio on the DVI board (hdmi.c).
#pragma once
#include <stdint.h>

void audio_init(void);                              // nothing to start: lcd_init sets the packets up
uint32_t audio_space(void);
extern volatile uint32_t audio_dry;                 // output samples the stream had none for (underruns)
void audio_write(const int16_t *samples, uint32_t n);
void audio_tone(uint32_t freq_hz);                  // square wave (the PC speaker) mixed into the stream; 0 = off
