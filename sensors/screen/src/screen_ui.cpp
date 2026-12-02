#include <Arduino.h>
#include <cmath>
#include <cstdio>
#include <cstring>

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "chart.h"
#include "config.h"
#include "screen_ui.h"
#include "session_log.h"
#include "stroke.h"

#if defined(SCREEN_SIM)
#include "sim_io.h"
#else
#include <Preferences.h>
#include <Wire.h>
#include "screen_link.h"
#include "screen_server.h"
#endif

/* Freenove 4.0 inch landscape. The sprite is 480x320, which is what the
   glass shows after rotation and what the browser copies. */

class LGFX : public lgfx::LGFX_Device
{
#if defined(SCREEN_SIM)
  struct HostPanel : public lgfx::Panel_NULL
  {
    bool init(bool) override { return true; }
  } _panel_instance;

public:
  LGFX(void)
  {
    auto cfg = _panel_instance.config();
    cfg.memory_width = SCREEN_WIDTH;
    cfg.memory_height = SCREEN_HEIGHT;
    cfg.panel_width = SCREEN_WIDTH;
    cfg.panel_height = SCREEN_HEIGHT;
    _panel_instance.config(cfg);
    setPanel(&_panel_instance);
  }
#else
  lgfx::Bus_SPI _bus_instance;
  lgfx::Panel_ST7796 _panel_instance;

public:
  LGFX(void)
  {
    {
      auto cfg = _bus_instance.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = 12;
      cfg.pin_mosi = 11;
      cfg.pin_miso = 13;
      cfg.pin_dc = 46;
      _bus_instance.config(cfg);
      _panel_instance.setBus(&_bus_instance);
    }
    {
      auto cfg = _panel_instance.config();
      cfg.pin_cs = 10;
      cfg.pin_rst = -1;
      cfg.pin_busy = -1;
      cfg.memory_width = 320;
      cfg.memory_height = 480;
      cfg.panel_width = 320;
      cfg.panel_height = 480;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = true;
      cfg.invert = true;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = true;
      _panel_instance.config(cfg);
    }
    setPanel(&_panel_instance);
  }
#endif
};

static LGFX lcd;
static lgfx::LGFX_Sprite canvas(&lcd);

static const uint16_t PAPER = 0xFFDF;
static const uint16_t INK = 0x0000;
static const uint16_t HAIR = 0xC618;
static const uint16_t GREEN = 0x07E0;
static const uint16_t RED = 0xF800;
static const uint16_t WHITE = 0xFFFF;

static const int TOP_H = 16;
static const int BAT_H = 10;
static const int SPLIT = (SCREEN_WIDTH * 65) / 100;
static const int PAGE_HISTORY = 0;
static const int PAGE_HOME = 1;
static const int PAGE_SETTINGS = 2;
static const int PAGE_STRAIN = 3;
static const int PAGE_COUNT = 4;

enum Metric
{
  METRIC_POWER = 0,
  METRIC_CATCH,
  METRIC_SPM,
  METRIC_SPEED,
  METRIC_SLIP,
  METRIC_STROKES,
  METRIC_WORKOUT,
  METRIC_DRIVE,
  METRIC_CONSISTENCY,
  METRIC_COUNT
};

static int page = PAGE_HOME;
static int graph_mode = 2;
static int slot_metric[3] = {METRIC_POWER, METRIC_CATCH, METRIC_SPM};
static bool link_on = false;
static int battery_pct = 100;
static bool battery_charging = false;
static bool hour12 = false;
static bool paired = false;
static bool unpair_pending = false;
static const int LABEL_CAP = 81;
static int paired_seat = 0;
static char paired_boat[LABEL_CAP] = "";
static char paired_team[LABEL_CAP] = "";
static int brightness_level = 1;
static bool auto_sleep = true;
static bool panel_off = false;
static bool powered_off = false;
static bool swallow_touch = false;
static uint32_t last_touch_ms = 0;
static uint32_t last_sample_ms = 0;
static float strain_angle = 0.0f;
static bool strain_angle_known = false;
static const uint32_t SLEEP_AFTER_MS = 60000;
static const int BUTTON_X = 12;
static const int BUTTON_H = 42;
static const int BUTTON_Y = SCREEN_HEIGHT - 8 - BUTTON_H;
static const int RECORD_W = SCREEN_WIDTH - BUTTON_X * 2;
static char device_id[9] = "--------";
static char device_label[12] = "---- ----";
static const int OARLOCK_MAX = 5;
static const int OARLOCK_Y = 72;
static const int OARLOCK_H = 36;
static ScreenOarlock oarlocks[OARLOCK_MAX];
static int oarlock_count = 0;
static int oarlock_choice = -1;
static bool ready = false;
static bool dirty = true;
static bool live_dirty = false;
static const uint32_t GRAPH_FRAME_MS = 80;
static const uint32_t RECORD_HOLD_MS = 700;

enum RecordState
{
  REC_IDLE = 0,
  REC_RUN = 1,
  REC_PAUSE = 2
};

static int rec_state = REC_IDLE;
static bool record_arm = false;
static bool record_fired = false;
static uint32_t record_ms = 0;

static bool clock_set = false;
static int clock_hour = 0;
static int clock_minute = 0;
static int clock_second = 0;
static uint32_t clock_mark = 0;

static bool touching = false;
static int touch_x = 0;
static int touch_y = 0;
static int origin_x = 0;
static int origin_y = 0;
static int slide_x = 0;
static int pan_px = -SCREEN_WIDTH;
static SessionEntry history_rows[SESSION_LIST_MAX];
static SessionStore history_store = {};
static int history_count = 0;
static uint32_t history_rev = 0;
static int history_shift = 0;
static int history_grab = 0;
static bool history_scroll_arm = false;
static char history_pick[56] = "";
static const int CARD_X = 10;
static const int CARD_W = SCREEN_WIDTH - 20;
static const int STORE_VALUE_Y = 30;
static const int DEVICE_Y = 82;
static const int DEVICE_H = 46;
static const int LIST_Y = 134;
static const int LIST_BOTTOM = BUTTON_Y - 8;
static const int ROW_TOP = 154;
static const int ROW_H = 30;
static bool drag_page = false;
static bool drag_other = false;
static int grab_pan = 0;
static int vel_x = 0;
static int vel_mark_x = 0;
static uint32_t vel_mark_ms = 0;
static bool animating = false;
static int anim_from = 0;
static int anim_to = 0;
static int anim_page = 0;
static uint32_t anim_start = 0;

static void clock_now(int *hour, int *minute)
{
#if defined(SCREEN_SIM)
  sim_clock(hour, minute);
#else
  if (!clock_set)
  {
    *hour = -1;
    *minute = -1;
    return;
  }
  const uint32_t elapsed = (millis() - clock_mark) / 1000UL;
  int total = clock_hour * 3600 + clock_minute * 60 + clock_second + static_cast<int>(elapsed);
  total %= 24 * 3600;
  if (total < 0)
  {
    total += 24 * 3600;
  }
  *hour = total / 3600;
  *minute = (total % 3600) / 60;
#endif
}

void screen_set_clock(int hour, int minute, int second)
{
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
  {
    return;
  }
  int shown_hour = -1;
  int shown_minute = -1;
  if (clock_set)
  {
    clock_now(&shown_hour, &shown_minute);
  }
  clock_hour = hour;
  clock_minute = minute;
  clock_second = second;
  clock_mark = millis();
  clock_set = true;
  int next_hour = 0;
  int next_minute = 0;
  clock_now(&next_hour, &next_minute);
  if (next_hour != shown_hour || next_minute != shown_minute)
  {
    dirty = true;
  }
}

bool screen_clock_is_set()
{
  return clock_set;
}

