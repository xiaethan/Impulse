#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#if !defined(SCREEN_SIM)
#include <esp_now.h>
#include <BLEDevice.h>
#include <ESPmDNS.h>
#endif
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "chart.h"
#include "config.h"
#include "screen_ui.h"
#include "session_log.h"
#include "stroke.h"
#if !defined(SCREEN_SIM)
#include "screen_link.h"
#include "screen_server.h"
#endif

#if !defined(SCREEN_SIM)
#include "driver/usb_serial_jtag.h"
#include "esp_wifi.h"
#endif

/* Live chart. A JSON line on USB is one oarlock sample. A bare integer is a
   raw strain reading. The oarlock Wi-Fi server is polled for the same JSON. */

static char serial_line[384];
static size_t serial_len = 0;
#if !defined(SCREEN_SIM)
static const uint16_t STROKE_PORT = 4210;
static WiFiServer stroke_server(STROKE_PORT);
static constexpr int ESPNOW_QUEUE = 8;
static char espnow_queue[ESPNOW_QUEUE][220];
static volatile int espnow_head = 0;
static volatile int espnow_tail = 0;
static bool espnow_started = false;
static portMUX_TYPE espnow_mux = portMUX_INITIALIZER_UNLOCKED;
static WiFiClient stroke_client;
static char wifi_line[384];
static size_t wifi_len = 0;
#endif

static bool parse_sample(const char *text, int32_t *value)
{
  while (*text == ' ' || *text == '\t')
  {
    text++;
  }
  if (*text == '\0' || strcmp(text, "+") == 0 || strcmp(text, "-") == 0)
  {
    return false;
  }
  char *end = nullptr;
  long parsed = strtol(text, &end, 10);
  if (end == text || *end != '\0')
  {
    return false;
  }
  *value = static_cast<int32_t>(parsed);
  return true;
}

static const char *field_at(const char *body, const char *key)
{
  const char *found = std::strstr(body, key);
  if (!found)
  {
    return nullptr;
  }
  return found + std::strlen(key);
}

static bool parse_raw_field(const char *body, int32_t *value)
{
  const char *text = field_at(body, "\"raw\":");
  if (!text || std::strncmp(text, "null", 4) == 0)
  {
    return false;
  }
  char *end = nullptr;
  const long parsed = strtol(text, &end, 10);
  if (end == text)
  {
    return false;
  }
  *value = static_cast<int32_t>(parsed);
  return true;
}

static bool parse_float_field(const char *body, const char *key, float *value)
{
  const char *text = field_at(body, key);
  if (!text || std::strncmp(text, "null", 4) == 0)
  {
    return false;
  }
  char *end = nullptr;
  const float parsed = std::strtof(text, &end);
  if (end == text)
  {
    return false;
  }
  *value = parsed;
  return true;
}

static void copy_json_string(const char *body, const char *key, char *out, size_t out_n);

static bool parse_clock_field(const char *body, const char *key, int *value)
{
  const char *text = field_at(body, key);
  if (!text)
  {
    return false;
  }
  *value = std::atoi(text);
  return true;
}

