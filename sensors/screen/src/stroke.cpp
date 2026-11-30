#include "stroke.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

/* The screen turns one raw oarlock sample into the stroke.

   Gate force is the strain reading. Unloaded counts sit at the high end
   of the range (near zero after a tare, near -347000 on an absolute
   bridge) and the drive pulls them more negative. Handle power is that
   force times how fast the handle is moving. Handle speed is the
   encoder's angular velocity times the inboard. An accelerometer cannot
   supply that speed: a small offset integrates into a runaway, so watts
   are not boat-speed times force.

   The IMU is fixed to the oar, so it yaws with the oar angle and it sits
   a few centimetres outboard of the pin. Its reading is specific force
   in the oar's axes, plus the centripetal and tangential acceleration of
   that offset. Boat acceleration is what remains after the sample is
   turned back into the boat frame, gravity is removed, and that rotation
   about the pin is subtracted. Oar slip is the angle from the catch
   until this forward acceleration turns from the catch check to the
   drive. Stroke rate comes from the encoder's catch-to-catch interval,
   and from the same check when the encoder is not moving. */

namespace
{
const float INBOARD_M = 1.15f;
const float OUTBOARD_M = 2.62f;
const float LEVER_M = (INBOARD_M * OUTBOARD_M) / (INBOARD_M + OUTBOARD_M);
const float COUNTS_PER_N = 1000.0f;
const float G = 9.80665f;
const float DEG = 0.01745329252f;
/* The chip is mounted on the oar, this far from the pin toward the blade. */
const float IMU_FROM_PIN_M = 0.035f;
const int CURVE_CAP = 64;
const int HIST = 10;
const int ACCEL_CAP = 240;

enum Phase
{
  SEEK = 0,
  DRIVE,
  RECOVER
};

struct Hist
{
  uint32_t ms;
  float unwrapped;
  float sensor;
  float force;
  float accel;
};

Hist hist[HIST];
int hist_count = 0;
int hist_i = 0;

StrokePoint shown[CURVE_CAP];
StrokePoint build[CURVE_CAP];
float build_travel[CURVE_CAP];
int shown_n = 0;
int build_n = 0;

Phase phase = SEEK;
bool have_stroke = false;
bool have_finish = false;
bool baseline_set = false;
bool encoder_alive = true;
bool slip_seen = false;
bool slip_latched = false;

float baseline = 0.0f;
float prev_sensor = 0.0f;
float unwrapped = 0.0f;
float omega = 0.0f;
int omega_sign = 0;
bool have_angle = false;
uint32_t prev_ms = 0;

float pitch = 0.0f;
float roll = 0.0f;
float surge_bias = 0.0f;
float latest_accel = 0.0f;
bool have_rate = false;
float prev_rate_x = 0.0f;
float prev_rate_y = 0.0f;
float prev_rate_z = 0.0f;

struct AccelMark
{
  uint32_t ms;
  float mps2;
};

AccelMark accel_ring[ACCEL_CAP];
int accel_count = 0;
int accel_next = 0;

void cross(float ax, float ay, float az, float bx, float by, float bz, float *x, float *y, float *z)
{
  *x = ay * bz - az * by;
  *y = az * bx - ax * bz;
  *z = ax * by - ay * bx;
}

/* θ is degrees from square. The shaft points to port at square and swings
   toward the stern as θ grows. Sensor X is along the shaft, toward the blade. */
void oar_axes(float theta_deg, float *shaft_x, float *shaft_y, float *side_x, float *side_y)
{
  const float t = theta_deg * DEG;
  const float s = std::sin(t);
  const float c = std::cos(t);
  *shaft_x = -s;
  *shaft_y = c;
  *side_x = -c;
  *side_y = -s;
}

float boat_forward(float dt, float theta_deg, float ax, float ay, float az, float gx, float gy, float gz)
{
  float shaft_x = 0.0f;
  float shaft_y = 0.0f;
  float side_x = 0.0f;
  float side_y = 0.0f;
  oar_axes(theta_deg, &shaft_x, &shaft_y, &side_x, &side_y);

  const float fbx = ax * shaft_x + ay * side_x;
  const float fby = ax * shaft_y + ay * side_y;
  const float fbz = az;
  const float rate_x = (gx * shaft_x + gy * side_x) * DEG;
  const float rate_y = (gx * shaft_y + gy * side_y) * DEG;
  const float rate_z = gz * DEG;

  pitch += (rate_y / DEG) * dt;
  roll += (rate_x / DEG) * dt;
  const float leak = 1.0f - 0.15f * dt;
  pitch *= leak;
  roll *= leak;
  const float mag = std::sqrt(ax * ax + ay * ay + az * az);
  const float horiz = std::sqrt(fbx * fbx + fby * fby);
  if (mag > 0.92f && mag < 1.08f && horiz < 0.05f)
  {
    pitch += 0.08f * (std::atan2(fbx, fbz) / DEG - pitch);
    roll += 0.08f * (std::atan2(fby, fbz) / DEG - roll);
  }

  const float surge_g = fbx - std::sin(pitch * DEG);
  float rot_x = 0.0f;
  if (have_rate && dt > 0.0f && dt < 0.2f)
  {
    const float alphax = (rate_x - prev_rate_x) / dt;
    const float alphay = (rate_y - prev_rate_y) / dt;
    const float alphaz = (rate_z - prev_rate_z) / dt;
    const float rx = IMU_FROM_PIN_M * shaft_x;
    const float ry = IMU_FROM_PIN_M * shaft_y;
    float tx = 0.0f;
    float ty = 0.0f;
    float tz = 0.0f;
    cross(rate_x, rate_y, rate_z, rx, ry, 0.0f, &tx, &ty, &tz);
    float cx = 0.0f;
    float cy = 0.0f;
    float cz = 0.0f;
    cross(rate_x, rate_y, rate_z, tx, ty, tz, &cx, &cy, &cz);
    float ax_ = 0.0f;
    float ay_ = 0.0f;
    float az_ = 0.0f;
    cross(alphax, alphay, alphaz, rx, ry, 0.0f, &ax_, &ay_, &az_);
    rot_x = cx + ax_;
  }
  prev_rate_x = rate_x;
  prev_rate_y = rate_y;
  prev_rate_z = rate_z;
  have_rate = true;

  const float forward = surge_g * G - rot_x;
  surge_bias += (forward - surge_bias) * (dt / 15.0f);
  return forward - surge_bias;
}

void accel_store(uint32_t ms, float mps2)
{
  accel_ring[accel_next].ms = ms;
  accel_ring[accel_next].mps2 = mps2;
  accel_next = (accel_next + 1) % ACCEL_CAP;
  if (accel_count < ACCEL_CAP)
  {
    accel_count++;
  }
}

float arc_span = 94.0f;
float catch_unwrapped = 0.0f;
float catch_deg = 0.0f;
float finish_deg = 0.0f;
uint32_t catch_ms = 0;
uint32_t finish_ms = 0;
uint32_t prev_catch_ms = 0;
float work = 0.0f;
float peak_force = 0.0f;
float oar_peak = 0.0f;
float slip_build = 0.0f;
float watt_smooth = 0.0f;
float full_period = 0.0f;
float published_work = 0.0f;
bool published = false;

int power_w = 0;
int spm_shown = -1;
float oar_shown = 0.0f;
float slip_shown = 0.0f;
float drive_shown = 0.0f;
float recovery_shown = -1.0f;

float span_min = 0.0f;
float span_max = 0.0f;
uint32_t span_t0 = 0;

uint32_t prev_imu_catch = 0;
bool imu_trough = false;

void remember(uint32_t ms, float wrapped, float force, float accel)
{
  hist[hist_i].ms = ms;
  hist[hist_i].unwrapped = unwrapped;
  hist[hist_i].sensor = wrapped;
  hist[hist_i].force = force;
  hist[hist_i].accel = accel;
  hist_i = (hist_i + 1) % HIST;
  if (hist_count < HIST)
  {
    hist_count++;
  }
}

const Hist *extreme(bool lowest)
{
  const Hist *best = nullptr;
  for (int age = 0; age < hist_count; age++)
  {
    const int index = (hist_i - 1 - age + HIST * 2) % HIST;
    const Hist *item = &hist[index];
    if (best == nullptr || (lowest ? item->unwrapped < best->unwrapped : item->unwrapped > best->unwrapped))
    {
      best = item;
    }
  }
  return best;
}

void copy_shown()
{
  shown_n = build_n;
  if (shown_n > CURVE_CAP)
  {
    shown_n = CURVE_CAP;
  }
  if (shown_n > 0)
  {
    std::memcpy(shown, build, sizeof(StrokePoint) * static_cast<size_t>(shown_n));
  }
}

void append_point(float travel, float force, float watts, float accel)
{
  float pos = arc_span > 1.0f ? travel / arc_span : 0.0f;
  if (pos < 0.0f)
  {
    pos = 0.0f;
  }
  if (pos > 1.0f)
  {
    pos = 1.0f;
  }
  if (build_n >= CURVE_CAP)
  {
    build[CURVE_CAP - 1].position = pos;
    build[CURVE_CAP - 1].force_n = force;
    build[CURVE_CAP - 1].watts = watts;
    build[CURVE_CAP - 1].accel_mps2 = accel;
    build_travel[CURVE_CAP - 1] = travel;
    return;
  }
  build[build_n].position = pos;
  build[build_n].force_n = force;
  build[build_n].watts = watts;
  build[build_n].accel_mps2 = accel;
  build_travel[build_n] = travel;
  build_n++;
  if (build_n >= 2)
  {
    copy_shown();
  }
}

void begin_drive(uint32_t ms)
{
  const Hist *at = extreme(true);
  catch_unwrapped = at != nullptr ? at->unwrapped : unwrapped;
  catch_deg = at != nullptr ? at->sensor : prev_sensor;
  catch_ms = at != nullptr ? at->ms : ms;
  if (prev_catch_ms != 0)
  {
    const float interval = static_cast<float>(catch_ms - prev_catch_ms) / 1000.0f;
    if (interval > 0.8f && interval < 8.0f)
    {
      full_period = interval;
      const float rate = 60.0f / interval;
      spm_shown = spm_shown < 0 ? static_cast<int>(std::lround(rate)) : static_cast<int>(std::lround(spm_shown * 0.5f + rate * 0.5f));
      if (published)
      {
        power_w = static_cast<int>(std::lround(published_work / full_period));
        published = false;
      }
    }
  }
  if (have_finish && catch_ms > finish_ms)
  {
    const float recovery = static_cast<float>(catch_ms - finish_ms) / 1000.0f;
    if (recovery > 0.2f && recovery < 8.0f)
    {
      recovery_shown = recovery;
    }
  }
  prev_catch_ms = catch_ms;
  phase = DRIVE;
  build_n = 0;
  work = 0.0f;
  peak_force = 0.0f;
  oar_peak = 0.0f;
  slip_build = 0.0f;
  slip_seen = false;
  slip_latched = false;
  watt_smooth = 0.0f;
  append_point(0.0f, at != nullptr ? at->force : 0.0f, 0.0f, at != nullptr ? at->accel : latest_accel);
}

void end_drive(uint32_t ms)
{
  const Hist *at = extreme(false);
  const float finish_unwrapped = at != nullptr ? at->unwrapped : unwrapped;
  const uint32_t finish_at = at != nullptr ? at->ms : ms;
  const float arc = finish_unwrapped - catch_unwrapped;
  const float drive_s = finish_at > catch_ms ? static_cast<float>(finish_at - catch_ms) / 1000.0f : 0.0f;
  phase = SEEK;
  if (arc < 25.0f || drive_s < 0.25f || peak_force < 80.0f || build_n < 3)
  {
    build_n = 0;
    return;
  }
  finish_deg = at != nullptr ? at->sensor : prev_sensor;
  finish_ms = finish_at;
  have_finish = true;
  if (!slip_latched)
  {
    const float gate = peak_force * 0.30f;
    slip_build = arc;
    for (int i = 0; i < build_n; i++)
    {
      if (build[i].force_n >= gate)
      {
        slip_build = build_travel[i];
        break;
      }
    }
  }
  if (slip_build < 0.0f)
  {
    slip_build = 0.0f;
  }
  if (arc > 30.0f && arc < 160.0f)
  {
    arc_span = arc;
  }
  const float period = full_period > 0.8f ? full_period : drive_s * 3.0f;
  power_w = static_cast<int>(std::lround(work / period));
  if (power_w < 0)
  {
    power_w = 0;
  }
  published_work = work;
  published = true;
  oar_shown = oar_peak;
  slip_shown = slip_build;
  drive_shown = drive_s;
  catch_deg = catch_deg;
  have_stroke = true;
  copy_shown();
}

void note_imu_catch(uint32_t ms)
{
  if (prev_imu_catch != 0)
  {
    const float interval = static_cast<float>(ms - prev_imu_catch) / 1000.0f;
    if (interval > 0.8f && interval < 8.0f)
    {
      spm_shown = static_cast<int>(std::lround(60.0f / interval));
    }
  }
  prev_imu_catch = ms;
}

int append_json(char *dst, size_t cap, int used, const char *fmt, ...)
{
  if (used < 0 || static_cast<size_t>(used) >= cap)
  {
    return -1;
  }
  va_list args;
  va_start(args, fmt);
  const int wrote = std::vsnprintf(dst + used, cap - static_cast<size_t>(used), fmt, args);
  va_end(args);
  if (wrote < 0 || static_cast<size_t>(used) + static_cast<size_t>(wrote) >= cap)
  {
    return -1;
  }
  return used + wrote;
}
}  // namespace