static void metric_text(int which, char *value, size_t value_n, const char **label)
{
  const StrokeMetrics &stroke = stroke_metrics();
  const uint32_t sec = millis() / 1000UL;
  const int strokes = 120 + static_cast<int>(sec / 2);
  const int consistency = 86 + static_cast<int>(sec % 8);
  switch (which)
  {
  case METRIC_POWER:
    if (stroke.have_stroke)
    {
      std::snprintf(value, value_n, "%d W", stroke.power_w);
    }
    else
    {
      std::snprintf(value, value_n, "--");
    }
    *label = "Power";
    break;
  case METRIC_CATCH:
    if (stroke.have_stroke)
    {
      std::snprintf(value, value_n, "%.0f / %.0f", static_cast<double>(stroke.catch_deg), static_cast<double>(stroke.finish_deg));
    }
    else
    {
      std::snprintf(value, value_n, "--");
    }
    *label = "Catch / Finish";
    break;
  case METRIC_SPM:
    if (stroke.spm >= 0)
    {
      std::snprintf(value, value_n, "%d", stroke.spm);
    }
    else
    {
      std::snprintf(value, value_n, "--");
    }
    *label = "Strokes / min";
    break;
  case METRIC_SPEED:
    if (stroke.have_stroke)
    {
      std::snprintf(value, value_n, "%.1f m/s", static_cast<double>(stroke.oar_mps));
    }
    else
    {
      std::snprintf(value, value_n, "--");
    }
    *label = "Oar speed";
    break;
  case METRIC_SLIP:
    if (stroke.have_stroke)
    {
      std::snprintf(value, value_n, "%.1f deg", static_cast<double>(stroke.slip_deg));
    }
    else
    {
      std::snprintf(value, value_n, "--");
    }
    *label = "Oar slip";
    break;
  case METRIC_STROKES:
    std::snprintf(value, value_n, "%d", strokes);
    *label = "Strokes";
    break;
  case METRIC_WORKOUT:
    std::snprintf(value, value_n, "%lu:%02lu", static_cast<unsigned long>(sec / 60UL), static_cast<unsigned long>(sec % 60UL));
    *label = "Workout";
    break;
  case METRIC_DRIVE:
    if (!stroke.have_stroke)
    {
      std::snprintf(value, value_n, "--");
    }
    else if (stroke.recovery_s < 0.0f)
    {
      std::snprintf(value, value_n, "%.1f / --", static_cast<double>(stroke.drive_s));
    }
    else
    {
      std::snprintf(value, value_n, "%.1f / %.1f", static_cast<double>(stroke.drive_s), static_cast<double>(stroke.recovery_s));
    }
    *label = "Drive / Recovery";
    break;
  default:
    std::snprintf(value, value_n, "%d", consistency);
    *label = "Consistency";
    break;
  }
}

static void draw_plot_label(int x, int y, const char *name)
{
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::top_left);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString(name, x + 8, y + 1);
}

static void draw_axis(int x0, int y0, int x1, int y1)
{
  const int x = x0 < x1 ? x0 : x1;
  const int y = y0 < y1 ? y0 : y1;
  int w = (x0 > x1 ? x0 : x1) - x + 1;
  int h = (y0 > y1 ? y0 : y1) - y + 1;
  if (w < 2)
  {
    w = 2;
  }
  if (h < 2)
  {
    h = 2;
  }
  canvas.fillRect(x, y, w, h, INK);
}

static void draw_curve(int x0, int y0, int x1, int y1)
{
  canvas.drawLine(x0, y0, x1, y1, INK);
  canvas.drawLine(x0 + 1, y0, x1 + 1, y1, INK);
  canvas.drawLine(x0, y0 + 1, x1, y1 + 1, INK);
}

/* Passes through the measured samples and rounds the corners between them. */
static float bend(float a, float b, float c, float d, float u)
{
  const float u2 = u * u;
  const float u3 = u2 * u;
  return 0.5f * ((2.0f * b) + (-a + c) * u + (2.0f * a - 5.0f * b + 4.0f * c - d) * u2 + (-a + 3.0f * b - 3.0f * c + d) * u3);
}

static void draw_power(int x, int y, int w, int h)
{
  const StrokeMetrics &stroke = stroke_metrics();
  const int base = y + h - 12;
  const int top = y + 14;
  const int left = x + 8;
  const int span = w - 24;
  draw_plot_label(x, y, "Power");
  draw_axis(left, base, left + (w - 16) - 1, base);
  draw_axis(left, top, left, base);
  if (stroke.curve_count < 2 || span <= 0)
  {
    return;
  }
  float peak = 80.0f;
  for (int i = 0; i < stroke.curve_count; i++)
  {
    if (stroke.curve[i].watts > peak)
    {
      peak = stroke.curve[i].watts;
    }
  }
  const int plot_h = base - top - 4;
  const int count = stroke.curve_count;
  float xs[64];
  float ys[64];
  if (count > 64)
  {
    return;
  }
  for (int i = 0; i < count; i++)
  {
    float pos = stroke.curve[i].position;
    if (pos < 0.0f)
    {
      pos = 0.0f;
    }
    if (pos > 1.0f)
    {
      pos = 1.0f;
    }
    xs[i] = static_cast<float>(left) + pos * static_cast<float>(span);
    ys[i] = static_cast<float>(base) - (stroke.curve[i].watts / peak) * static_cast<float>(plot_h);
  }
  int prev_x = static_cast<int>(xs[0]);
  int prev_y = static_cast<int>(ys[0]);
  for (int i = 0; i < count - 1; i++)
  {
    const float x0 = xs[i == 0 ? 0 : i - 1];
    const float x1 = xs[i];
    const float x2 = xs[i + 1];
    const float x3 = xs[i + 2 < count ? i + 2 : i + 1];
    const float y0 = ys[i == 0 ? 0 : i - 1];
    const float y1 = ys[i];
    const float y2 = ys[i + 1];
    const float y3 = ys[i + 2 < count ? i + 2 : i + 1];
    const float low = y1 < y2 ? y1 : y2;
    const float high = y1 > y2 ? y1 : y2;
    for (int step = 1; step <= 4; step++)
    {
      const float u = static_cast<float>(step) / 4.0f;
      float y = bend(y0, y1, y2, y3, u);
      if (y < low)
      {
        y = low;
      }
      if (y > high)
      {
        y = high;
      }
      const int px = static_cast<int>(bend(x0, x1, x2, x3, u));
      const int py = static_cast<int>(y);
      draw_curve(prev_x, prev_y, px, py);
      prev_x = px;
      prev_y = py;
    }
  }
}

static void draw_accel(int x, int y, int w, int h)
{
  const int base = y + h - 12;
  const int top = y + 14;
  const int mid = (top + base) / 2;
  const int left = x + 8;
  const int span = w - 24;
  const uint32_t window = 8000;
  const float scale = 3.0f;
  draw_plot_label(x, y, "Acceleration");
  draw_axis(left, mid, left + (w - 16) - 1, mid);
  draw_axis(left, top, left, base);
  AccelSample points[200];
  const int count = stroke_accel(millis(), window, points, 200);
  if (count < 2 || span <= 0)
  {
    return;
  }
  const int amp = (base - top) / 2 - 2;
  bool have_prev = false;
  int prev_x = left;
  int prev_y = mid;
  uint32_t prev_age = 0;
  for (int i = 0; i < count; i++)
  {
    uint32_t age = points[i].age_ms;
    if (age > window)
    {
      age = window;
    }
    const uint32_t from_left = window - age;
    const int px = left + static_cast<int>((static_cast<uint64_t>(from_left) * static_cast<uint32_t>(span)) / window);
    float shown = points[i].mps2;
    if (shown > scale)
    {
      shown = scale;
    }
    if (shown < -scale)
    {
      shown = -scale;
    }
    int py = mid - static_cast<int>((shown / scale) * static_cast<float>(amp));
    if (py < top)
    {
      py = top;
    }
    if (py > base)
    {
      py = base;
    }
    const bool gap = have_prev && prev_age > age && prev_age - age > 250;
    if (have_prev && !gap)
    {
      draw_curve(prev_x, prev_y, px, py);
    }
    have_prev = true;
    prev_x = px;
    prev_y = py;
    prev_age = age;
  }
}

static void draw_graphs(int x, int y, int w, int h)
{
  if (graph_mode == 0)
  {
    draw_power(x, y, w, h);
  }
  else if (graph_mode == 1)
  {
    draw_accel(x, y, w, h);
  }
  else
  {
    const int gap = 8;
    const int each = (h - gap) / 2;
    draw_power(x, y, w, each);
    draw_accel(x, y + each + gap, w, h - each - gap);
  }
}

static void draw_charge_mark(int x, int y)
{
  canvas.fillTriangle(x + 6, y, x + 1, y + 5, x + 6, y + 5, GREEN);
  canvas.fillTriangle(x + 4, y + 4, x + 10, y + 4, x + 3, y + BAT_H - 1, GREEN);
}

