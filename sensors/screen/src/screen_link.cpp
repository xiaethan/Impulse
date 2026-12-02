#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <Preferences.h>
#include <WiFi.h>

#include <sys/time.h>

#include <esp_sntp.h>

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "config.h"
#include "screen_link.h"
#include "screen_ui.h"

static const char *SERVICE_UUID = "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a10";
static const char *PROVISION_UUID = "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a11";
static const char *STATUS_UUID = "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a12";

static char saved_ssid[33] = "";
static char saved_pass[65] = "";
static char saved_url[96] = "";
static char ws_host[64] = "";
static char ws_path[64] = "/api/screen-link";
static uint16_t ws_port = 80;
static bool ws_secure = false;

static bool want_dashboard = false;
static uint32_t dashboard_since = 0;
static char pending[256];
static volatile bool has_pending = false;

static WiFiClient client;
static bool ws_open = false;
static bool sent_state = false;
static volatile bool resend_state = false;
static char link_device[33] = "";
static bool sent_paired = false;
static int sent_seat = -1;
static char sent_boat[81] = "";
static char sent_team[81] = "";
static char sent_ip[16] = "";
static uint8_t rx[640];
static size_t rx_len = 0;
static uint32_t last_socket = 0;
static uint32_t last_ping = 0;

static BLECharacteristic *status_char = nullptr;
static char status_note[80] = "{\"stage\":\"ready\"}";
static bool status_dirty = false;

static bool json_string(const char *body, const char *key, char *out, size_t cap)
{
  const char *found = std::strstr(body, key);
  if (!found)
  {
    out[0] = '\0';
    return false;
  }
  found += std::strlen(key);
  size_t used = 0;
  while (*found && *found != '"' && used + 1 < cap)
  {
    if (*found == '\\' && found[1])
    {
      found++;
    }
    out[used++] = *found++;
  }
  out[used] = '\0';
  return true;
}

static void json_escape(const char *in, char *out, size_t cap)
{
  size_t used = 0;
  for (size_t i = 0; in[i] && used + 2 < cap; i++)
  {
    if ((in[i] == '"' || in[i] == '\\') && used + 3 < cap)
    {
      out[used++] = '\\';
    }
    out[used++] = in[i];
  }
  out[used] = '\0';
}

static void set_status(const char *text)
{
  std::snprintf(status_note, sizeof(status_note), "%s", text);
  status_dirty = true;
}

static bool parse_ws_url(const char *url)
{
  const char *host = nullptr;
  bool secure = false;
  if (std::strncmp(url, "wss://", 6) == 0)
  {
    host = url + 6;
    secure = true;
  }
  else if (std::strncmp(url, "https://", 8) == 0)
  {
    host = url + 8;
    secure = true;
  }
  else if (std::strncmp(url, "ws://", 5) == 0)
  {
    host = url + 5;
  }
  else if (std::strncmp(url, "http://", 7) == 0)
  {
    host = url + 7;
  }
  else
  {
    return false;
  }
  const char *slash = std::strchr(host, '/');
  const char *colon = std::strchr(host, ':');
  if (colon && slash && colon > slash)
  {
    colon = nullptr;
  }
  char host_only[64];
  if (colon)
  {
    const size_t n = static_cast<size_t>(colon - host);
    if (n == 0 || n >= sizeof(host_only))
    {
      return false;
    }
    std::memcpy(host_only, host, n);
    host_only[n] = '\0';
    ws_port = static_cast<uint16_t>(std::atoi(colon + 1));
  }
  else
  {
    const size_t n = slash ? static_cast<size_t>(slash - host) : std::strlen(host);
    if (n == 0 || n >= sizeof(host_only))
    {
      return false;
    }
    std::memcpy(host_only, host, n);
    host_only[n] = '\0';
    ws_port = secure ? 443 : 80;
  }
  if (ws_port == 0)
  {
    return false;
  }
  ws_secure = secure;
  std::snprintf(ws_host, sizeof(ws_host), "%s", host_only);
  if (slash && slash[1])
  {
    std::snprintf(ws_path, sizeof(ws_path), "%s", slash);
  }
  else
  {
    std::snprintf(ws_path, sizeof(ws_path), "/");
  }
  return ws_host[0] != '\0';
}

static void load_network()
{
  Preferences prefs;
  if (!prefs.begin("screen", true))
  {
    return;
  }
  const String ssid = prefs.getString("ssid", "");
  const String pass = prefs.getString("pass", "");
  const String url = prefs.getString("url", "");
  prefs.end();
  std::snprintf(saved_ssid, sizeof(saved_ssid), "%s", ssid.c_str());
  std::snprintf(saved_pass, sizeof(saved_pass), "%s", pass.c_str());
  std::snprintf(saved_url, sizeof(saved_url), "%s", url.c_str());
}

