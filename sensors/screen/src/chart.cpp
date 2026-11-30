#include <Arduino.h>
#include <cstdlib>

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "chart.h"
#include "config.h"
#include "screen_ui.h"

/* Freenove FNK0104, 4.0 inch: ST7796 on SPI.
   SCLK 12, MOSI 11, MISO 13, CS 10, DC 46, backlight 45 (high = on).
   Reset is shared with the ESP32-S3. */

class LGFX : public lgfx::LGFX_Device
{
#if defined(SCREEN_SIM)
  /* Same drawing commands as the board. The panel is only here so init
     succeeds; the sprite is what the browser shows. */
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

static const uint16_t COLOR_BG = 0xFFFF;
static const uint16_t COLOR_GRID = 0xE75E;
static const uint16_t COLOR_LINE = 0x2B5F;
static const uint16_t COLOR_AXIS = 0x8410;
static const uint16_t COLOR_TEXT = 0x0000;

static const int PLOT_LEFT = 64;
static const int PLOT_RIGHT = 468;
static const int PLOT_TOP = 36;
static const int PLOT_BOTTOM = 292;

struct Sample
{
  uint32_t ms;
  int32_t value;
};

static constexpr size_t SAMPLE_CAP = 640;
static Sample samples[SAMPLE_CAP];
static size_t sample_count = 0;
static size_t sample_next = 0;

static bool chart_ready = false;
static bool chart_frozen = false;
static uint32_t frozen_now = 0;
static uint32_t last_rx_ms = 0;

static const uint16_t COLOR_LIVE = 0x07E0;
static const uint16_t COLOR_IDLE = 0xF800;
static const uint32_t LIVE_HOLD_MS = 1500;

void chart_push_at(uint32_t ms, int32_t value)
{
  last_rx_ms = millis();
  screen_note_sample();
  samples[sample_next].ms = ms;
  samples[sample_next].value = value;
  sample_next = (sample_next + 1) % SAMPLE_CAP;
  if (sample_count < SAMPLE_CAP)
  {
    sample_count++;
  }
}

size_t chart_take(uint32_t now, uint32_t window_ms, ChartSample *out, size_t cap)
{
  if (out == nullptr || cap == 0)
  {
    return 0;
  }
  const size_t start = (sample_count == SAMPLE_CAP) ? sample_next : 0;
  size_t count = 0;
  for (size_t i = 0; i < sample_count && count < cap; i++)
  {
    const Sample &sample = samples[(start + i) % SAMPLE_CAP];
    if (now - sample.ms > window_ms)
    {
      continue;
    }
    out[count].age_ms = now - sample.ms;
    out[count].value = sample.value;
    count++;
  }
  return count;
}

void chart_freeze()
{
  chart_frozen = true;
  frozen_now = millis();
}

static bool in_window(uint32_t sample_ms, uint32_t now)
{
  return (now - sample_ms) <= static_cast<uint32_t>(WINDOW_SECONDS) * 1000U;
}

static int x_of(uint32_t sample_ms, uint32_t now)
{
  const uint32_t window_ms = static_cast<uint32_t>(WINDOW_SECONDS) * 1000U;
  uint32_t age = now - sample_ms;
  if (age > window_ms)
  {
    age = window_ms;
  }
  const uint32_t from_left = window_ms - age;
  const int width = PLOT_RIGHT - PLOT_LEFT;
  return PLOT_LEFT + static_cast<int>((static_cast<int64_t>(from_left) * width) / window_ms);
}

static int y_of(int32_t value, int32_t ymin, int32_t ymax)
{
  if (ymax == ymin)
  {
    return (PLOT_TOP + PLOT_BOTTOM) / 2;
  }
  const int64_t span = static_cast<int64_t>(ymax) - ymin;
  const int64_t num = (static_cast<int64_t>(value) - ymin) * (PLOT_BOTTOM - PLOT_TOP);
  int y = PLOT_BOTTOM - static_cast<int>(num / span);
  if (y < PLOT_TOP)
  {
    y = PLOT_TOP;
  }
  if (y > PLOT_BOTTOM)
  {
    y = PLOT_BOTTOM;
  }
  return y;
}

static void limits_for(uint32_t now, int32_t *ymin, int32_t *ymax, size_t *visible)
{
  const size_t start = (sample_count == SAMPLE_CAP) ? sample_next : 0;
  int32_t low = 0;
  int32_t high = 0;
  size_t shown = 0;
  for (size_t i = 0; i < sample_count; i++)
  {
    const Sample &sample = samples[(start + i) % SAMPLE_CAP];
    if (!in_window(sample.ms, now))
    {
      continue;
    }
    if (shown == 0 || sample.value < low)
    {
      low = sample.value;
    }
    if (shown == 0 || sample.value > high)
    {
      high = sample.value;
    }
    shown++;
  }
  *visible = shown;
  if (shown == 0)
  {
    *ymin = -1;
    *ymax = 1;
    return;
  }
  const int32_t span = high - low;
  int32_t pad = span / 10;
  if (pad == 0)
  {
    pad = static_cast<int32_t>(abs(low) / 1000);
    if (pad < 1)
    {
      pad = 1;
    }
  }
  *ymin = low - pad;
  *ymax = high + pad;
}

static void draw_chart()
{
  const uint32_t now = chart_frozen ? frozen_now : millis();
  int32_t ymin = -1;
  int32_t ymax = 1;
  size_t visible = 0;
  limits_for(now, &ymin, &ymax, &visible);

  lgfx::LovyanGFX *out = canvas.getBuffer() ? static_cast<lgfx::LovyanGFX *>(&canvas) : static_cast<lgfx::LovyanGFX *>(&lcd);
  out->fillScreen(COLOR_BG);
  out->setTextColor(COLOR_TEXT, COLOR_BG);

  char title[32];
  snprintf(title, sizeof(title), "Last %d seconds", WINDOW_SECONDS);
  out->setTextSize(2);
  out->setTextDatum(textdatum_t::top_center);
  out->drawString(title, SCREEN_WIDTH / 2, 8);

  out->setTextSize(1);
  out->setTextDatum(textdatum_t::top_left);
  out->drawString("Raw value", 8, PLOT_TOP - 16);
  out->setTextDatum(textdatum_t::top_center);
  out->drawString("Time", (PLOT_LEFT + PLOT_RIGHT) / 2, PLOT_BOTTOM + 16);

  const int y_ticks = 4;
  out->setTextDatum(textdatum_t::middle_right);
  for (int i = 0; i <= y_ticks; i++)
  {
    const int64_t value = static_cast<int64_t>(ymin) +
                          ((static_cast<int64_t>(ymax) - ymin) * i) / y_ticks;
    const int y = y_of(static_cast<int32_t>(value), ymin, ymax);
    out->drawFastHLine(PLOT_LEFT, y, PLOT_RIGHT - PLOT_LEFT, COLOR_GRID);
    char label[16];
    snprintf(label, sizeof(label), "%ld", static_cast<long>(value));
    out->drawString(label, PLOT_LEFT - 6, y);
  }

  out->setTextDatum(textdatum_t::top_center);
  for (int sec = 0; sec <= WINDOW_SECONDS; sec += 3)
  {
    const int x = PLOT_LEFT + ((PLOT_RIGHT - PLOT_LEFT) * sec) / WINDOW_SECONDS;
    out->drawFastVLine(x, PLOT_TOP, PLOT_BOTTOM - PLOT_TOP, COLOR_GRID);
    char label[8];
    if (sec == WINDOW_SECONDS)
    {
      snprintf(label, sizeof(label), "now");
    }
    else
    {
      snprintf(label, sizeof(label), "-%ds", WINDOW_SECONDS - sec);
    }
    out->drawString(label, x, PLOT_BOTTOM + 6);
  }

  out->drawRect(PLOT_LEFT, PLOT_TOP, PLOT_RIGHT - PLOT_LEFT, PLOT_BOTTOM - PLOT_TOP, COLOR_AXIS);

  const size_t start = (sample_count == SAMPLE_CAP) ? sample_next : 0;
  bool have_prev = false;
  int prev_x = 0;
  int prev_y = 0;
  for (size_t i = 0; i < sample_count; i++)
  {
    const Sample &sample = samples[(start + i) % SAMPLE_CAP];
    if (!in_window(sample.ms, now))
    {
      continue;
    }
    const int x = x_of(sample.ms, now);
    const int y = y_of(sample.value, ymin, ymax);
    if (have_prev)
    {
      out->drawWideLine(prev_x, prev_y, x, y, 1, COLOR_LINE);
    }
    else if (visible == 1)
    {
      out->fillCircle(x, y, 2, COLOR_LINE);
    }
    prev_x = x;
    prev_y = y;
    have_prev = true;
  }

  const bool live = !chart_frozen && last_rx_ms != 0 && (millis() - last_rx_ms) < LIVE_HOLD_MS;
  const uint16_t state = live ? COLOR_LIVE : COLOR_IDLE;
  const int mark_x = SCREEN_WIDTH - 22;
  const int mark_y = 18;
  out->fillCircle(mark_x, mark_y, 8, state);
  out->setTextSize(2);
  out->setTextColor(state, COLOR_BG);
  out->setTextDatum(textdatum_t::middle_right);
  out->drawString("Live", mark_x - 14, mark_y);

  if (canvas.getBuffer())
  {
#if !defined(SCREEN_SIM)
    canvas.pushSprite(0, 0);
#endif
  }
}

#if defined(SCREEN_SIM)
bool chart_copy_bgr(uint8_t *dst)
{
  if (!canvas.getBuffer())
  {
    return false;
  }
  canvas.readRectRGB(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, dst);
  return true;
}
#endif

bool chart_begin()
{
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_BL, HIGH);
  if (!lcd.init())
  {
    Serial.println("display init failed");
    return false;
  }
  lcd.setRotation(1);
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_BL, HIGH);
  canvas.setPsram(true);
  canvas.setColorDepth(16);
  canvas.createSprite(SCREEN_WIDTH, SCREEN_HEIGHT);
  chart_ready = true;
  chart_draw();
  return true;
}

void chart_draw()
{
  if (!chart_ready)
  {
    return;
  }
  static uint32_t last_draw = 0;
  const uint32_t now = millis();
  if (now - last_draw < REFRESH_MS)
  {
    return;
  }
  last_draw = now;
  draw_chart();
}
