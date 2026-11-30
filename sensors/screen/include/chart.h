#ifndef SCREEN_CHART_H
#define SCREEN_CHART_H

#include <stdint.h>

bool chart_begin();
void chart_push_at(uint32_t ms, int32_t value);
void chart_draw();
void chart_freeze();

struct ChartSample
{
  uint32_t age_ms;
  int32_t value;
};

size_t chart_take(uint32_t now, uint32_t window_ms, ChartSample *out, size_t cap);

#if defined(SCREEN_SIM)
/* Packed BGR888, width * height * 3 bytes, top row first. */
bool chart_copy_bgr(uint8_t *dst);
#endif

#endif