static void store_network()
{
  Preferences prefs;
  if (!prefs.begin("screen", false))
  {
    return;
  }
  prefs.putString("ssid", saved_ssid);
  prefs.putString("pass", saved_pass);
  prefs.putString("url", saved_url);
  prefs.end();
}

static void join_dashboard()
{
  client.stop();
  ws_open = false;
  sent_state = false;
  rx_len = 0;
  want_dashboard = true;
  dashboard_since = millis();
  WiFi.disconnect(false);
  WiFi.begin(saved_ssid, saved_pass);
  set_status("{\"stage\":\"joining\"}");
}

class ProvisionCallbacks : public BLECharacteristicCallbacks
{
  void onWrite(BLECharacteristic *characteristic) override
  {
    const String value = characteristic->getValue();
    if (value.length() == 0 || value.length() >= sizeof(pending))
    {
      return;
    }
    std::memcpy(pending, value.c_str(), value.length());
    pending[value.length()] = '\0';
    has_pending = true;
  }
};

class LinkServerCallbacks : public BLEServerCallbacks
{
  void onDisconnect(BLEServer *server) override
  {
    (void)server;
    BLEDevice::startAdvertising();
  }
};

static int adv_release = -1;
static char adv_id[9] = "";

static const char *link_id()
{
  const char *pairing = screen_pairing_id();
  if (pairing && std::strlen(pairing) == 8)
  {
    return pairing;
  }
  return screen_id();
}

static void refresh_device();

static void publish_advertising()
{
  const int release = (!screen_is_paired() && screen_unpair_pending()) ? 1 : 0;
  const char *id = link_id();
  if (release == adv_release && std::strcmp(adv_id, id) == 0)
  {
    return;
  }
  adv_release = release;
  std::snprintf(adv_id, sizeof(adv_id), "%s", id);
  char name[32];
  std::snprintf(name, sizeof(name), "Impulse-%s", id);
  BLEAdvertising *advertising = BLEDevice::getAdvertising();
  advertising->stop();
  BLEAdvertisementData advert;
  advert.setFlags(0x06);
  advert.setCompleteServices(BLEUUID(SERVICE_UUID));
  char mark[3];
  mark[0] = static_cast<char>(0xFF);
  mark[1] = static_cast<char>(0xFF);
  mark[2] = static_cast<char>(release);
  advert.setManufacturerData(String(mark, 3));
  BLEAdvertisementData scan;
  scan.setName(name);
  advertising->setScanResponse(true);
  advertising->setAdvertisementData(advert);
  advertising->setScanResponseData(scan);
  advertising->start();
  if (release)
  {
    set_status("{\"stage\":\"unpaired\"}");
  }
}

static void start_ble()
{
  char name[32];
  std::snprintf(name, sizeof(name), "Impulse-%s", screen_id());
  BLEDevice::init(name);
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new LinkServerCallbacks());
  BLEService *service = server->createService(SERVICE_UUID);
  BLECharacteristic *provision = service->createCharacteristic(PROVISION_UUID, BLECharacteristic::PROPERTY_WRITE);
  provision->setCallbacks(new ProvisionCallbacks());
  status_char = service->createCharacteristic(
      STATUS_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  status_char->setValue(status_note);
  service->start();
  publish_advertising();
}

static void base64_16(const uint8_t in[16], char out[25])
{
  static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  int value = 0;
  int bits = -6;
  int used = 0;
  for (int i = 0; i < 16; i++)
  {
    value = (value << 8) + in[i];
    bits += 8;
    while (bits >= 0)
    {
      out[used++] = table[(value >> bits) & 63];
      bits -= 6;
    }
  }
  if (bits > -6)
  {
    out[used++] = table[((value << 8) >> (bits + 8)) & 63];
  }
  while (used % 4)
  {
    out[used++] = '=';
  }
  out[used] = '\0';
}