static void draw_battery_body(int x, int y)
{
  const int body_w = 24;
  canvas.fillRect(x, y, body_w, BAT_H, INK);
  canvas.fillRect(x + body_w, y + 3, 2, 4, INK);
}

static void draw_battery(int x, int y)
{
  const int body_w = 24;
  draw_battery_body(x, y);
  if (battery_charging)
  {
    draw_charge_mark(x + 7, y);
    return;
  }
  char text[8];
  std::snprintf(text, sizeof(text), "%d", battery_pct);
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::middle_center);
  canvas.setTextColor(WHITE, INK);
  canvas.drawString(text, x + body_w / 2, y + 5);
}

static void draw_status()
{
  int hour = 0;
  int minute = 0;
  clock_now(&hour, &minute);
  char clock_text[16];
  if (hour < 0)
  {
    std::snprintf(clock_text, sizeof(clock_text), "--:--");
  }
  else if (hour12)
  {
    const char *suffix = hour >= 12 ? " PM" : " AM";
    int shown = hour % 12;
    if (shown == 0)
    {
      shown = 12;
    }
    std::snprintf(clock_text, sizeof(clock_text), "%d:%02d%s", shown, minute, suffix);
  }
  else
  {
    std::snprintf(clock_text, sizeof(clock_text), "%d:%02d", hour, minute);
  }
  const int battery_y = (TOP_H - BAT_H) / 2;
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::middle_left);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString(clock_text, slide_x + 4, battery_y + 5);

  const int battery_x = slide_x + SCREEN_WIDTH - 30;
  draw_battery(battery_x, battery_y);
  if (link_on)
  {
    canvas.fillCircle(battery_x - 8, battery_y + 4, 3, RED);
  }
}

static void draw_metric_slot(int index, int y, int h)
{
  char value[24];
  const char *label = "";
  metric_text(slot_metric[index], value, sizeof(value), &label);
  if (index > 0)
  {
    canvas.drawFastHLine(slide_x + SPLIT, y, SCREEN_WIDTH - SPLIT, HAIR);
  }
  const int mid_x = slide_x + SPLIT + (SCREEN_WIDTH - SPLIT) / 2;
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::top_center);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString(label, mid_x, y + 6);
  canvas.setTextSize(3);
  canvas.setTextDatum(textdatum_t::middle_center);
  canvas.drawString(value, mid_x, y + h / 2 + 4);
}

static void draw_home()
{
  const int bottom = BUTTON_Y;
  canvas.drawFastVLine(slide_x + SPLIT, TOP_H, bottom - TOP_H, HAIR);
  draw_graphs(slide_x + 4, TOP_H + 4, SPLIT - 8, bottom - TOP_H - 8);
  const int body = bottom - TOP_H;
  const int slot_h = body / 3;
  for (int i = 0; i < 3; i++)
  {
    draw_metric_slot(i, TOP_H + i * slot_h, slot_h);
  }
}

static const int SET_Y = 38;
static const int SET_H = 32;

static void draw_setting_row(int index, const char *name, const char *value)
{
  const int y = SET_Y + index * SET_H;
  const int mid = y + SET_H / 2;
  canvas.drawFastHLine(slide_x + 16, y + SET_H - 6, SCREEN_WIDTH - 32, HAIR);
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::middle_left);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString(name, slide_x + 16, mid);
  if (value[0] == '\0')
  {
    return;
  }
  const int room = SCREEN_WIDTH - 44 - canvas.textWidth(name);
  int fit = canvas.textLength(value, room > 0 ? room : 0);
  const int full = static_cast<int>(std::strlen(value));
  if (fit > full)
  {
    fit = full;
  }
  char shown[96];
  std::snprintf(shown, sizeof(shown), "%.*s", fit, value);
  canvas.setTextDatum(textdatum_t::middle_right);
  canvas.drawString(shown, slide_x + SCREEN_WIDTH - 16, mid);
}

static void draw_pair()
{
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::top_center);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString("Set Up Your Device.", SCREEN_WIDTH / 2, 28);
  canvas.setTextSize(1);
  if (oarlock_count == 0)
  {
    canvas.drawString("Searching for nearby oarlocks", SCREEN_WIDTH / 2, 150);
    return;
  }
  canvas.drawString("Tap one to connect", SCREEN_WIDTH / 2, 52);
  for (int i = 0; i < oarlock_count; i++)
  {
    const int y = OARLOCK_Y + i * OARLOCK_H;
    const bool chosen = i == oarlock_choice;
    canvas.drawFastHLine(16, y + OARLOCK_H - 4, SCREEN_WIDTH - 32, HAIR);
    canvas.setTextSize(2);
    canvas.setTextDatum(textdatum_t::middle_left);
    canvas.setTextColor(INK, PAPER);
    canvas.drawString(oarlocks[i].name, 16, y + OARLOCK_H / 2);
    canvas.setTextDatum(textdatum_t::middle_right);
    canvas.setTextColor(chosen ? GREEN : INK, PAPER);
    const char *action = "Connect";
    if (chosen)
    {
      action = last_sample_ms != 0 ? "Connected" : "Joining";
    }
    canvas.drawString(action, SCREEN_WIDTH - 16, y + OARLOCK_H / 2);
  }
}

static void draw_action_button(int x, int w, const char *label);
static void draw_angle_caption();

static void draw_strain()
{
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::top_center);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString("Strain", slide_x + SCREEN_WIDTH / 2, 18);

  const int left = slide_x + 58;
  const int right = slide_x + SCREEN_WIDTH - 16;
  const int top = 48;
  const int bottom = BUTTON_Y;
  canvas.drawRect(left, top, right - left, bottom - top, INK);
  canvas.drawRect(left + 1, top + 1, right - left - 2, bottom - top - 2, INK);

  ChartSample points[320];
  const uint32_t now = millis();
  const size_t count = chart_take(now, static_cast<uint32_t>(WINDOW_SECONDS) * 1000U, points, 320);
  if (count == 0)
  {
    canvas.setTextSize(1);
    canvas.drawString("Waiting for strain data", slide_x + SCREEN_WIDTH / 2, (top + bottom) / 2);
    draw_angle_caption();
    return;
  }

  int32_t low = points[0].value;
  int32_t high = points[0].value;
  for (size_t i = 1; i < count; i++)
  {
    if (points[i].value < low)
    {
      low = points[i].value;
    }
    if (points[i].value > high)
    {
      high = points[i].value;
    }
  }
  if (high == low)
  {
    low -= 1;
    high += 1;
  }
  const int32_t span = high - low;
  const int plot_w = right - left - 4;
  const int plot_h = bottom - top - 4;
  const uint32_t window_ms = static_cast<uint32_t>(WINDOW_SECONDS) * 1000U;
  /* One vertex per few pixels. The ring already holds every sample; drawing
     all of them repaints the whole frame and is what makes the screen lag. */
  const size_t step = count > 100 ? count / 100 : 1;
  int prev_x = 0;
  int prev_y = 0;
  bool have_prev = false;
  for (size_t i = 0; i < count; i += step)
  {
    uint32_t age = points[i].age_ms;
    if (age > window_ms)
    {
      age = window_ms;
    }
    const int x = left + 2 + static_cast<int>((static_cast<uint64_t>(window_ms - age) * static_cast<uint32_t>(plot_w)) / window_ms);
    const int y = bottom - 2 - static_cast<int>((static_cast<int64_t>(points[i].value - low) * plot_h) / span);
    if (have_prev)
    {
      draw_curve(prev_x, prev_y, x, y);
    }
    prev_x = x;
    prev_y = y;
    have_prev = true;
  }
  if (count > 0)
  {
    const size_t last = count - 1;
    uint32_t age = points[last].age_ms;
    if (age > window_ms)
    {
      age = window_ms;
    }
    const int x = left + 2 + static_cast<int>((static_cast<uint64_t>(window_ms - age) * static_cast<uint32_t>(plot_w)) / window_ms);
    const int y = bottom - 2 - static_cast<int>((static_cast<int64_t>(points[last].value - low) * plot_h) / span);
    if (have_prev && (x != prev_x || y != prev_y))
    {
      draw_curve(prev_x, prev_y, x, y);
    }
  }

  char label[16];
  std::snprintf(label, sizeof(label), "%ld", static_cast<long>(high));
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::middle_right);
  canvas.drawString(label, left - 4, top + 8);
  std::snprintf(label, sizeof(label), "%ld", static_cast<long>(low));
  canvas.drawString(label, left - 4, bottom - 8);
  canvas.setTextDatum(textdatum_t::top_center);
  canvas.drawString("now", right - 16, bottom + 4);
  draw_angle_caption();
}

