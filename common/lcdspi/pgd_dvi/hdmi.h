// HDMI data islands for the DVI board's scan-out (hdmi.c): audio.h's
// driver plus the packets lcd.c puts in the blanking.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define HDMI_ISLAND_WORDS 36   // 2 guard, 32 packet pixels, 2 guard (HSTX raw words)

void hdmi_init(void);                      // before the display starts
int hdmi_due(uint32_t line, bool send);    // scan-out interrupt, once per line: its packet, or -1
void hdmi_island(int due, uint32_t *out);  // core 1, low-priority interrupt: that packet into out