static void apply_sample(const char *body)
{
  int32_t value = 0;
  float angle = 0.0f;
  float ax = 0.0f;
  float ay = 0.0f;
  float az = 0.0f;
  float gx = 0.0f;
  float gy = 0.0f;
  float gz = 0.0f;
  uint8_t present = 0;
  if (parse_raw_field(body, &value))
  {
    present |= SESSION_HAS_RAW;
  }
  if (parse_float_field(body, "\"angle\":", &angle))
  {
    present |= SESSION_HAS_ANGLE;
    screen_set_angle(angle);
  }
  if (parse_float_field(body, "\"ax\":", &ax))
  {
    present |= SESSION_HAS_AX;
  }
  if (parse_float_field(body, "\"ay\":", &ay))
  {
    present |= SESSION_HAS_AY;
  }
  if (parse_float_field(body, "\"az\":", &az))
  {
    present |= SESSION_HAS_AZ;
  }
  if (parse_float_field(body, "\"gx\":", &gx))
  {
    present |= SESSION_HAS_GX;
  }
  if (parse_float_field(body, "\"gy\":", &gy))
  {
    present |= SESSION_HAS_GY;
  }
  if (parse_float_field(body, "\"gz\":", &gz))
  {
    present |= SESSION_HAS_GZ;
  }
  if (present == 0)
  {
    return;
  }
  const uint32_t at = millis();
  if (present & SESSION_HAS_RAW)
  {
    stroke_push(at, value, angle, ax, ay, az, gx, gy, gz);
    chart_push_at(at, value);
  }
  session_log_sample(at, value, angle, ax, ay, az, gx, gy, gz, stroke_metrics().power_w, present);
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (parse_clock_field(body, "\"h\":", &hour) && parse_clock_field(body, "\"m\":", &minute))
  {
    if (!parse_clock_field(body, "\"s\":", &second))
    {
      second = 0;
    }
    screen_set_clock(hour, minute, second);
  }
  char pairing[9];
  copy_json_string(body, "\"id\":\"", pairing, sizeof(pairing));
  if (std::strlen(pairing) == 8)
  {
    screen_assign_pairing(pairing);
  }
  if (std::strstr(body, "\"seat\":") != nullptr)
  {
    int seat = 0;
    parse_clock_field(body, "\"seat\":", &seat);
    char boat[81];
    char team[81];
    copy_json_string(body, "\"boat\":\"", boat, sizeof(boat));
    copy_json_string(body, "\"team\":\"", team, sizeof(team));
    screen_set_pair(seat > 0, seat, boat, team);
  }
}

static void poll_serial()
{
  while (Serial.available() > 0)
  {
    char c = static_cast<char>(Serial.read());
    if (c == '\n' || c == '\r')
    {
      if (serial_len == 0)
      {
        continue;
      }
      serial_line[serial_len] = '\0';
      serial_len = 0;
      if (std::strcmp(serial_line, "?") == 0)
      {
        Serial.print("screen ");
        Serial.println(screen_id());
        continue;
      }
      if (serial_line[0] == '{')
      {
        apply_sample(serial_line);
      }
      else
      {
        int32_t value = 0;
        if (parse_sample(serial_line, &value))
        {
          chart_push_at(millis(), value);
        }
      }
      continue;
    }
    if (serial_len + 1 < sizeof(serial_line))
    {
      serial_line[serial_len++] = c;
    }
    else
    {
      serial_len = 0;
    }
  }
}

static void fetch_sample(const char *url)
{
  static uint32_t last_get = 0;
  const uint32_t now = millis();
  if (now - last_get < 1000)
  {
    return;
  }
  last_get = now;
  HTTPClient http;
  http.setConnectTimeout(100);
  http.setTimeout(100);
  if (!http.begin(url))
  {
    return;
  }
#if !defined(SCREEN_SIM)
  http.addHeader("X-Screen-Id", screen_id());
#endif
  const int code = http.GET();
  if (code == 200)
  {
    const String body = http.getString();
    apply_sample(body.c_str());
#if !defined(SCREEN_SIM)
    static uint32_t last_note = 0;
    if (now - last_note >= 1000)
    {
      last_note = now;
      int32_t raw = 0;
      parse_raw_field(body.c_str(), &raw);
      Serial.print("strain ");
      Serial.println(raw);
    }
#endif
  }
#if !defined(SCREEN_SIM)
  else
  {
    static int last_code = 0;
    static uint32_t last_note = 0;
    if (code != last_code || now - last_note >= 2000)
    {
      last_code = code;
      last_note = now;
      Serial.print("oarlock data ");
      Serial.println(code);
    }
  }
#endif
  http.end();
}

#if !defined(SCREEN_SIM)
static const char *OARLOCK_BLE_SERVICE = "c3b11a40-7e2d-4b8f-9a11-6d5e4c3b2a20";
static const char *OARLOCK_BLE_SAMPLE = "c3b11a40-7e2d-4b8f-9a11-6d5e4c3b2a21";