static void draw_angle_caption()
{
  char line[24];
  if (strain_angle_known)
  {
    std::snprintf(line, sizeof(line), "angle: %.1f", strain_angle);
  }
  else
  {
    std::snprintf(line, sizeof(line), "angle: --");
  }
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::top_center);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString(line, slide_x + SCREEN_WIDTH / 2, BUTTON_Y + 8);
}

static void draw_settings()
{
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::top_center);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString("Settings", slide_x + SCREEN_WIDTH / 2, 20);

  char seat_text[8];
  if (paired && paired_seat > 0)
  {
    std::snprintf(seat_text, sizeof(seat_text), "%d", paired_seat);
  }
  else
  {
    std::snprintf(seat_text, sizeof(seat_text), "-");
  }
  const char *brightness = "Normal";
  if (brightness_level == 0)
  {
    brightness = "Low";
  }
  else if (brightness_level == 2)
  {
    brightness = "Bright";
  }
  draw_setting_row(0, "Clock", hour12 ? "12-hour" : "24-hour");
  draw_setting_row(1, "Brightness", brightness);
  draw_setting_row(2, "Team", paired_team[0] ? paired_team : "-");
  draw_setting_row(3, "Boat", paired_boat[0] ? paired_boat : "-");
  draw_setting_row(4, "Seat", seat_text);
  char pairing_text[12] = "-";
  if (oarlock_choice >= 0 && std::strlen(oarlocks[oarlock_choice].pairing) == 8)
  {
    const char *id = oarlocks[oarlock_choice].pairing;
    std::snprintf(pairing_text, sizeof(pairing_text), "%.4s-%.4s", id, id + 4);
  }
  draw_setting_row(5, "Pairing ID", pairing_text);
  draw_setting_row(6, "Auto sleep", auto_sleep ? "On" : "Off");

  const int gap = 8;
  const int margin = BUTTON_X;
  const int button_w = (SCREEN_WIDTH - margin * 2 - gap) / 2;
  draw_action_button(margin, button_w, "Unpair device");
  draw_action_button(margin + button_w + gap, button_w, "Power off");
}

static void draw_action_button(int x, int w, const char *label)
{
  canvas.fillRoundRect(slide_x + x, BUTTON_Y, w, BUTTON_H, 6, INK);
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::middle_center);
  canvas.setTextColor(WHITE, INK);
  canvas.drawString(label, slide_x + x + w / 2, BUTTON_Y + BUTTON_H / 2);
}

static const char *record_label()
{
  if (rec_state == REC_RUN)
  {
    return "Pause (hold to stop)";
  }
  if (rec_state == REC_PAUSE)
  {
    return "Resume (hold to stop)";
  }
  return "Start";
}

static void draw_record_button()
{
  canvas.fillRoundRect(slide_x + BUTTON_X, BUTTON_Y, RECORD_W, BUTTON_H, 6, INK);
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::middle_center);
  canvas.setTextColor(WHITE, INK);
  canvas.drawString(record_label(), slide_x + BUTTON_X + RECORD_W / 2, BUTTON_Y + BUTTON_H / 2);
}

static int brightness_duty()
{
  static const int duty[] = {48, 140, 255};
  if (brightness_level < 0 || brightness_level > 2)
  {
    brightness_level = 1;
  }
  return duty[brightness_level];
}

static void apply_backlight()
{
#if !defined(SCREEN_SIM)
  ledcWrite(PIN_BL, panel_off ? 0 : static_cast<uint32_t>(brightness_duty()));
#endif
}

static void load_brightness()
{
#if !defined(SCREEN_SIM)
  Preferences prefs;
  if (!prefs.begin("screen", true))
  {
    return;
  }
  const int stored = prefs.getUChar("bright", 1);
  auto_sleep = prefs.getBool("autosleep", true);
  prefs.end();
  if (stored >= 0 && stored <= 2)
  {
    brightness_level = stored;
  }
#endif
}

static void store_brightness()
{
#if !defined(SCREEN_SIM)
  Preferences prefs;
  if (!prefs.begin("screen", false))
  {
    return;
  }
  prefs.putUChar("bright", static_cast<uint8_t>(brightness_level));
  prefs.end();
#endif
}

static void cycle_brightness()
{
  brightness_level = (brightness_level + 1) % 3;
  store_brightness();
  apply_backlight();
  dirty = true;
}

static void store_auto_sleep()
{
#if !defined(SCREEN_SIM)
  Preferences prefs;
  if (!prefs.begin("screen", false))
  {
    return;
  }
  prefs.putBool("autosleep", auto_sleep);
  prefs.end();
#endif
}

static void toggle_auto_sleep()
{
  auto_sleep = !auto_sleep;
  store_auto_sleep();
  dirty = true;
}

static void enter_sleep(bool manual)
{
  if (panel_off)
  {
    return;
  }
  powered_off = manual;
  panel_off = true;
  canvas.fillScreen(0x0000);
#if !defined(SCREEN_SIM)
  canvas.pushSprite(0, 0);
  lcd.sleep();
  apply_backlight();
#endif
  dirty = false;
}

static void leave_sleep()
{
  if (!panel_off)
  {
    return;
  }
  panel_off = false;
  powered_off = false;
  last_touch_ms = millis();
#if !defined(SCREEN_SIM)
  lcd.wakeup();
  apply_backlight();
#endif
  dirty = true;
}

static void consider_sleep()
{
  if (!ready || panel_off || !auto_sleep)
  {
    return;
  }
  const uint32_t now = millis();
  if (now - last_touch_ms >= SLEEP_AFTER_MS && now - last_sample_ms >= SLEEP_AFTER_MS)
  {
    enter_sleep(false);
  }
}

static bool show_chart()
{
#if defined(SCREEN_SIM)
  return paired || last_sample_ms != 0;
#else
  return oarlock_choice >= 0;
#endif
}

static bool upload_link()
{
#if defined(SCREEN_SIM)
  return false;
#else
  return screen_link_connected();
#endif
}

static void upload_device(char *out, size_t cap)
{
  if (out == nullptr || cap == 0)
  {
    return;
  }
#if defined(SCREEN_SIM)
  out[0] = '\0';
#else
  screen_link_device(out, cap);
#endif
}

static void show_home()
{
  page = PAGE_HOME;
  pan_px = -PAGE_HOME * SCREEN_WIDTH;
  animating = false;
}

static int nearest_page(int pan)
{
  int shown = (-pan + SCREEN_WIDTH / 2) / SCREEN_WIDTH;
  if (shown < 0)
  {
    shown = 0;
  }
  if (shown >= PAGE_COUNT)
  {
    shown = PAGE_COUNT - 1;
  }
  return shown;
}

static int history_view_h()
{
  return LIST_BOTTOM - ROW_TOP;
}

static void clamp_history()
{
  int max_shift = history_count * ROW_H - history_view_h();
  if (max_shift < 0)
  {
    max_shift = 0;
  }
  if (history_shift < 0)
  {
    history_shift = 0;
  }
  if (history_shift > max_shift)
  {
    history_shift = max_shift;
  }
}

static void format_bytes(uint64_t bytes, char *out, size_t cap)
{
  if (bytes == 0)
  {
    std::snprintf(out, cap, "0.0 MB");
    return;
  }
  const uint64_t kb = 1024ULL;
  const uint64_t mb = kb * 1024ULL;
  const uint64_t gb = mb * 1024ULL;
  if (bytes >= gb)
  {
    const unsigned tenths = static_cast<unsigned>((bytes * 10ULL) / gb);
    std::snprintf(out, cap, "%u.%u GB", tenths / 10u, tenths % 10u);
    return;
  }
  if (bytes >= mb)
  {
    const unsigned tenths = static_cast<unsigned>((bytes * 10ULL) / mb);
    if (tenths >= 100u)
    {
      std::snprintf(out, cap, "%u MB", (tenths + 5u) / 10u);
    }
    else
    {
      std::snprintf(out, cap, "%u.%u MB", tenths / 10u, tenths % 10u);
    }
    return;
  }
  if (bytes >= kb)
  {
    std::snprintf(out, cap, "%u KB", static_cast<unsigned>((bytes + kb / 2ULL) / kb));
    return;
  }
  std::snprintf(out, cap, "%u B", static_cast<unsigned>(bytes));
}

