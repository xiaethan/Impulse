#include <Arduino.h>
#include <SD_MMC.h>
#include <WiFi.h>

#include <cstdio>
#include <cstring>
#include <ctime>

#include "session_log.h"

/* FNK0104 4.0 inch slot is SDMMC, not the display SPI.
   CLK 38, CMD 40, D0 39, D1 41, D2 48, D3 47. */
static const int SD_CLK = 38;
static const int SD_CMD = 40;
static const int SD_D0 = 39;
static const int SD_D1 = 41;
static const int SD_D2 = 48;
static const int SD_D3 = 47;
static const uint32_t IDLE_CLOSE_MS = 10000;

static bool ready = false;
static File session;
static bool session_open = false;
static bool session_first = true;
static char session_path[48] = "";
static char pending[4096];
static size_t pending_used = 0;
static uint32_t last_sample_ms = 0;
static uint32_t session_started_ms = 0;
static WiFiServer sessions_server(80);
static uint32_t serving_ip = 0;

static bool mount_card()
{
  SD_MMC.setPins(SD_CLK, SD_CMD, SD_D0, SD_D1, SD_D2, SD_D3);
  if (SD_MMC.begin("/sdcard", false))
  {
    return true;
  }
  SD_MMC.setPins(SD_CLK, SD_CMD, SD_D0);
  return SD_MMC.begin("/sdcard", true);
}

static void flush_pending()
{
  if (!session_open || pending_used == 0)
  {
    return;
  }
  session.write(reinterpret_cast<const uint8_t *>(pending), pending_used);
  pending_used = 0;
  session.flush();
}

static void close_session()
{
  if (!session_open)
  {
    return;
  }
  flush_pending();
  session.print("\n]\n");
  session.flush();
  session.close();
  session_open = false;
  Serial.print("session saved ");
  Serial.println(session_path);
}

static void open_session()
{
  close_session();
  const time_t now = time(nullptr);
  struct tm parts;
  char stamp[32];
  if (now > 1700000000 && localtime_r(&now, &parts) != nullptr)
  {
    std::snprintf(
        stamp,
        sizeof(stamp),
        "%04d%02d%02d-%02d%02d%02d",
        parts.tm_year + 1900,
        parts.tm_mon + 1,
        parts.tm_mday,
        parts.tm_hour,
        parts.tm_min,
        parts.tm_sec);
  }
  else
  {
    std::snprintf(stamp, sizeof(stamp), "%lu", static_cast<unsigned long>(millis()));
  }
  std::snprintf(session_path, sizeof(session_path), "/session-%s.json", stamp);
  if (SD_MMC.exists(session_path))
  {
    std::snprintf(
        session_path,
        sizeof(session_path),
        "/session-%s-%lu.json",
        stamp,
        static_cast<unsigned long>(millis()));
  }
  session = SD_MMC.open(session_path, FILE_WRITE);
  if (!session)
  {
    Serial.println("session open failed");
    session_path[0] = '\0';
    return;
  }
  session.print("[\n");
  session.flush();
  session_open = true;
  session_first = true;
  pending_used = 0;
  Serial.print("session ");
  Serial.println(session_path);
}

static bool safe_name(const char *name)
{
  const size_t length = std::strlen(name);
  if (length < 13 || length > 40 || std::strncmp(name, "session-", 8) != 0)
  {
    return false;
  }
  if (std::strcmp(name + length - 5, ".json") != 0)
  {
    return false;
  }
  for (size_t i = 0; i < length; i++)
  {
    const char c = name[i];
    const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.';
    if (!ok)
    {
      return false;
    }
  }
  return true;
}

static const char *file_base(const char *name)
{
  const char *slash = std::strrchr(name, '/');
  return slash ? slash + 1 : name;
}

static void send_status(WiFiClient &client, int code, const char *text)
{
  client.printf("HTTP/1.1 %d %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", code, text);
}

static void send_list(WiFiClient &client)
{
  char body[1600];
  size_t used = 0;
  used += static_cast<size_t>(std::snprintf(body + used, sizeof(body) - used, "{\"files\":["));
  bool first = true;
  File root = SD_MMC.open("/");
  if (root)
  {
    for (File entry = root.openNextFile(); entry; entry = root.openNextFile())
    {
      const char *base = file_base(entry.name());
      const bool current = session_open && std::strcmp(base, session_path + 1) == 0;
      if (!entry.isDirectory() && safe_name(base) && !current && used + std::strlen(base) + 4 < sizeof(body))
      {
        used += static_cast<size_t>(std::snprintf(body + used, sizeof(body) - used, "%s\"%s\"", first ? "" : ",", base));
        first = false;
      }
      entry.close();
    }
    root.close();
  }
  used += static_cast<size_t>(std::snprintf(body + used, sizeof(body) - used, "]}"));
  client.printf(
      "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
      static_cast<unsigned>(used));
  client.write(reinterpret_cast<const uint8_t *>(body), used);
}