static bool oarlock_named(const char *name)
{
  return std::strncmp(name, "Oarlock", 7) == 0;
}

static bool test_oarlock_named(const char *name)
{
  return std::strcmp(name, "test-oarlock-mac") == 0 || std::strncmp(name, "test-oarlock-", 13) == 0;
}

static bool pairing_code(const uint8_t *data, size_t length, char *out)
{
  static const char alphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
  if (!data || length < 8)
  {
    return false;
  }
  for (size_t start = 0; start + 8 <= length; start++)
  {
    bool ok = true;
    for (int k = 0; k < 8; k++)
    {
      if (!std::strchr(alphabet, static_cast<char>(data[start + k])))
      {
        ok = false;
        break;
      }
    }
    if (ok)
    {
      std::memcpy(out, data + start, 8);
      out[8] = '\0';
      return true;
    }
  }
  return false;
}

static bool remember_oarlock(ScreenOarlock *items, int *count, const char *name, const char *target, bool access_point, const char *pairing = "")
{
  if (!name || name[0] == '\0' || *count >= 5)
  {
    return false;
  }
  for (int i = 0; i < *count; i++)
  {
    if (std::strcmp(items[i].name, name) == 0)
    {
      if (pairing && pairing[0] != '\0' && items[i].pairing[0] == '\0')
      {
        std::snprintf(items[i].pairing, sizeof(items[i].pairing), "%s", pairing);
      }
      return false;
    }
  }
  ScreenOarlock *item = &items[*count];
  std::snprintf(item->name, sizeof(item->name), "%s", name);
  std::snprintf(item->target, sizeof(item->target), "%s", target);
  std::snprintf(item->pairing, sizeof(item->pairing), "%s", pairing ? pairing : "");
  item->access_point = access_point;
  *count += 1;
  return true;
}

/* Nearby oarlock networks, plus oarlock endpoints advertised on the network
   the screen is already using. Nothing is joined until the pairing screen
   is tapped. */