static void format_when(const char *stamp, char *out, size_t cap)
{
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (std::sscanf(stamp, "%d-%d-%d %d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6)
  {
    std::snprintf(out, cap, "%s", stamp);
    return;
  }
  static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const char *mon = month >= 1 && month <= 12 ? months[month - 1] : "---";
  if (hour12)
  {
    const char *suffix = hour >= 12 ? "PM" : "AM";
    int shown = hour % 12;
    if (shown == 0)
    {
      shown = 12;
    }
    std::snprintf(out, cap, "%s %d, %d:%02d %s", mon, day, shown, minute, suffix);
    return;
  }
  std::snprintf(out, cap, "%s %d, %02d:%02d", mon, day, hour, minute);
  (void)year;
  (void)second;
}

static int draw_pill(int right, int y, const char *text)
{
  canvas.setTextSize(1);
  const int width = canvas.textWidth(text) + 12;
  const int height = 14;
  const int x = right - width;
  canvas.fillRoundRect(slide_x + x, y, width, height, 4, INK);
  canvas.setTextDatum(textdatum_t::middle_center);
  canvas.setTextColor(WHITE, INK);
  canvas.drawString(text, slide_x + x + width / 2, y + height / 2);
  return width;
}

static void draw_meter(int x, int y, int w, int h, int percent)
{
  canvas.fillRoundRect(slide_x + x, y, w, h, h / 2, HAIR);
  if (percent <= 0)
  {
    return;
  }
  int fill = (w * percent) / 100;
  if (fill < 8)
  {
    fill = 8;
  }
  if (fill > w)
  {
    fill = w;
  }
  canvas.fillRoundRect(slide_x + x, y, fill, h, h / 2, INK);
}

static void draw_sheet(int x, int y, uint16_t color)
{
  canvas.drawRect(x, y, 9, 11, color);
  canvas.drawFastHLine(x + 2, y + 3, 5, color);
  canvas.drawFastHLine(x + 2, y + 6, 5, color);
}

static void draw_laptop(int x, int y, uint16_t color)
{
  canvas.drawRect(x, y, 14, 9, color);
  canvas.drawFastHLine(x - 1, y + 11, 16, color);
}

static void draw_check(int x, int y, uint16_t color)
{
  canvas.drawLine(x, y + 4, x + 3, y + 7, color);
  canvas.drawLine(x + 1, y + 4, x + 3, y + 8, color);
  canvas.drawLine(x + 3, y + 7, x + 9, y, color);
  canvas.drawLine(x + 3, y + 8, x + 9, y + 1, color);
}

static void draw_black_button(int x, int w, const char *label)
{
  canvas.fillRoundRect(slide_x + x, BUTTON_Y, w, BUTTON_H, 6, INK);
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::middle_center);
  canvas.setTextColor(WHITE, INK);
  canvas.drawString(label, slide_x + x + w / 2, BUTTON_Y + BUTTON_H / 2);
}

static void draw_history_buttons()
{
  if (history_pick[0] == '\0')
  {
    draw_black_button(BUTTON_X, RECORD_W, "Upload all sessions");
    return;
  }
  const int gap = 8;
  const int button_w = (SCREEN_WIDTH - BUTTON_X * 2 - gap) / 2;
  draw_black_button(BUTTON_X, button_w, "Upload session");
  draw_black_button(BUTTON_X + button_w + gap, button_w, "Delete session");
}

static void draw_history()
{
  const bool linked = upload_link();
  char device[33];
  upload_device(device, sizeof(device));
  if (device[0] == '\0' && linked)
  {
    std::snprintf(device, sizeof(device), "Dashboard");
  }

  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::top_left);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString("STORAGE", slide_x + CARD_X, 18);

  char amount[16];
  format_bytes(history_store.used_bytes, amount, sizeof(amount));
  canvas.setTextSize(3);
  canvas.drawString(amount, slide_x + CARD_X, STORE_VALUE_Y);
  if (linked)
  {
    draw_pill(CARD_X + CARD_W, STORE_VALUE_Y + 5, "Ready to upload");
  }

  char waiting[48];
  if (history_count <= 0)
  {
    std::snprintf(waiting, sizeof(waiting), "No sessions waiting to upload");
  }
  else if (history_count == 1)
  {
    std::snprintf(waiting, sizeof(waiting), "1 session waiting to upload");
  }
  else
  {
    std::snprintf(waiting, sizeof(waiting), "%d sessions waiting to upload", history_count);
  }
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::top_left);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString(waiting, slide_x + CARD_X, 58);

  int percent = 0;
  if (history_store.card_bytes > 0 && history_store.used_bytes > 0)
  {
    percent = static_cast<int>((history_store.used_bytes * 100ULL) / history_store.card_bytes);
    if (percent < 1)
    {
      percent = 1;
    }
    if (percent > 100)
    {
      percent = 100;
    }
  }
  draw_meter(CARD_X, 70, CARD_W, 6, percent);

  canvas.drawRoundRect(slide_x + CARD_X, DEVICE_Y, CARD_W, DEVICE_H, 6, INK);
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::top_left);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString("Nearby device", slide_x + CARD_X + 8, DEVICE_Y + 4);
  if (!linked)
  {
    canvas.setTextSize(2);
    canvas.setTextDatum(textdatum_t::middle_left);
    canvas.drawString("No connected devices", slide_x + CARD_X + 8, DEVICE_Y + 30);
  }
  else
  {
    draw_pill(CARD_X + CARD_W - 8, DEVICE_Y + 4, "Connected");
    draw_laptop(slide_x + CARD_X + 8, DEVICE_Y + 18, INK);
    canvas.setTextSize(2);
    const int room = CARD_W - 64;
    int fit = canvas.textLength(device, room > 0 ? room : 0);
    const int full = static_cast<int>(std::strlen(device));
    if (fit > full)
    {
      fit = full;
    }
    char shown[40];
    std::snprintf(shown, sizeof(shown), "%.*s", fit, device);
    canvas.setTextDatum(textdatum_t::middle_left);
    canvas.setTextColor(INK, PAPER);
    canvas.drawString(shown, slide_x + CARD_X + 28, DEVICE_Y + 22);
    canvas.setTextSize(1);
    canvas.setTextDatum(textdatum_t::top_left);
    canvas.drawString("Ready to upload", slide_x + CARD_X + 28, DEVICE_Y + 33);
    draw_check(slide_x + CARD_X + CARD_W - 22, DEVICE_Y + 26, INK);
  }

  canvas.drawRoundRect(slide_x + CARD_X, LIST_Y, CARD_W, LIST_BOTTOM - LIST_Y, 6, INK);
  canvas.setTextSize(2);
  canvas.setTextDatum(textdatum_t::top_left);
  canvas.setTextColor(INK, PAPER);
  canvas.drawString("Recent sessions", slide_x + CARD_X + 8, LIST_Y + 2);
  char count_text[8];
  std::snprintf(count_text, sizeof(count_text), "%d", history_count);
  canvas.setTextSize(1);
  canvas.setTextDatum(textdatum_t::top_right);
  canvas.drawString(count_text, slide_x + CARD_X + CARD_W - 8, LIST_Y + 6);

  if (history_count == 0)
  {
    canvas.setTextDatum(textdatum_t::middle_center);
    canvas.drawString("No saved sessions", slide_x + SCREEN_WIDTH / 2, (ROW_TOP + LIST_BOTTOM) / 2);
    draw_history_buttons();
    return;
  }

  canvas.setClipRect(slide_x + CARD_X + 2, ROW_TOP, CARD_W - 4, LIST_BOTTOM - ROW_TOP - 4);
  for (int i = 0; i < history_count; i++)
  {
    const int y = ROW_TOP + i * ROW_H - history_shift;
    if (y + ROW_H <= ROW_TOP || y >= LIST_BOTTOM)
    {
      continue;
    }
    const bool on = history_pick[0] != '\0' && std::strcmp(history_pick, history_rows[i].name) == 0;
    const uint16_t ink = on ? WHITE : INK;
    const uint16_t paper = on ? INK : PAPER;
    if (on)
    {
      canvas.fillRect(slide_x + CARD_X + 4, y, CARD_W - 8, ROW_H - 2, INK);
    }
    char when[32];
    char size[16];
    format_when(history_rows[i].when, when, sizeof(when));
    format_bytes(history_rows[i].bytes, size, sizeof(size));
    draw_sheet(slide_x + CARD_X + 10, y + 8, ink);
    canvas.setTextSize(2);
    canvas.setTextDatum(textdatum_t::middle_left);
    canvas.setTextColor(ink, paper);
    canvas.drawString(when, slide_x + CARD_X + 24, y + ROW_H / 2);
    canvas.setTextDatum(textdatum_t::middle_right);
    canvas.drawString(size, slide_x + CARD_X + CARD_W - 10, y + ROW_H / 2);
    if (history_rows[i].ready)
    {
      canvas.setTextSize(2);
      const int size_w = canvas.textWidth(size);
      canvas.setTextSize(1);
      canvas.setTextDatum(textdatum_t::middle_right);
      canvas.setTextColor(ink, paper);
      canvas.drawString(linked ? "Ready" : "Waiting", slide_x + CARD_X + CARD_W - 16 - size_w, y + ROW_H / 2);
    }
    if (!on)
    {
      canvas.drawFastHLine(slide_x + CARD_X + 10, y + ROW_H - 1, CARD_W - 20, HAIR);
    }
  }
  canvas.clearClipRect();
  draw_history_buttons();
}