static void send_file(WiFiClient &client, const char *name)
{
  char path[48];
  std::snprintf(path, sizeof(path), "/%s", name);
  if (session_open && std::strcmp(path, session_path) == 0)
  {
    send_status(client, 409, "Busy");
    return;
  }
  File file = SD_MMC.open(path, FILE_READ);
  if (!file || file.isDirectory())
  {
    if (file)
    {
      file.close();
    }
    send_status(client, 404, "Not Found");
    return;
  }
  client.printf(
      "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
      static_cast<unsigned>(file.size()));
  uint8_t chunk[512];
  while (file.available())
  {
    const int count = file.read(chunk, sizeof(chunk));
    if (count <= 0)
    {
      break;
    }
    client.write(chunk, static_cast<size_t>(count));
    yield();
  }
  file.close();
}

static int read_line(WiFiClient &client, char *out, size_t cap)
{
  size_t used = 0;
  const uint32_t start = millis();
  while (millis() - start < 400)
  {
    if (!client.available())
    {
      delay(1);
      continue;
    }
    const char c = static_cast<char>(client.read());
    if (c == '\n')
    {
      break;
    }
    if (c != '\r' && used + 1 < cap)
    {
      out[used++] = c;
    }
  }
  out[used] = '\0';
  return static_cast<int>(used);
}

static void handle_client(WiFiClient &client)
{
  char line[160];
  if (read_line(client, line, sizeof(line)) <= 0)
  {
    client.stop();
    return;
  }
  const uint32_t start = millis();
  while (millis() - start < 400)
  {
    if (!client.available())
    {
      delay(1);
      continue;
    }
    char header[80];
    if (read_line(client, header, sizeof(header)) == 0)
    {
      break;
    }
  }
  char method[8] = "";
  char path[80] = "";
  std::sscanf(line, "%7s %79s", method, path);
  if (std::strcmp(path, "/sessions") == 0 && std::strcmp(method, "GET") == 0)
  {
    send_list(client);
  }
  else if (std::strncmp(path, "/sessions/", 10) == 0)
  {
    char name[48];
    std::snprintf(name, sizeof(name), "%s", path + 10);
    char *done = std::strstr(name, "/done");
    if (done && done[5] == '\0' && std::strcmp(method, "POST") == 0)
    {
      *done = '\0';
      char file_path[56];
      std::snprintf(file_path, sizeof(file_path), "/%s", name);
      if (!safe_name(name) || (session_open && std::strcmp(file_path, session_path) == 0))
      {
        send_status(client, 400, "Bad Request");
      }
      else
      {
        SD_MMC.remove(file_path);
        send_status(client, 200, "OK");
      }
    }
    else if (std::strcmp(method, "GET") == 0 && safe_name(name))
    {
      send_file(client, name);
    }
    else
    {
      send_status(client, 404, "Not Found");
    }
  }
  else
  {
    send_status(client, 404, "Not Found");
  }
  client.stop();
}

static void serve_when_reachable()
{
  if (!ready || WiFi.status() != WL_CONNECTED)
  {
    return;
  }
  const IPAddress local = WiFi.localIP();
  if (local[0] == 0 || (local[0] == 192 && local[1] == 168 && local[2] == 4))
  {
    return;
  }
  const uint32_t key = (static_cast<uint32_t>(local[0]) << 24) | (static_cast<uint32_t>(local[1]) << 16) |
                       (static_cast<uint32_t>(local[2]) << 8) | static_cast<uint32_t>(local[3]);
  if (key != serving_ip)
  {
    sessions_server.begin();
    serving_ip = key;
    Serial.printf("sessions at http://%u.%u.%u.%u/sessions\n", local[0], local[1], local[2], local[3]);
  }
  WiFiClient client = sessions_server.accept();
  if (client)
  {
    client.setTimeout(2000);
    handle_client(client);
  }
}

void session_log_begin()
{
  ready = mount_card();
  Serial.println(ready ? "sd ready" : "sd missing");
}

void session_log_sample(uint32_t t_ms, int32_t raw, float angle, float ax, float ay, float az, float gx, float gy, float gz, int power_w)
{
  if (!ready)
  {
    return;
  }
  if (!session_open)
  {
    open_session();
    session_started_ms = t_ms;
  }
  if (!session_open)
  {
    return;
  }
  char line[220];
  const uint32_t elapsed = t_ms - session_started_ms;
  const int length = std::snprintf(
      line,
      sizeof(line),
      "%s{\"t\":%lu,\"raw\":%ld,\"angle\":%.2f,\"ax\":%.3f,\"ay\":%.3f,\"az\":%.3f,\"gx\":%.2f,\"gy\":%.2f,\"gz\":%.2f,\"w\":%d}",
      session_first ? "" : ",\n",
      static_cast<unsigned long>(elapsed),
      static_cast<long>(raw),
      angle,
      ax,
      ay,
      az,
      gx,
      gy,
      gz,
      power_w);
  session_first = false;
  last_sample_ms = millis();
  if (length <= 0 || length >= static_cast<int>(sizeof(line)))
  {
    return;
  }
  if (pending_used + static_cast<size_t>(length) >= sizeof(pending))
  {
    flush_pending();
  }
  std::memcpy(pending + pending_used, line, static_cast<size_t>(length));
  pending_used += static_cast<size_t>(length);
  if (pending_used >= sizeof(pending) / 2)
  {
    flush_pending();
  }
}

void session_log_stop()
{
  close_session();
}

void session_log_poll()
{
  if (session_open && last_sample_ms != 0 && millis() - last_sample_ms >= IDLE_CLOSE_MS)
  {
    close_session();
  }
  serve_when_reachable();
}