static void seek_oarlocks()
{
  static bool scan_open = false;
  static uint32_t scan_started = 0;
  static uint32_t mdns_looked = 0;
  static bool mdns_started = false;
  static ScreenOarlock wifi_found[5];
  static int wifi_count = 0;
  static ScreenOarlock net_found[5];
  static int net_count = 0;
  static ScreenOarlock ble_found[5];
  static int ble_count = 0;
  static uint32_t ble_looked = 0;
  const uint32_t now = millis();
  if (!scan_open)
  {
    if (scan_started == 0 || now - scan_started >= 8000)
    {
      WiFi.scanNetworks(true, false, false, 80);
      scan_open = true;
      scan_started = now;
    }
  }
  else
  {
    const int16_t found = WiFi.scanComplete();
    if (found != WIFI_SCAN_RUNNING)
    {
      scan_open = false;
      wifi_count = 0;
      if (found > 0)
      {
        for (int i = 0; i < found; i++)
        {
          char name[24];
          std::snprintf(name, sizeof(name), "%s", WiFi.SSID(i).c_str());
          if (oarlock_named(name))
          {
            int channel = WiFi.channel(i);
            if (channel < 1 || channel > 13)
            {
              channel = 1;
            }
            char target[16];
            std::snprintf(target, sizeof(target), "espnow:%d", channel);
            remember_oarlock(wifi_found, &wifi_count, name, target, false);
          }
        }
      }
      WiFi.scanDelete();
    }
  }
  if (wifi_count == 0 && !scan_open && WiFi.status() == WL_CONNECTED && !oarlock_named(WiFi.SSID().c_str()) &&
      (mdns_looked == 0 || now - mdns_looked >= 15000))
  {
    mdns_looked = now;
    net_count = 0;
    if (!mdns_started)
    {
      mdns_started = MDNS.begin("impulse-screen");
    }
    if (mdns_started)
    {
      const int services = MDNS.queryService("oarlock", "tcp");
      for (int i = 0; i < services; i++)
      {
        String label = MDNS.instanceName(i);
        if (label.length() == 0)
        {
          label = MDNS.hostname(i);
        }
        if (label.length() == 0)
        {
          label = "Oarlock";
        }
        char url[64];
        std::snprintf(url, sizeof(url), "http://%s:%u/data", MDNS.address(i).toString().c_str(), static_cast<unsigned>(MDNS.port(i)));
        remember_oarlock(net_found, &net_count, label.c_str(), url, false);
      }
    }
  }
  if (wifi_count == 0 && !scan_open && (ble_looked == 0 || now - ble_looked >= 12000))
  {
    ble_looked = now;
    ble_count = 0;
    BLEAdvertising *advertising = BLEDevice::getAdvertising();
    advertising->stop();
    BLEScan *scan = BLEDevice::getScan();
    scan->setActiveScan(true);
    scan->setInterval(100);
    scan->setWindow(99);
    BLEScanResults *results = scan->start(1, false);
    if (results)
    {
      for (int i = 0; i < results->getCount(); i++)
      {
        BLEAdvertisedDevice device = results->getDevice(i);
        if (!device.haveName())
        {
          continue;
        }
        char name[24];
        std::snprintf(name, sizeof(name), "%s", device.getName().c_str());
        if (!test_oarlock_named(name))
        {
          continue;
        }
        char target[48];
        std::snprintf(target, sizeof(target), "ble:%s", device.getAddress().toString().c_str());
        char pairing[9] = "";
        if (device.haveManufacturerData())
        {
          const String raw = device.getManufacturerData();
          pairing_code(reinterpret_cast<const uint8_t *>(raw.c_str()), raw.length(), pairing);
        }
        if (pairing[0] == '\0')
        {
          pairing_code(reinterpret_cast<const uint8_t *>(name), std::strlen(name), pairing);
        }
        remember_oarlock(ble_found, &ble_count, name, target, false, pairing);
      }
    }
    scan->clearResults();
    advertising->start();
  }
  ScreenOarlock items[5];
  int count = 0;
  for (int i = 0; i < wifi_count; i++)
  {
    remember_oarlock(items, &count, wifi_found[i].name, wifi_found[i].target, true, wifi_found[i].pairing);
  }
  for (int i = 0; i < net_count; i++)
  {
    remember_oarlock(items, &count, net_found[i].name, net_found[i].target, false, net_found[i].pairing);
  }
  for (int i = 0; i < ble_count; i++)
  {
    remember_oarlock(items, &count, ble_found[i].name, ble_found[i].target, false, ble_found[i].pairing);
  }
  screen_show_oarlocks(items, count);
}

static constexpr int BLE_QUEUE = 16;
static char ble_queue[BLE_QUEUE][384];
static volatile int ble_head = 0;
static volatile int ble_tail = 0;
static bool ble_held = false;
static BLEClient *ble_client = nullptr;

static void ble_notify(BLERemoteCharacteristic *, uint8_t *data, size_t length, bool)
{
  if (!data || length == 0)
  {
    return;
  }
  if (length >= sizeof(ble_queue[0]))
  {
    length = sizeof(ble_queue[0]) - 1;
  }
  const int next = (ble_head + 1) % BLE_QUEUE;
  if (next == ble_tail)
  {
    return;
  }
  std::memcpy(ble_queue[ble_head], data, length);
  ble_queue[ble_head][length] = '\0';
  ble_head = next;
}

static void release_ble_oarlock()
{
  if (!ble_held)
  {
    return;
  }
  ble_head = 0;
  ble_tail = 0;
  ble_held = false;
  if (ble_client && ble_client->isConnected())
  {
    ble_client->disconnect();
  }
  BLEDevice::getAdvertising()->start();
}