static void ws_send_raw(uint8_t opcode, const uint8_t *data, size_t length)
{
  uint8_t header[4];
  size_t header_len = 0;
  header[header_len++] = 0x80 | opcode;
  if (length < 126)
  {
    header[header_len++] = static_cast<uint8_t>(0x80 | length);
  }
  else
  {
    header[header_len++] = 0x80 | 126;
    header[header_len++] = static_cast<uint8_t>((length >> 8) & 0xff);
    header[header_len++] = static_cast<uint8_t>(length & 0xff);
  }
  uint8_t mask[4];
  for (int i = 0; i < 4; i++)
  {
    mask[i] = static_cast<uint8_t>(random(256));
  }
  uint8_t body[256];
  if (length > sizeof(body))
  {
    return;
  }
  for (size_t i = 0; i < length; i++)
  {
    body[i] = data[i] ^ mask[i & 3];
  }
  client.write(header, header_len);
  client.write(mask, 4);
  if (length > 0)
  {
    client.write(body, length);
  }
}

static void ws_send_text(const char *text)
{
  if (!ws_open)
  {
    return;
  }
  ws_send_raw(0x1, reinterpret_cast<const uint8_t *>(text), std::strlen(text));
}

static void lan_ip(char *out, size_t cap)
{
  out[0] = '\0';
  if (WiFi.status() != WL_CONNECTED)
  {
    return;
  }
  const IPAddress local = WiFi.localIP();
  if (local[0] == 0 || (local[0] == 192 && local[1] == 168 && local[2] == 4))
  {
    return;
  }
  std::snprintf(out, cap, "%u.%u.%u.%u", local[0], local[1], local[2], local[3]);
}

static void send_state()
{
  char boat[170];
  char team[170];
  char ip[16];
  json_escape(screen_paired_boat(), boat, sizeof(boat));
  json_escape(screen_paired_team(), team, sizeof(team));
  lan_ip(ip, sizeof(ip));
  char message[512];
  std::snprintf(
      message,
      sizeof(message),
      "{\"type\":\"state\",\"screenId\":\"%s\",\"paired\":%s,\"release\":%s,\"seat\":%d,\"boat\":\"%s\",\"team\":\"%s\",\"ip\":\"%s\"}",
      link_id(),
      screen_is_paired() ? "true" : "false",
      screen_unpair_pending() ? "true" : "false",
      screen_paired_seat(),
      boat,
      team,
      ip);
  std::snprintf(sent_ip, sizeof(sent_ip), "%s", ip);
  ws_send_text(message);
  sent_state = true;
  sent_paired = screen_is_paired();
  sent_seat = screen_paired_seat();
  std::snprintf(sent_boat, sizeof(sent_boat), "%s", screen_paired_boat());
  std::snprintf(sent_team, sizeof(sent_team), "%s", screen_paired_team());
}

static void apply_clock(const char *message)
{
  const char *hour_key = std::strstr(message, "\"h\":");
  const char *minute_key = std::strstr(message, "\"m\":");
  if (!hour_key || !minute_key)
  {
    return;
  }
  const char *second_key = std::strstr(message, "\"s\":");
  const int second = second_key ? std::atoi(second_key + 4) : 0;
  const int hour = std::atoi(hour_key + 4);
  const int minute = std::atoi(minute_key + 4);
  const char *year_key = std::strstr(message, "\"y\":");
  const char *month_key = std::strstr(message, "\"mo\":");
  const char *day_key = std::strstr(message, "\"d\":");
  if (year_key && month_key && day_key)
  {
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();
    struct tm parts
    {
    };
    parts.tm_year = std::atoi(year_key + 4) - 1900;
    parts.tm_mon = std::atoi(month_key + 5) - 1;
    parts.tm_mday = std::atoi(day_key + 4);
    parts.tm_hour = hour;
    parts.tm_min = minute;
    parts.tm_sec = second;
    parts.tm_isdst = -1;
    const time_t stamp = mktime(&parts);
    if (stamp > 1700000000)
    {
      timeval tv
      {
      };
      tv.tv_sec = stamp;
      settimeofday(&tv, nullptr);
      esp_sntp_stop();
    }
  }
  screen_set_clock(hour, minute, second);
}

static void handle_message(const char *message)
{
  apply_clock(message);
  if (std::strstr(message, "\"type\":\"time\""))
  {
    return;
  }
  if (std::strstr(message, "\"type\":\"unpair\""))
  {
    screen_set_pair(false, 0, "");
    return;
  }
  if (!std::strstr(message, "\"type\":\"pair\""))
  {
    return;
  }
  int seat = 0;
  const char *seat_key = std::strstr(message, "\"seat\":");
  if (seat_key)
  {
    seat = std::atoi(seat_key + 7);
  }
  char boat[81];
  char team[81];
  json_string(message, "\"boat\":\"", boat, sizeof(boat));
  json_string(message, "\"team\":\"", team, sizeof(team));
  screen_set_pair(seat > 0, seat, boat, team);
}