static void sync_history()
{
  const uint32_t prev = history_rev;
  uint32_t rev = prev;
  SessionStore store = history_store;
  const int count = session_log_copy(history_rows, SESSION_LIST_MAX, &store, &rev);
  char device[33];
  upload_device(device, sizeof(device));
  static bool seen_link = false;
  static char seen_device[33] = "";
  const bool linked = upload_link();
  const bool device_changed = linked != seen_link || std::strcmp(device, seen_device) != 0;
  seen_link = linked;
  std::snprintf(seen_device, sizeof(seen_device), "%s", device);
  if (rev != prev)
  {
    history_rev = rev;
    history_count = count;
    history_store = store;
    bool still = history_pick[0] == '\0';
    for (int i = 0; i < history_count; i++)
    {
      if (std::strcmp(history_rows[i].name, history_pick) == 0)
      {
        still = true;
      }
    }
    if (!still)
    {
      history_pick[0] = '\0';
    }
    clamp_history();
  }
  if ((rev != prev || device_changed) && (page == PAGE_HISTORY || pan_px > -SCREEN_WIDTH))
  {
    dirty = true;
  }
}

static void paint()
{
  if (panel_off)
  {
    canvas.fillScreen(0x0000);
    dirty = false;
    return;
  }
  canvas.fillScreen(PAPER);
  if (!show_chart())
  {
    slide_x = 0;
    draw_status();
    draw_pair();
  }
  else
  {
    for (int i = 0; i < PAGE_COUNT; i++)
    {
      const int shift = pan_px + i * SCREEN_WIDTH;
      if (shift <= -SCREEN_WIDTH || shift >= SCREEN_WIDTH)
      {
        continue;
      }
      slide_x = shift;
      draw_status();
      if (i == PAGE_HISTORY)
      {
        draw_history();
      }
      else if (i == PAGE_HOME)
      {
        draw_home();
        draw_record_button();
      }
      else if (i == PAGE_SETTINGS)
      {
        draw_settings();
      }
      else
      {
        draw_strain();
      }
    }
    slide_x = 0;
  }
#if !defined(SCREEN_SIM)
  canvas.pushSprite(0, 0);
#endif
  dirty = false;
  live_dirty = false;
}

static void push_region(int x, int y, int w, int h)
{
#if !defined(SCREEN_SIM)
  lcd.setClipRect(x, y, w, h);
  canvas.pushSprite(0, 0);
  lcd.clearClipRect();
#else
  (void)x;
  (void)y;
  (void)w;
  (void)h;
#endif
}

static bool paint_live()
{
  if (animating || panel_off || !show_chart() || pan_px != -page * SCREEN_WIDTH)
  {
    return false;
  }
  if (page == PAGE_HISTORY || page == PAGE_SETTINGS)
  {
    return true;
  }
  slide_x = 0;
  if (page == PAGE_HOME)
  {
    canvas.fillRect(0, TOP_H, SCREEN_WIDTH, BUTTON_Y - TOP_H, PAPER);
    draw_home();
    push_region(0, TOP_H, SCREEN_WIDTH, BUTTON_Y - TOP_H);
    return true;
  }
  if (page == PAGE_STRAIN)
  {
    canvas.fillRect(0, 36, SCREEN_WIDTH, SCREEN_HEIGHT - 36, PAPER);
    draw_strain();
    push_region(0, 36, SCREEN_WIDTH, SCREEN_HEIGHT - 36);
    return true;
  }
  return false;
}

static void cycle_graph()
{
  graph_mode = (graph_mode + 1) % 3;
  dirty = true;
}

static void on_tap(int x, int y)
{
  if (!show_chart())
  {
    if (y >= OARLOCK_Y)
    {
      const int row = (y - OARLOCK_Y) / OARLOCK_H;
      if (row >= 0 && row < oarlock_count)
      {
        oarlock_choice = oarlock_choice == row ? -1 : row;
        dirty = true;
      }
    }
    return;
  }
  if (page == PAGE_HISTORY)
  {
    if (y >= BUTTON_Y && y < BUTTON_Y + BUTTON_H)
    {
      const int gap = 8;
      const int button_w = (SCREEN_WIDTH - BUTTON_X * 2 - gap) / 2;
      if (history_pick[0] == '\0')
      {
        if (x >= BUTTON_X && x < BUTTON_X + RECORD_W)
        {
          session_log_upload(nullptr);
        }
      }
      else if (x >= BUTTON_X && x < BUTTON_X + button_w)
      {
        session_log_upload(history_pick);
      }
      else if (x >= BUTTON_X + button_w + gap && x < BUTTON_X + button_w * 2 + gap)
      {
        session_log_delete(history_pick);
        history_pick[0] = '\0';
      }
      dirty = true;
      return;
    }
    if (y >= ROW_TOP && y < LIST_BOTTOM)
    {
      const int row = (history_shift + y - ROW_TOP) / ROW_H;
      if (row >= 0 && row < history_count)
      {
        if (std::strcmp(history_pick, history_rows[row].name) == 0)
        {
          history_pick[0] = '\0';
        }
        else
        {
          std::snprintf(history_pick, sizeof(history_pick), "%s", history_rows[row].name);
        }
      }
      else
      {
        history_pick[0] = '\0';
      }
      dirty = true;
      return;
    }
    if (history_pick[0] != '\0')
    {
      history_pick[0] = '\0';
      dirty = true;
    }
    return;
  }
  if (page == PAGE_SETTINGS)
  {
    if (y >= BUTTON_Y && y < BUTTON_Y + BUTTON_H)
    {
      if (x < SCREEN_WIDTH / 2)
      {
        oarlock_choice = -1;
        last_sample_ms = 0;
        show_home();
        unpair_pending = true;
#if !defined(SCREEN_SIM)
        screen_release_store(true);
#endif
        screen_set_pair(false, 0, "");
        dirty = true;
      }
      else
      {
        enter_sleep(true);
      }
      return;
    }
    if (y < SET_Y || y >= BUTTON_Y)
    {
      return;
    }
    const int row = (y - SET_Y) / SET_H;
    if (row == 0)
    {
      hour12 = !hour12;
      dirty = true;
    }
    else if (row == 1)
    {
      cycle_brightness();
    }
    else if (row == 6)
    {
      toggle_auto_sleep();
    }
    return;
  }
  if (page != PAGE_HOME)
  {
    return;
  }
  if (y < TOP_H)
  {
    return;
  }
  if (y >= BUTTON_Y && y < BUTTON_Y + BUTTON_H)
  {
    return;
  }
  if (x < SPLIT)
  {
    cycle_graph();
    return;
  }
  const int body = BUTTON_Y - TOP_H;
  int slot = ((y - TOP_H) * 3) / body;
  if (slot < 0)
  {
    slot = 0;
  }
  if (slot > 2)
  {
    slot = 2;
  }
  slot_metric[slot] = (slot_metric[slot] + 1) % METRIC_COUNT;
  dirty = true;
}