static void pull_ble_oarlock(const char *address)
{
  while (ble_tail != ble_head)
  {
    char copy[384];
    std::memcpy(copy, ble_queue[ble_tail], sizeof(copy));
    ble_tail = (ble_tail + 1) % BLE_QUEUE;
    apply_sample(copy);
  }
  if (ble_client && ble_client->isConnected())
  {
    return;
  }
  ble_held = true;
  BLEDevice::getAdvertising()->stop();
  BLEDevice::getScan()->stop();
  if (!ble_client)
  {
    ble_client = BLEDevice::createClient();
  }
  if (!ble_client || !ble_client->connect(BLEAddress(address)))
  {
    return;
  }
  ble_client->setMTU(247);
  BLERemoteService *service = ble_client->getService(OARLOCK_BLE_SERVICE);
  if (!service)
  {
    ble_client->disconnect();
    return;
  }
  BLERemoteCharacteristic *sample = service->getCharacteristic(OARLOCK_BLE_SAMPLE);
  if (!sample)
  {
    ble_client->disconnect();
    return;
  }
  sample->registerForNotify(ble_notify);
}
#endif

#if !defined(SCREEN_SIM)
static void espnow_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
  (void)info;
  if (!data || len <= 0)
  {
    return;
  }
  if (len >= static_cast<int>(sizeof(espnow_queue[0])))
  {
    len = static_cast<int>(sizeof(espnow_queue[0])) - 1;
  }
  portENTER_CRITICAL(&espnow_mux);
  const int next = (espnow_head + 1) % ESPNOW_QUEUE;
  if (next != espnow_tail)
  {
    std::memcpy(espnow_queue[espnow_head], data, static_cast<size_t>(len));
    espnow_queue[espnow_head][len] = '\0';
    espnow_head = next;
  }
  portEXIT_CRITICAL(&espnow_mux);
}

static void espnow_start()
{
  if (espnow_started)
  {
    return;
  }
  if (esp_now_init() != ESP_OK)
  {
    Serial.println("esp-now failed");
    return;
  }
  esp_now_register_recv_cb(espnow_recv);
  esp_now_peer_info_t peer = {};
  const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  std::memcpy(peer.peer_addr, broadcast, 6);
  peer.channel = 0;
  peer.encrypt = false;
  peer.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&peer);
  espnow_started = true;
  Serial.println("esp-now client");
}

static void espnow_listen(int channel)
{
  if (channel < 1 || channel > 13)
  {
    channel = 1;
  }
  screen_link_pause();
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING)
  {
    esp_wifi_scan_stop();
  }
  if (WiFi.status() == WL_CONNECTED)
  {
    WiFi.disconnect(false);
  }
  WiFi.setSleep(false);
  uint8_t primary = 0;
  wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_channel(&primary, &second);
  if (primary != channel)
  {
    esp_wifi_set_channel(static_cast<uint8_t>(channel), WIFI_SECOND_CHAN_NONE);
    Serial.print("esp-now listen ");
    Serial.println(channel);
  }
  espnow_start();
  static uint32_t last_note = 0;
  const uint32_t now = millis();
  for (int i = 0; i < ESPNOW_QUEUE; i++)
  {
    char copy[220];
    portENTER_CRITICAL(&espnow_mux);
    if (espnow_tail == espnow_head)
    {
      portEXIT_CRITICAL(&espnow_mux);
      break;
    }
    std::memcpy(copy, espnow_queue[espnow_tail], sizeof(copy));
    espnow_tail = (espnow_tail + 1) % ESPNOW_QUEUE;
    portEXIT_CRITICAL(&espnow_mux);
    if (copy[0] != '{')
    {
      continue;
    }
    apply_sample(copy);
    if (now - last_note >= 1000)
    {
      last_note = now;
      int32_t raw = 0;
      float angle = 0.0f;
      parse_raw_field(copy, &raw);
      parse_float_field(copy, "\"angle\":", &angle);
      Serial.print("strain ");
      Serial.print(raw);
      Serial.print(" angle ");
      Serial.println(angle, 1);
    }
  }
}
#endif

