#ifndef SCREEN_STROKE_H
#define SCREEN_STROKE_H

#include <stddef.h>
#include <stdint.h>

/* One sample of the current drive. position runs from 0 at the catch
   to 1 at the finish. */
struct StrokePoint
{
  float position;
  float force_n;
  float watts;
  float accel_mps2;
};

struct StrokeMetrics
{
  bool have_stroke;
  int power_w;
  float catch_deg;
  float finish_deg;
  int spm;
  float oar_mps;
  float slip_deg;
  float drive_s;
  float recovery_s;
  float accel_mps2;
  const StrokePoint *curve;
  int curve_count;
};

/* raw is strain-gauge counts. Angle is degrees from square. The IMU axes
   rotate with the oar: acceleration is specific force in g, gyroscope is
   degrees/second, both in the oar frame. */
void stroke_push(uint32_t ms, int32_t raw, float angle_deg, float ax, float ay, float az, float gx, float gy, float gz);

const StrokeMetrics &stroke_metrics();

struct AccelSample
{
  uint32_t age_ms;
  float mps2;
};

/* Newest boat acceleration, oldest first, within window_ms of now. */
int stroke_accel(uint32_t now, uint32_t window_ms, AccelSample *out, int cap);

/* The curve the screen is drawing, for the dashboard force curve. */
int stroke_json(char *dst, size_t cap);

#endif