static void clamp_pan(int *next)
{
  const int min_pan = -(PAGE_COUNT - 1) * SCREEN_WIDTH;
  if (*next > 0)
  {
    *next /= 3;
  }
  else if (*next < min_pan)
  {
    *next = min_pan - (min_pan - *next) / 3;
  }
}

static void start_anim(int target_page)
{
  if (target_page < 0)
  {
    target_page = 0;
  }
  if (target_page >= PAGE_COUNT)
  {
    target_page = PAGE_COUNT - 1;
  }
  anim_page = target_page;
  anim_from = pan_px;
  anim_to = -target_page * SCREEN_WIDTH;
  anim_start = millis();
  animating = anim_from != anim_to;
  drag_page = false;
  if (!animating)
  {
    page = target_page;
    pan_px = anim_to;
  }
  dirty = true;
}

static void step_anim()
{
  if (!animating)
  {
    return;
  }
  const uint32_t dur = 220;
  const uint32_t t = millis() - anim_start;
  if (t >= dur)
  {
    pan_px = anim_to;
    page = anim_page;
    animating = false;
    dirty = true;
    return;
  }
  const float u = static_cast<float>(t) / static_cast<float>(dur);
  const float eased = 1.f - (1.f - u) * (1.f - u) * (1.f - u);
  pan_px = anim_from + static_cast<int>(static_cast<float>(anim_to - anim_from) * eased);
  dirty = true;
}

static void on_record_hold()
{
  if (rec_state == REC_IDLE)
  {
    return;
  }
  session_log_stop();
  rec_state = REC_IDLE;
  dirty = true;
}

static void on_record_tap()
{
  if (rec_state == REC_IDLE)
  {
    const char *id = screen_pairing_id();
    if (std::strlen(id) != 8)
    {
      id = screen_id();
    }
    if (!session_log_start(id))
    {
      return;
    }
    rec_state = REC_RUN;
  }
  else if (rec_state == REC_RUN)
  {
    session_log_pause();
    rec_state = REC_PAUSE;
  }
  else
  {
    session_log_resume();
    rec_state = REC_RUN;
  }
  dirty = true;
}

static void service_record_hold()
{
  if (!record_arm || record_fired || rec_state == REC_IDLE)
  {
    return;
  }
  if (millis() - record_ms < RECORD_HOLD_MS)
  {
    return;
  }
  record_fired = true;
  on_record_hold();
}

static void pointer(int x, int y, int phase)
{
  if (x < 0)
  {
    x = 0;
  }
  if (y < 0)
  {
    y = 0;
  }
  if (x >= SCREEN_WIDTH)
  {
    x = SCREEN_WIDTH - 1;
  }
  if (y >= SCREEN_HEIGHT)
  {
    y = SCREEN_HEIGHT - 1;
  }
  last_touch_ms = millis();
  if (panel_off)
  {
    if (phase == 0)
    {
      leave_sleep();
      swallow_touch = true;
      touching = true;
    }
    else if (phase == 2)
    {
      touching = false;
      swallow_touch = false;
    }
    return;
  }
  if (swallow_touch)
  {
    if (phase == 2)
    {
      touching = false;
      swallow_touch = false;
    }
    return;
  }
  if (phase == 0)
  {
    touching = true;
    origin_x = touch_x = x;
    origin_y = touch_y = y;
    const bool was_animating = animating;
    page = nearest_page(pan_px);
    const bool aligned = pan_px == -page * SCREEN_WIDTH;
    record_arm = show_chart() && aligned && !was_animating && page == PAGE_HOME && x >= BUTTON_X && x < BUTTON_X + RECORD_W &&
                 y >= BUTTON_Y && y < BUTTON_Y + BUTTON_H;
    history_scroll_arm = show_chart() && aligned && page == PAGE_HISTORY && y >= ROW_TOP && y < BUTTON_Y;
    history_grab = history_shift;
    record_fired = false;
    record_ms = millis();
    grab_pan = pan_px;
    drag_page = false;
    drag_other = false;
    vel_x = 0;
    vel_mark_x = x;
    vel_mark_ms = millis();
    animating = false;
    return;
  }
  if (!touching)
  {
    return;
  }
  touch_x = x;
  touch_y = y;
  const int dx = touch_x - origin_x;
  const int dy = touch_y - origin_y;
  const int adx = dx < 0 ? -dx : dx;
  const int ady = dy < 0 ? -dy : dy;
  if (phase != 2)
  {
    if (record_arm)
    {
      if (adx > 18 || ady > 18)
      {
        record_arm = false;
      }
      else if (!record_fired && rec_state != REC_IDLE && millis() - record_ms >= RECORD_HOLD_MS)
      {
        record_fired = true;
        on_record_hold();
      }
      if (record_arm)
      {
        return;
      }
    }
    const uint32_t now = millis();
    const uint32_t dt = now - vel_mark_ms;
    if (dt > 0 && dt < 80)
    {
      vel_x = (touch_x - vel_mark_x) * 1000 / static_cast<int>(dt);
    }
    vel_mark_x = touch_x;
    vel_mark_ms = now;
    if (!drag_page && !drag_other && (adx > 12 || ady > 12))
    {
      if (show_chart() && adx > ady)
      {
        drag_page = true;
      }
      else
      {
        drag_other = true;
      }
    }
    if (drag_page)
    {
      int next = grab_pan + dx;
      clamp_pan(&next);
      if (next != pan_px)
      {
        pan_px = next;
        dirty = true;
      }
    }
    else if (drag_other && history_scroll_arm)
    {
      int max_shift = history_count * ROW_H - history_view_h();
      if (max_shift < 0)
      {
        max_shift = 0;
      }
      int next = history_grab - dy;
      if (next < 0)
      {
        next = 0;
      }
      if (next > max_shift)
      {
        next = max_shift;
      }
      if (next != history_shift)
      {
        history_shift = next;
        dirty = true;
      }
    }
    return;
  }
  touching = false;
  if (record_arm || record_fired)
  {
    const bool held = record_arm && !record_fired && rec_state != REC_IDLE && millis() - record_ms >= RECORD_HOLD_MS;
    const bool tap = record_arm && !record_fired && !held && adx < 18 && ady < 18;
    record_arm = false;
    record_fired = false;
    if (held)
    {
      on_record_hold();
    }
    else if (tap)
    {
      on_record_tap();
    }
    return;
  }
  if (drag_page)
  {
    if (millis() - vel_mark_ms > 80)
    {
      vel_x = 0;
    }
    const int rest = -page * SCREEN_WIDTH;
    const int moved = pan_px - rest;
    int target = page;
    const bool flick_next = vel_x < -450 && moved < -20;
    const bool flick_back = vel_x > 450 && moved > 20;
    if (flick_back || moved > SCREEN_WIDTH / 6)
    {
      target = page - 1;
    }
    else if (flick_next || moved < -SCREEN_WIDTH / 6)
    {
      target = page + 1;
    }
    start_anim(target);
    history_scroll_arm = false;
    return;
  }
  const bool scrolled = history_scroll_arm && ady >= 12;
  history_scroll_arm = false;
  if (!scrolled && adx < 18 && ady < 18)
  {
    on_tap(touch_x, touch_y);
  }
}

#if !defined(SCREEN_SIM)
static const int TOUCH_SDA = 16;
static const int TOUCH_SCL = 15;
static const int TOUCH_RST = 18;
static const uint8_t TOUCH_ADDR = 0x38;

static void touch_hardware()
{
  static uint32_t last = 0;
  const uint32_t now = millis();
  if (now - last < 10)
  {
    return;
  }
  last = now;
  Wire.beginTransmission(TOUCH_ADDR);
  Wire.write(0x02);
  if (Wire.endTransmission(false) != 0)
  {
    if (touching)
    {
      pointer(touch_x, touch_y, 2);
    }
    return;
  }
  Wire.requestFrom(TOUCH_ADDR, static_cast<uint8_t>(5));
  if (Wire.available() < 5)
  {
    return;
  }
  const int points = Wire.read() & 0x0F;
  const int xh = Wire.read();
  const int xl = Wire.read();
  const int yh = Wire.read();
  const int yl = Wire.read();
  if (points == 0)
  {
    if (touching)
    {
      pointer(touch_x, touch_y, 2);
    }
    return;
  }
  const int raw_x = ((xh & 0x0F) << 8) | xl;
  const int raw_y = ((yh & 0x0F) << 8) | yl;
  const int x = raw_y;
  const int y = 319 - raw_x;
  pointer(x, y, touching ? 1 : 0);
}
#endif