void stroke_push(uint32_t ms, int32_t raw, float angle_deg, float ax, float ay, float az, float gx, float gy, float gz)
{
  float dt = 0.05f;
  if (prev_ms != 0 && ms > prev_ms)
  {
    dt = static_cast<float>(ms - prev_ms) / 1000.0f;
  }
  prev_ms = ms;
  if (dt > 0.4f)
  {
    phase = SEEK;
    omega = 0.0f;
    omega_sign = 0;
    have_angle = false;
    have_rate = false;
    dt = 0.05f;
  }

  const float sample = static_cast<float>(raw);
  if (!baseline_set)
  {
    baseline = sample;
    baseline_set = true;
  }
  else if (sample > baseline)
  {
    baseline += (sample - baseline) * 0.35f;
  }
  else
  {
    baseline += (sample - baseline) * 0.0008f;
  }
  float force = (baseline - sample) / COUNTS_PER_N;
  if (force < 20.0f)
  {
    force = 0.0f;
  }

  float sensor = angle_deg;
  if (!have_angle)
  {
    prev_sensor = sensor;
    unwrapped = sensor;
    have_angle = true;
  }
  float delta = sensor - prev_sensor;
  if (delta > 180.0f)
  {
    delta -= 360.0f;
  }
  else if (delta < -180.0f)
  {
    delta += 360.0f;
  }
  if (std::fabs(delta) > 40.0f)
  {
    delta = 0.0f;
    omega = 0.0f;
  }
  prev_sensor = sensor;
  unwrapped += delta;
  const float instant = delta / dt;
  omega += (instant - omega) * 0.45f;

  latest_accel = boat_forward(dt, sensor, ax, ay, az, gx, gy, gz);
  accel_store(ms, latest_accel);
  remember(ms, sensor, force, latest_accel);

  if (span_t0 == 0)
  {
    span_t0 = ms;
    span_min = unwrapped;
    span_max = unwrapped;
  }
  if (unwrapped < span_min)
  {
    span_min = unwrapped;
  }
  if (unwrapped > span_max)
  {
    span_max = unwrapped;
  }
  if (ms - span_t0 >= 1500)
  {
    encoder_alive = span_max - span_min > 12.0f;
    span_t0 = ms;
    span_min = unwrapped;
    span_max = unwrapped;
  }

  int next = omega_sign;
  if (omega > 12.0f)
  {
    next = 1;
  }
  else if (omega < -12.0f)
  {
    next = -1;
  }
  if (next > 0 && omega_sign <= 0 && phase != DRIVE)
  {
    if (phase == SEEK || ms - finish_ms >= 280)
    {
      begin_drive(ms);
    }
  }
  if (next < 0 && phase == DRIVE)
  {
    const float arc = unwrapped - catch_unwrapped;
    if (arc >= 25.0f && ms - catch_ms >= 250)
    {
      end_drive(ms);
    }
    else if (omega < -40.0f && arc < 25.0f)
    {
      phase = SEEK;
      build_n = 0;
    }
    else
    {
      next = 1;
    }
  }
  omega_sign = next;

  if (phase == DRIVE)
  {
    const float travel = unwrapped - catch_unwrapped;
    const bool forward = build_n == 0 || travel > build_travel[build_n - 1];
    /* Work uses the angle change itself. The smoothed rate is only for
       finding the catch and the finish; folding it into the integral
       drops the front of the drive. */
    float watts = force * LEVER_M * instant * DEG;
    if (watts < 0.0f)
    {
      watts = 0.0f;
    }
    if (travel >= 0.0f)
    {
      work += watts * dt;
    }
    if (forward && travel >= 0.0f)
    {
      if (force > peak_force)
      {
        peak_force = force;
      }
      const float handle = std::fabs(instant * DEG) * INBOARD_M;
      if (handle > oar_peak)
      {
        oar_peak = handle;
      }
      if (!slip_latched)
      {
        if (latest_accel < -1.0f)
        {
          slip_seen = true;
        }
        if (slip_seen && latest_accel >= 0.0f)
        {
          slip_build = travel;
          slip_latched = true;
        }
      }
      watt_smooth += (watts - watt_smooth) * 0.55f;
      append_point(travel, force, watt_smooth, latest_accel);
    }
  }

  if (!encoder_alive)
  {
    if (latest_accel < -1.2f)
    {
      imu_trough = true;
    }
    else if (imu_trough && latest_accel >= 0.0f)
    {
      imu_trough = false;
      note_imu_catch(ms);
    }
  }
}