static void poll_oarlock()
{
#if defined(SCREEN_SIM)
  if (WiFi.status() != WL_CONNECTED)
  {
    static uint32_t last_join = 0;
    const uint32_t now = millis();
    if (now - last_join >= 5000)
    {
      last_join = now;
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
    return;
  }
  fetch_sample(OARLOCK_URL);
#else
  static bool espnow_held = false;
  ScreenOarlock chosen;
  if (!screen_take_oarlock(&chosen))
  {
    if (espnow_held)
    {
      espnow_held = false;
      screen_link_resume();
    }
    release_ble_oarlock();
    seek_oarlocks();
    return;
  }
  if (std::strncmp(chosen.target, "espnow:", 7) == 0)
  {
    espnow_held = true;
    espnow_listen(std::atoi(chosen.target + 7));
    return;
  }
  if (espnow_held)
  {
    espnow_held = false;
    screen_link_resume();
  }
  if (std::strncmp(chosen.target, "ble:", 4) == 0)
  {
    pull_ble_oarlock(chosen.target + 4);
    return;
  }
  if (WiFi.status() != WL_CONNECTED)
  {
    return;
  }
  fetch_sample(chosen.target);
#endif
}

static void poll_time()
{
#if !defined(SCREEN_SIM)
  if (WiFi.status() != WL_CONNECTED)
  {
    return;
  }
  const time_t wall = time(nullptr);
  if (wall > 1700000000)
  {
    if (!screen_clock_is_set())
    {
      struct tm local_time
      {
      };
      localtime_r(&wall, &local_time);
      screen_set_clock(local_time.tm_hour, local_time.tm_min, local_time.tm_sec);
    }
    return;
  }
  static bool started = false;
  if (!started)
  {
    configTzTime("EST5EDT,M3.2.0,M11.1.0", "pool.ntp.org", "time.nist.gov");
    started = true;
  }
  if (screen_clock_is_set())
  {
    return;
  }
  static uint32_t last = 0;
  const uint32_t now_ms = millis();
  if (now_ms - last < 1000)
  {
    return;
  }
  last = now_ms;
  const time_t now = time(nullptr);
  if (now < 1700000000)
  {
    return;
  }
  struct tm local_time
  {
  };
  localtime_r(&now, &local_time);
  screen_set_clock(local_time.tm_hour, local_time.tm_min, local_time.tm_sec);
#endif
}

static void make_screen_id(char out[9])
{
  static const char alphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
#if defined(SCREEN_SIM)
  (void)alphabet;
  out[0] = '\0';
#else
  uint64_t mac = ESP.getEfuseMac();
  for (int i = 0; i < 8; ++i)
  {
    out[i] = alphabet[mac & 31];
    mac >>= 5;
  }
  out[8] = '\0';
#endif
}

static void copy_json_string(const char *body, const char *key, char *out, size_t out_n)
{
  out[0] = '\0';
  const char *found = strstr(body, key);
  if (!found)
  {
    return;
  }
  found += strlen(key);
  size_t i = 0;
  while (found[i] != '\0' && found[i] != '"' && i + 1 < out_n)
  {
    out[i] = found[i];
    i++;
  }
  out[i] = '\0';
}

static void poll_power()
{
#if !defined(SCREEN_SIM)
  static uint32_t last = 0;
  const uint32_t now = millis();
  if (now - last < 1000)
  {
    return;
  }
  last = now;
  const int millivolts = analogReadMilliVolts(PIN_BAT_ADC) * 2;
  int percent = (millivolts - 3400) * 100 / 800;
  if (percent < 0)
  {
    percent = 0;
  }
  if (percent > 100)
  {
    percent = 100;
  }
  screen_set_battery(percent, usb_serial_jtag_is_connected());
#else
  (void)0;
#endif
}

static void poll_pair()
{
#if defined(SCREEN_SIM)
  return;
#endif
  ScreenOarlock chosen;
  if (screen_take_oarlock(&chosen))
  {
    return;
  }
  if (WiFi.status() != WL_CONNECTED || screen_id()[0] == '\0' || screen_id()[0] == '-')
  {
    return;
  }
  static uint32_t last = 0;
  const uint32_t now = millis();
  const uint32_t wait = screen_unpair_pending() ? 500 : 1500;
  if (now - last < wait)
  {
    return;
  }
  last = now;

  char url[96];
  std::snprintf(url, sizeof(url), "%s/api/screens/%s%s", DASHBOARD_ORIGIN, screen_id(), screen_unpair_pending() ? "/unpair" : "");
  HTTPClient http;
  http.setTimeout(400);
  if (!http.begin(url))
  {
    return;
  }
  int code = 0;
  if (screen_unpair_pending())
  {
    code = http.POST(String(""));
    http.end();
    if (code == 200)
    {
      screen_unpair_sent();
      screen_set_pair(false, 0, "");
    }
    return;
  }
  code = http.GET();
  if (code != 200)
  {
    http.end();
    return;
  }
  const String body = http.getString();
  http.end();
  const bool on = body.indexOf("\"paired\":true") >= 0;
  int seat = 0;
  const int seat_key = body.indexOf("\"seat\":");
  if (seat_key >= 0)
  {
    seat = atoi(body.c_str() + seat_key + 7);
  }
  char boat[81];
  char team[81];
  copy_json_string(body.c_str(), "\"boat\":\"", boat, sizeof(boat));
  copy_json_string(body.c_str(), "\"team\":\"", team, sizeof(team));
  screen_set_pair(on, seat, boat, team);
}

#if !defined(SCREEN_SIM)
static void stroke_wifi_begin()
{
  stroke_server.begin();
}

static void poll_wifi_samples()
{
  if (!stroke_client || !stroke_client.connected())
  {
    WiFiClient next = stroke_server.accept();
    if (!next)
    {
      return;
    }
    stroke_client = next;
    stroke_client.setTimeout(0);
    stroke_client.print("screen ");
    stroke_client.println(screen_id());
    wifi_len = 0;
  }
  while (stroke_client.available() > 0)
  {
    const char c = static_cast<char>(stroke_client.read());
    if (c == '\n' || c == '\r')
    {
      if (wifi_len == 0)
      {
        continue;
      }
      wifi_line[wifi_len] = '\0';
      wifi_len = 0;
      if (std::strcmp(wifi_line, "?") == 0)
      {
        stroke_client.print("screen ");
        stroke_client.println(screen_id());
        continue;
      }
      if (wifi_line[0] == '{')
      {
        apply_sample(wifi_line);
      }
      continue;
    }
    if (wifi_len + 1 < sizeof(wifi_line))
    {
      wifi_line[wifi_len++] = c;
    }
    else
    {
      wifi_len = 0;
    }
  }
}
#endif

void setup()
{
#if !defined(SCREEN_SIM)
  Serial.setRxBufferSize(2048);
#endif
  Serial.begin(115200);

#if defined(SCREEN_SIM)
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
#else
  char id[9];
  make_screen_id(id);
  screen_set_identity(id);
  screen_server_begin();
  screen_link_begin();
  stroke_wifi_begin();
  espnow_start();
  session_log_begin();
  pinMode(PIN_BAT_ADC, INPUT);
#endif

  delay(300);
  if (!screen_begin())
  {
    return;
  }
#if defined(SCREEN_SIM)
  screen_set_pair(true, 3, "The England", "P150");
#endif
  Serial.print("screen ");
  Serial.println(screen_id());
  Serial.println("display ready");
}

void loop()
{
  const uint32_t loop_started = micros();
  screen_poll();
  poll_serial();
#if !defined(SCREEN_SIM)
  poll_wifi_samples();
  screen_link_poll();
#endif
  session_log_poll();
  poll_oarlock();
  poll_time();
  poll_power();
  poll_pair();
  screen_set_link(WiFi.status() == WL_CONNECTED);
  screen_draw();
#if !defined(SCREEN_SIM)
  session_log_note_loop(static_cast<uint32_t>(micros() - loop_started));
#endif
}