static void consume_frames()
{
  size_t offset = 0;
  while (rx_len - offset >= 2)
  {
    const uint8_t second = rx[offset + 1];
    uint32_t length = second & 0x7f;
    size_t header = 2;
    if (length == 126)
    {
      if (rx_len - offset < 4)
      {
        break;
      }
      length = (static_cast<uint32_t>(rx[offset + 2]) << 8) | rx[offset + 3];
      header = 4;
    }
    else if (length == 127)
    {
      client.stop();
      ws_open = false;
      rx_len = 0;
      return;
    }
    const bool masked = (second & 0x80) != 0;
    if (masked)
    {
      header += 4;
    }
    if (length > 400)
    {
      client.stop();
      ws_open = false;
      rx_len = 0;
      return;
    }
    if (rx_len - offset < header + length)
    {
      break;
    }
    const uint8_t *mask = rx + offset + header - 4;
    const uint8_t *data = rx + offset + header;
    const uint8_t opcode = rx[offset] & 0x0f;
    if (opcode == 0x1 && length < 240)
    {
      char text[240];
      for (uint32_t i = 0; i < length; i++)
      {
        text[i] = static_cast<char>(data[i] ^ (masked ? mask[i & 3] : 0));
      }
      text[length] = '\0';
      handle_message(text);
    }
    else if (opcode == 0x8)
    {
      client.stop();
      ws_open = false;
      rx_len = 0;
      return;
    }
    else if (opcode == 0x9)
    {
      ws_send_raw(0xA, data, length);
    }
    offset += header + length;
  }
  if (offset > 0 && offset <= rx_len)
  {
    std::memmove(rx, rx + offset, rx_len - offset);
    rx_len -= offset;
  }
}

static void socket_poll()
{
  const uint32_t now = millis();
  if (!client.connected())
  {
    ws_open = false;
    sent_state = false;
    rx_len = 0;
    if (now - last_socket < 3000)
    {
      return;
    }
    last_socket = now;
    client.setTimeout(3);
    if (!client.connect(ws_host, ws_port))
    {
      return;
    }
    uint8_t key_raw[16];
    for (int i = 0; i < 16; i++)
    {
      key_raw[i] = static_cast<uint8_t>(random(256));
    }
    char key[25];
    base64_16(key_raw, key);
    char request[320];
    std::snprintf(
        request,
        sizeof(request),
        "GET %s HTTP/1.1\r\nHost: %s:%u\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
        ws_path,
        ws_host,
        ws_port,
        key);
    client.print(request);
    return;
  }

  while (client.available() && rx_len + 1 < sizeof(rx))
  {
    rx[rx_len++] = static_cast<uint8_t>(client.read());
  }
  rx[rx_len] = '\0';
  if (!ws_open)
  {
    char *end = std::strstr(reinterpret_cast<char *>(rx), "\r\n\r\n");
    if (!end)
    {
      return;
    }
    if (!std::strstr(reinterpret_cast<char *>(rx), "101"))
    {
      client.stop();
      rx_len = 0;
      return;
    }
    const size_t header_end = static_cast<size_t>(end - reinterpret_cast<char *>(rx)) + 4;
    std::memmove(rx, rx + header_end, rx_len - header_end);
    rx_len -= header_end;
    ws_open = true;
    sent_state = false;
    set_status("{\"stage\":\"socket\"}");
    send_state();
    last_ping = now;
  }
  consume_frames();
  if (resend_state)
  {
    resend_state = false;
    sent_state = false;
  }
  char ip[16];
  lan_ip(ip, sizeof(ip));
  if (!sent_state || sent_paired != screen_is_paired() || sent_seat != screen_paired_seat() ||
      std::strcmp(sent_boat, screen_paired_boat()) != 0 || std::strcmp(sent_team, screen_paired_team()) != 0 ||
      std::strcmp(sent_ip, ip) != 0)
  {
    send_state();
  }
  if (now - last_ping >= 5000)
  {
    last_ping = now;
    ws_send_text("{\"type\":\"ping\"}");
  }
}