int stroke_accel(uint32_t now, uint32_t window_ms, AccelSample *out, int cap)
{
  if (out == nullptr || cap <= 0 || accel_count == 0)
  {
    return 0;
  }
  const int start = (accel_next - accel_count + ACCEL_CAP) % ACCEL_CAP;
  int wrote = 0;
  for (int n = 0; n < accel_count && wrote < cap; n++)
  {
    const AccelMark &item = accel_ring[(start + n) % ACCEL_CAP];
    const uint32_t age = now - item.ms;
    if (age > window_ms)
    {
      continue;
    }
    out[wrote].age_ms = age;
    out[wrote].mps2 = item.mps2;
    wrote++;
  }
  return wrote;
}

const StrokeMetrics &stroke_metrics()
{
  static StrokeMetrics metrics;
  metrics.have_stroke = have_stroke;
  metrics.power_w = power_w;
  metrics.catch_deg = catch_deg;
  metrics.finish_deg = finish_deg;
  metrics.spm = spm_shown;
  metrics.oar_mps = oar_shown;
  metrics.slip_deg = slip_shown;
  metrics.drive_s = drive_shown;
  metrics.recovery_s = recovery_shown;
  metrics.accel_mps2 = latest_accel;
  metrics.curve = shown;
  metrics.curve_count = shown_n;
  return metrics;
}

