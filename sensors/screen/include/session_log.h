#ifndef SCREEN_SESSION_LOG_H
#define SCREEN_SESSION_LOG_H

#include <stdint.h>

/* One JSON file per recording on the microSD card. The file opens with the
   first sample and closes when reading stops, ready for the dashboard to pull. */
void session_log_begin();
void session_log_sample(uint32_t t_ms, int32_t raw, float angle, float ax, float ay, float az, float gx, float gy, float gz, int power_w);
void session_log_stop();
void session_log_poll();

#endif