static void apply_pending()
{
  if (!has_pending)
  {
    return;
  }
  char copy[256];
  std::memcpy(copy, pending, sizeof(copy));
  has_pending = false;
  if (std::strstr(copy, "\"seat\":"))
  {
    char id[16];
    if (json_string(copy, "\"screenId\":\"", id, sizeof(id)) && std::strcmp(id, screen_id()) != 0 && std::strcmp(id, link_id()) != 0)
    {
      set_status("{\"stage\":\"failed\"}");
      return;
    }
    int seat = 0;
    const char *seat_key = std::strstr(copy, "\"seat\":");
    if (seat_key)
    {
      seat = std::atoi(seat_key + 7);
    }
    char boat[81];
    char team[81];
    json_string(copy, "\"boat\":\"", boat, sizeof(boat));
    json_string(copy, "\"team\":\"", team, sizeof(team));
    apply_clock(copy);
    screen_set_pair(seat > 0, seat, boat, team);
    set_status("{\"stage\":\"paired\"}");
    return;
  }
  char ssid[33];
  char pass[65];
  char url[96];
  if (!json_string(copy, "\"ssid\":\"", ssid, sizeof(ssid)) || ssid[0] == '\0')
  {
    set_status("{\"stage\":\"failed\"}");
    return;
  }
  json_string(copy, "\"password\":\"", pass, sizeof(pass));
  if (!json_string(copy, "\"url\":\"", url, sizeof(url)) || !parse_ws_url(url))
  {
    set_status("{\"stage\":\"failed\"}");
    return;
  }
  std::snprintf(saved_ssid, sizeof(saved_ssid), "%s", ssid);
  std::snprintf(saved_pass, sizeof(saved_pass), "%s", pass);
  std::snprintf(saved_url, sizeof(saved_url), "%s", url);
  store_network();
  join_dashboard();
}

void screen_link_begin()
{
  load_network();
  start_ble();
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  if (saved_ssid[0] != '\0' && parse_ws_url(saved_url))
  {
    join_dashboard();
  }
}

void screen_link_resume()
{
  if (saved_ssid[0] == '\0' || !parse_ws_url(saved_url))
  {
    return;
  }
  join_dashboard();
}

void screen_link_pause()
{
  want_dashboard = false;
  client.stop();
  ws_open = false;
}

void screen_link_poll()
{
  apply_pending();
  refresh_device();
  publish_advertising();
  static uint32_t last_adv = 0;
  const uint32_t now = millis();
  if (now - last_adv >= 5000)
  {
    last_adv = now;
    BLEDevice::getAdvertising()->start();
  }
  if (status_dirty && status_char)
  {
    status_char->setValue(status_note);
    status_char->notify();
    status_dirty = false;
  }
  if (!want_dashboard)
  {
    return;
  }
  if (WiFi.status() == WL_CONNECTED)
  {
    socket_poll();
    return;
  }
  if (millis() - dashboard_since > 20000)
  {
    want_dashboard = false;
    client.stop();
    ws_open = false;
    WiFi.disconnect(false);
    set_status("{\"stage\":\"oarlock\"}");
  }
}

bool screen_link_using_dashboard()
{
  return want_dashboard;
}

bool screen_link_connected()
{
  if (!ws_open)
  {
    return false;
  }
  char ip[16];
  lan_ip(ip, sizeof(ip));
  return ip[0] != '\0';
}

void screen_link_nudge()
{
  resend_state = true;
}

void screen_link_device(char *out, size_t cap)
{
  if (!out || cap == 0)
  {
    return;
  }
  std::snprintf(out, cap, "%s", link_device);
}

static void refresh_device()
{
  static bool was_on = false;
  static uint32_t last = 0;
  const bool on = screen_link_connected();
  const uint32_t now = millis();
  if (on == was_on && now - last < 1000)
  {
    return;
  }
  was_on = on;
  last = now;
  if (!on)
  {
    link_device[0] = '\0';
    return;
  }
  const String ssid = WiFi.SSID();
  if (ssid.length() > 0)
  {
    std::snprintf(link_device, sizeof(link_device), "%s", ssid.c_str());
    return;
  }
  std::snprintf(link_device, sizeof(link_device), "%s", saved_ssid);
}

bool screen_link_target(char *host, size_t host_n, uint16_t *port)
{
  if (!host || host_n == 0 || !port || !want_dashboard || WiFi.status() != WL_CONNECTED || ws_host[0] == '\0' || ws_port == 0)
  {
    return false;
  }
  std::snprintf(host, host_n, "%s", ws_host);
  *port = ws_port;
  return true;
}

bool screen_link_receive_host(char *host, size_t host_n, uint16_t *port, bool *secure)
{
  if (!host || host_n == 0 || !port || !secure || WiFi.status() != WL_CONNECTED || ws_host[0] == '\0' || ws_port == 0)
  {
    return false;
  }
  std::snprintf(host, host_n, "%s", ws_host);
  *port = ws_port;
  *secure = ws_secure;
  return true;
}