int stroke_json(char *dst, size_t cap)
{
  const bool ready = shown_n >= 2;
  int used = append_json(
      dst,
      cap,
      0,
      "{\"ready\":%s,\"settled\":%s,\"power\":%d,\"catch\":%.1f,\"finish\":%.1f,\"spm\":%d,\"speed\":%.2f,\"slip\":%.1f,\"drive\":%.2f,\"recovery\":%.2f,\"accel\":%.2f,\"points\":[",
      ready ? "true" : "false",
      have_stroke ? "true" : "false",
      power_w,
      static_cast<double>(catch_deg),
      static_cast<double>(finish_deg),
      spm_shown,
      static_cast<double>(oar_shown),
      static_cast<double>(slip_shown),
      static_cast<double>(drive_shown),
      static_cast<double>(recovery_shown),
      static_cast<double>(latest_accel));
  for (int i = 0; i < shown_n; i++)
  {
    used = append_json(
        dst,
        cap,
        used,
        "%s[%.1f,%.0f]",
        i == 0 ? "" : ",",
        static_cast<double>(shown[i].position * 100.0f),
        static_cast<double>(shown[i].force_n));
  }
  used = append_json(dst, cap, used, "]}");
  if (used < 0)
  {
    std::snprintf(dst, cap, "{\"ready\":false,\"settled\":false,\"points\":[]}");
    return static_cast<int>(std::strlen(dst));
  }
  return used;
}