bool screen_begin()
{
  last_touch_ms = millis();
  last_sample_ms = 0;
#if !defined(SCREEN_SIM)
  load_brightness();
  ledcAttach(PIN_BL, 20000, 8);
  apply_backlight();
  pinMode(TOUCH_RST, OUTPUT);
  digitalWrite(TOUCH_RST, LOW);
  delay(10);
  digitalWrite(TOUCH_RST, HIGH);
  delay(40);
  Wire.begin(TOUCH_SDA, TOUCH_SCL);
  Wire.setTimeOut(20);
#endif
  if (!lcd.init())
  {
    Serial.println("display init failed");
    return false;
  }
#if defined(SCREEN_SIM)
  lcd.setRotation(0);
#else
  lcd.setRotation(1);
#endif
  canvas.setPsram(true);
  canvas.setColorDepth(16);
  canvas.createSprite(SCREEN_WIDTH, SCREEN_HEIGHT);
  ready = true;
  dirty = true;
  screen_draw();
  return true;
}

void screen_set_identity(const char *id)
{
  if (!id)
  {
    return;
  }
  for (int i = 0; i < 8; ++i)
  {
    char letter = id[i];
    if (letter >= 'a' && letter <= 'z')
    {
      letter = static_cast<char>(letter - 'a' + 'A');
    }
    if (letter == '\0')
    {
      letter = '-';
    }
    device_id[i] = letter;
  }
  device_id[8] = '\0';
  std::snprintf(device_label, sizeof(device_label), "%.4s-%.4s", device_id, device_id + 4);
  dirty = true;
}

const char *screen_id()
{
  return device_id;
}

void screen_show_oarlocks(const ScreenOarlock *items, int count)
{
  if (count < 0)
  {
    count = 0;
  }
  if (count > OARLOCK_MAX)
  {
    count = OARLOCK_MAX;
  }
  bool same = count == oarlock_count;
  for (int i = 0; same && i < count; i++)
  {
    if (std::strcmp(items[i].name, oarlocks[i].name) != 0 || std::strcmp(items[i].target, oarlocks[i].target) != 0 ||
        std::strcmp(items[i].pairing, oarlocks[i].pairing) != 0 || items[i].access_point != oarlocks[i].access_point)
    {
      same = false;
    }
  }
  if (same)
  {
    return;
  }
  char kept[24] = "";
  if (oarlock_choice >= 0 && oarlock_choice < oarlock_count)
  {
    std::snprintf(kept, sizeof(kept), "%s", oarlocks[oarlock_choice].name);
  }
  oarlock_count = count;
  for (int i = 0; i < count; i++)
  {
    oarlocks[i] = items[i];
  }
  oarlock_choice = -1;
  if (kept[0] != '\0')
  {
    for (int i = 0; i < oarlock_count; i++)
    {
      if (std::strcmp(oarlocks[i].name, kept) == 0)
      {
        oarlock_choice = i;
        break;
      }
    }
  }
  dirty = true;
}

bool screen_take_oarlock(ScreenOarlock *out)
{
  if (!out || oarlock_choice < 0 || oarlock_choice >= oarlock_count)
  {
    return false;
  }
  *out = oarlocks[oarlock_choice];
  return true;
}

static char known_pairing[9] = "";

void screen_remember_pairing(const char *id)
{
  if (!id || std::strlen(id) != 8 || std::strcmp(known_pairing, id) == 0)
  {
    return;
  }
  std::snprintf(known_pairing, sizeof(known_pairing), "%s", id);
#if !defined(SCREEN_SIM)
  Preferences prefs;
  if (prefs.begin("screen", false))
  {
    prefs.putString("pairid", known_pairing);
    prefs.end();
  }
#endif
}

const char *screen_pairing_id()
{
  return known_pairing;
}

void screen_assign_pairing(const char *id)
{
  if (!id || std::strlen(id) != 8)
  {
    return;
  }
  screen_remember_pairing(id);
  if (oarlock_choice < 0 || oarlock_choice >= oarlock_count)
  {
    return;
  }
  if (std::strcmp(oarlocks[oarlock_choice].pairing, id) == 0)
  {
    return;
  }
  std::snprintf(oarlocks[oarlock_choice].pairing, sizeof(oarlocks[oarlock_choice].pairing), "%s", id);
  dirty = true;
}

void screen_set_pair(bool on, int seat, const char *boat, const char *team)
{
  char next_boat[LABEL_CAP] = "";
  char next_team[LABEL_CAP] = "";
  if (boat)
  {
    std::snprintf(next_boat, sizeof(next_boat), "%s", boat);
  }
  if (team)
  {
    std::snprintf(next_team, sizeof(next_team), "%s", team);
  }
  if (on)
  {
    unpair_pending = false;
#if !defined(SCREEN_SIM)
    screen_release_store(false);
#endif
  }
  if (paired == on && paired_seat == seat && std::strcmp(paired_boat, next_boat) == 0 &&
      std::strcmp(paired_team, next_team) == 0)
  {
    return;
  }
  const bool became = on && !paired;
  paired = on;
  paired_seat = seat;
  std::snprintf(paired_boat, sizeof(paired_boat), "%s", next_boat);
  std::snprintf(paired_team, sizeof(paired_team), "%s", next_team);
  if ((became || !on) && last_sample_ms == 0)
  {
    show_home();
  }
  dirty = true;
#if !defined(SCREEN_SIM)
  screen_pair_store(on, seat, next_boat, next_team);
#endif
}

bool screen_is_paired()
{
  return paired;
}

int screen_paired_seat()
{
  return paired_seat;
}

const char *screen_paired_boat()
{
  return paired_boat;
}

const char *screen_paired_team()
{
  return paired_team;
}

bool screen_unpair_pending()
{
  return unpair_pending;
}

void screen_hold_unpair()
{
  unpair_pending = true;
}

void screen_unpair_sent()
{
  unpair_pending = false;
}

void screen_set_link(bool connected)
{
  if (link_on != connected)
  {
    link_on = connected;
    dirty = true;
  }
}

void screen_set_battery(int percent, bool charging)
{
  if (percent < 0)
  {
    percent = 0;
  }
  if (percent > 100)
  {
    percent = 100;
  }
  if (battery_pct != percent || battery_charging != charging)
  {
    battery_pct = percent;
    battery_charging = charging;
    dirty = true;
  }
}

void screen_poll()
{
  if (!ready)
  {
    return;
  }
#if defined(SCREEN_SIM)
  int phase = 0;
  int x = 0;
  int y = 0;
  while (sim_touch_take(&phase, &x, &y))
  {
    pointer(x, y, phase);
  }
#else
  touch_hardware();
#endif
  service_record_hold();
  consider_sleep();
}

void screen_set_angle(float degrees)
{
  strain_angle = degrees;
  strain_angle_known = true;
}

void screen_note_sample()
{
  const uint32_t now = millis();
  const bool first = last_sample_ms == 0;
  last_sample_ms = now;
  static uint32_t last_draw = 0;
  if (first || now - last_draw >= GRAPH_FRAME_MS)
  {
    last_draw = now;
    live_dirty = true;
  }
  if (panel_off && !powered_off)
  {
    leave_sleep();
  }
}

void screen_draw()
{
  if (!ready || panel_off)
  {
    dirty = false;
    return;
  }
  sync_history();
  int hour = 0;
  int minute = 0;
  clock_now(&hour, &minute);
  static int drawn_hour = -2;
  static int drawn_minute = -2;
  if (hour != drawn_hour || minute != drawn_minute)
  {
    drawn_hour = hour;
    drawn_minute = minute;
    dirty = true;
  }
  step_anim();
  if (!dirty && !live_dirty)
  {
    return;
  }
  const uint32_t paint_started = micros();
  if (dirty || !paint_live())
  {
    paint();
  }
  else
  {
    live_dirty = false;
  }
#if !defined(SCREEN_SIM)
  session_log_note_paint(static_cast<uint32_t>(micros() - paint_started));
#endif
}

#if defined(SCREEN_SIM)
bool screen_copy_bgr(uint8_t *dst)
{
  if (!canvas.getBuffer())
  {
    return false;
  }
  canvas.readRectRGB(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, dst);
  return true;
}
#endif
