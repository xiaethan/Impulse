#include <Arduino.h>
#include <SD_MMC.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <sys/time.h>

#include <cstdio>
#include <cstring>
#include <ctime>

#include "screen_link.h"
#include "screen_ui.h"
#include "session_log.h"
#include "session_meta.h"

/* FNK0104 4.0 inch slot is SDMMC, not the display SPI.
   CLK 38, CMD 40, D0 39, D1 41, D2 48, D3 47. */
static const int SD_CLK = 38;
static const int SD_CMD = 40;
static const int SD_D0 = 39;
static const int SD_D1 = 41;
static const int SD_D2 = 48;
static const int SD_D3 = 47;

enum MsgKind : uint8_t
{
  MSG_SAMPLE = 0,
  MSG_START = 1,
  MSG_PAUSE = 2,
  MSG_RESUME = 3,
  MSG_STOP = 4
};

struct LogMsg
{
  uint8_t kind;
  uint32_t t_ms;
  int32_t raw;
  int16_t power_w;
  float angle;
  float ax;
  float ay;
  float az;
  float gx;
  float gy;
  float gz;
  uint8_t present;
  char id[9];
};

static bool card_ready = false;
static File session;
static bool session_open = false;
static bool session_paused = false;
static char session_path[64] = "";
static uint32_t session_started_ms = 0;
static SessionFacts session_facts;
static char pending[4096];
static size_t pending_used = 0;
static QueueHandle_t log_queue = nullptr;
static QueueHandle_t cmd_queue = nullptr;
static SemaphoreHandle_t sd_lock = nullptr;
static SemaphoreHandle_t row_lock = nullptr;
static WiFiServer sessions_server(80);
static uint32_t serving_ip = 0;
static volatile bool catalog_dirty = true;

enum CmdKind : uint8_t
{
  CMD_ONE = 1,
  CMD_ALL = 2,
  CMD_DROP = 3
};

struct LogCmd
{
  uint8_t kind;
  char name[56];
};

static char ready_names[SESSION_LIST_MAX][56];
static int ready_count = 0;
static char scratch_names[SESSION_LIST_MAX][56];
static char http_ready[SESSION_LIST_MAX][56];
static SessionEntry staging[SESSION_LIST_MAX];
static SessionEntry published[SESSION_LIST_MAX];
static int published_count = 0;
static char dropped_names[SESSION_LIST_MAX][56];
static int dropped_count = 0;
static SessionStore published_store = {};
static volatile uint32_t published_gen = 0;

/* 0 idle, 1 recording, 2 paused. The main loop reads this and never touches the card. */
static volatile uint8_t rec_phase = 0;
static volatile uint32_t loop_max_us = 0;
static volatile uint32_t paint_max_us = 0;
static volatile uint32_t sd_max_us = 0;
static volatile uint32_t dropped_samples = 0;

static bool safe_name(const char *name);
static bool is_session_file(const char *name);
static void remove_saved(const char *path);
static const char *file_base(const char *name);
static void rebuild_catalog();
static void mark_saved(const char *only);
static void drop_saved(const char *name);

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

static void lock_sd()
{
  if (sd_lock)
  {
    xSemaphoreTake(sd_lock, portMAX_DELAY);
  }
}

static void unlock_sd()
{
  if (sd_lock)
  {
    xSemaphoreGive(sd_lock);
  }
}

static void flush_pending()
{
  if (!session_open || pending_used == 0)
  {
    return;
  }
  const uint32_t started = micros();
  session.write(reinterpret_cast<const uint8_t *>(pending), pending_used);
  pending_used = 0;
  session.flush();
  const uint32_t elapsed = micros() - started;
  if (elapsed > sd_max_us)
  {
    sd_max_us = elapsed;
  }
}

static void meta_path_for(const char *ndjson_path, char *out, size_t cap)
{
  out[0] = '\0';
  const size_t length = std::strlen(ndjson_path);
  if (length < 8 || length + 1 > cap || std::strcmp(ndjson_path + length - 7, ".ndjson") != 0)
  {
    return;
  }
  std::memcpy(out, ndjson_path, length - 7);
  std::memcpy(out + length - 7, ".json", 6);
}

static void write_meta()
{
  char path[72];
  meta_path_for(session_path, path, sizeof(path));
  if (path[0] == '\0')
  {
    return;
  }
  char body[768];
  const char *ndjson_name = session_path[0] == '/' ? session_path + 1 : session_path;
  const int wrote = session_facts_json(
      body,
      sizeof(body),
      &session_facts,
      millis(),
      time(nullptr),
      screen_paired_team(),
      screen_paired_boat(),
      screen_paired_seat(),
      screen_is_paired() ? 1 : 0,
      screen_pairing_id(),
      screen_id(),
      ndjson_name);
  if (wrote <= 0 || wrote >= static_cast<int>(sizeof(body)))
  {
    return;
  }
  File meta = SD_MMC.open(path, FILE_WRITE);
  if (!meta)
  {
    Serial.println("session meta failed");
    return;
  }
  meta.write(reinterpret_cast<const uint8_t *>(body), static_cast<size_t>(wrote));
  meta.close();
  Serial.print("session meta ");
  Serial.println(path);
}

static void close_session()
{
  if (!session_open)
  {
    return;
  }
  if (session_paused)
  {
    session_facts_resume(&session_facts, millis());
    session_paused = false;
  }
  flush_pending();
  write_meta();
  session.close();
  session_open = false;
  session_paused = false;
  catalog_dirty = true;
  Serial.print("session saved ");
  Serial.println(session_path);
}

static void open_session(const char *id)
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
        static_cast<int>(parts.tm_year + 1900),
        static_cast<int>(parts.tm_mon + 1),
        static_cast<int>(parts.tm_mday),
        static_cast<int>(parts.tm_hour),
        static_cast<int>(parts.tm_min),
        static_cast<int>(parts.tm_sec));
  }
  else
  {
    std::snprintf(stamp, sizeof(stamp), "%lu", static_cast<unsigned long>(millis()));
  }
  char safe_id[9] = "XXXXXXXX";
  if (id && std::strlen(id) == 8)
  {
    std::memcpy(safe_id, id, 8);
    safe_id[8] = '\0';
  }
  std::snprintf(session_path, sizeof(session_path), "/%s_%s.ndjson", stamp, safe_id);
  if (SD_MMC.exists(session_path))
  {
    std::snprintf(
        session_path,
        sizeof(session_path),
        "/%s_%s-%lu.ndjson",
        stamp,
        safe_id,
        static_cast<unsigned long>(millis()));
  }
  session = SD_MMC.open(session_path, FILE_WRITE);
  if (!session)
  {
    Serial.println("session open failed");
    session_path[0] = '\0';
    session_open = false;
    return;
  }
  session_open = true;
  session_paused = false;
  pending_used = 0;
  session_started_ms = millis();
  session_facts_clear(&session_facts, session_started_ms, time(nullptr));
  struct timeval clock
  {
  };
  if (gettimeofday(&clock, nullptr) == 0)
  {
    session_facts.started_us = static_cast<int64_t>(clock.tv_sec) * 1000000LL + static_cast<int64_t>(clock.tv_usec);
  }
  char digits[24];
  char header[48];
  format_i64(digits, sizeof(digits), session_facts.started_us);
  const int header_len = std::snprintf(header, sizeof(header), "{\"start_us\":%s}\n", digits);
  if (header_len > 0 && header_len < static_cast<int>(sizeof(header)))
  {
    session.write(reinterpret_cast<const uint8_t *>(header), static_cast<size_t>(header_len));
    session.flush();
  }
  Serial.print("session ");
  Serial.println(session_path);
}

static void append_sample(const LogMsg &msg)
{
  if (!session_open || session_paused)
  {
    return;
  }
  char line[320];
  const uint32_t elapsed = msg.t_ms >= session_started_ms ? msg.t_ms - session_started_ms : 0;
  int length = 0;
  if (msg.present & SESSION_HAS_RAW)
  {
    length = std::snprintf(line, sizeof(line), "{\"t\":%lu,\"raw\":%ld", static_cast<unsigned long>(elapsed), static_cast<long>(msg.raw));
  }
  else
  {
    length = std::snprintf(line, sizeof(line), "{\"t\":%lu,\"raw\":null", static_cast<unsigned long>(elapsed));
  }
  const float values[] = {msg.angle, msg.ax, msg.ay, msg.az, msg.gx, msg.gy, msg.gz};
  const char *keys[] = {"angle", "ax", "ay", "az", "gx", "gy", "gz"};
  const int decimals[] = {2, 3, 3, 3, 2, 2, 2};
  const uint8_t bits[] = {SESSION_HAS_ANGLE, SESSION_HAS_AX, SESSION_HAS_AY, SESSION_HAS_AZ, SESSION_HAS_GX, SESSION_HAS_GY, SESSION_HAS_GZ};
  for (int i = 0; i < 7 && length > 0 && length < static_cast<int>(sizeof(line)); i++)
  {
    int wrote = 0;
    if (msg.present & bits[i])
    {
      wrote = decimals[i] == 3
                  ? std::snprintf(line + length, sizeof(line) - static_cast<size_t>(length), ",\"%s\":%.3f", keys[i], static_cast<double>(values[i]))
                  : std::snprintf(line + length, sizeof(line) - static_cast<size_t>(length), ",\"%s\":%.2f", keys[i], static_cast<double>(values[i]));
    }
    else
    {
      wrote = std::snprintf(line + length, sizeof(line) - static_cast<size_t>(length), ",\"%s\":null", keys[i]);
    }
    if (wrote < 0)
    {
      length = -1;
      break;
    }
    length += wrote;
  }
  if (length > 0 && length < static_cast<int>(sizeof(line)))
  {
    const int wrote = std::snprintf(line + length, sizeof(line) - static_cast<size_t>(length), ",\"w\":%d}\n", static_cast<int>(msg.power_w));
    length = wrote < 0 ? -1 : length + wrote;
  }
  if (length <= 0 || length >= static_cast<int>(sizeof(line)))
  {
    return;
  }
  if (pending_used + static_cast<size_t>(length) >= sizeof(pending))
  {
    lock_sd();
    flush_pending();
    unlock_sd();
  }
  std::memcpy(pending + pending_used, line, static_cast<size_t>(length));
  pending_used += static_cast<size_t>(length);
  session_facts_sample(&session_facts, (msg.present & SESSION_HAS_ANGLE) != 0, msg.angle, msg.power_w);
  if (pending_used >= sizeof(pending) / 2)
  {
    lock_sd();
    flush_pending();
    unlock_sd();
  }
}

static void handle_msg(const LogMsg &msg)
{
  if (msg.kind == MSG_START)
  {
    lock_sd();
    open_session(msg.id);
    unlock_sd();
    return;
  }
  if (msg.kind == MSG_PAUSE)
  {
    lock_sd();
    flush_pending();
    unlock_sd();
    session_paused = true;
    session_facts_pause(&session_facts, millis());
    return;
  }
  if (msg.kind == MSG_RESUME)
  {
    session_facts_resume(&session_facts, millis());
    session_paused = false;
    return;
  }
  if (msg.kind == MSG_STOP)
  {
    lock_sd();
    close_session();
    unlock_sd();
    return;
  }
  append_sample(msg);
}

static void logger_task(void *)
{
  uint32_t last_flush = millis();
  uint32_t last_diag = millis();
  uint32_t last_scan = 0;
  for (;;)
  {
    LogCmd cmd;
    while (cmd_queue && xQueueReceive(cmd_queue, &cmd, 0) == pdTRUE)
    {
      if (cmd.kind == CMD_ALL)
      {
        mark_saved(nullptr);
      }
      else if (cmd.kind == CMD_ONE)
      {
        mark_saved(cmd.name);
      }
      else if (cmd.kind == CMD_DROP)
      {
        drop_saved(cmd.name);
      }
    }
    if (catalog_dirty || millis() - last_scan >= 1000)
    {
      catalog_dirty = false;
      rebuild_catalog();
      last_scan = millis();
    }
    LogMsg msg;
    if (xQueueReceive(log_queue, &msg, pdMS_TO_TICKS(40)) == pdTRUE)
    {
      handle_msg(msg);
    }
    if (session_open && pending_used > 0 && millis() - last_flush >= 300)
    {
      lock_sd();
      flush_pending();
      unlock_sd();
      last_flush = millis();
    }
    if (millis() - last_diag >= 2000)
    {
      const uint32_t waiting = log_queue ? static_cast<uint32_t>(uxQueueMessagesWaiting(log_queue)) : 0;
      const char *phase = "idle";
      if (rec_phase == 1)
      {
        phase = "run";
      }
      else if (rec_phase == 2)
      {
        phase = "pause";
      }
      Serial.printf(
          "diag heap %u min %u loop %luus paint %luus sd %luus q %lu drop %lu rec %s\n",
          static_cast<unsigned>(ESP.getFreeHeap()),
          static_cast<unsigned>(ESP.getMinFreeHeap()),
          static_cast<unsigned long>(loop_max_us),
          static_cast<unsigned long>(paint_max_us),
          static_cast<unsigned long>(sd_max_us),
          static_cast<unsigned long>(waiting),
          static_cast<unsigned long>(dropped_samples),
          phase);
      loop_max_us = 0;
      paint_max_us = 0;
      sd_max_us = 0;
      last_diag = millis();
    }
  }
}

static bool safe_name(const char *name)
{
  const size_t length = std::strlen(name);
  if (length < 12 || length > 48)
  {
    return false;
  }
  const bool ndjson = length > 7 && std::strcmp(name + length - 7, ".ndjson") == 0;
  const bool meta = !ndjson && length > 5 && std::strcmp(name + length - 5, ".json") == 0;
  const bool legacy = meta && std::strncmp(name, "session-", 8) == 0;
  if (!ndjson && !meta)
  {
    return false;
  }
  bool underscore = false;
  for (size_t i = 0; i < length; i++)
  {
    const char c = name[i];
    if (c == '_')
    {
      underscore = true;
    }
    const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.';
    if (!ok)
    {
      return false;
    }
  }
  return legacy || underscore;
}

static bool is_session_file(const char *name)
{
  if (!safe_name(name))
  {
    return false;
  }
  const size_t length = std::strlen(name);
  if (length > 7 && std::strcmp(name + length - 7, ".ndjson") == 0)
  {
    return true;
  }
  return length > 12 && std::strncmp(name, "session-", 8) == 0 && std::strcmp(name + length - 5, ".json") == 0;
}

static void remove_saved(const char *path)
{
  SD_MMC.remove(path);
  char sibling[72];
  const size_t length = std::strlen(path);
  if (length > 7 && std::strcmp(path + length - 7, ".ndjson") == 0 && length + 1 < sizeof(sibling))
  {
    std::memcpy(sibling, path, length - 7);
    std::memcpy(sibling + length - 7, ".json", 6);
    SD_MMC.remove(sibling);
  }
  else if (length > 5 && std::strcmp(path + length - 5, ".json") == 0 && length + 3 < sizeof(sibling))
  {
    std::memcpy(sibling, path, length - 5);
    std::memcpy(sibling + length - 5, ".ndjson", 8);
    SD_MMC.remove(sibling);
  }
}

static const char *file_base(const char *name)
{
  const char *slash = std::strrchr(name, '/');
  return slash ? slash + 1 : name;
}

static bool wall_stamp(const char *base)
{
  if (std::strlen(base) < 15 || base[8] != '-')
  {
    return false;
  }
  for (int i = 0; i < 15; i++)
  {
    if (i == 8)
    {
      continue;
    }
    if (base[i] < '0' || base[i] > '9')
    {
      return false;
    }
  }
  return true;
}

static void when_from_name(const char *base, char *out, size_t cap)
{
  if (wall_stamp(base))
  {
    std::snprintf(out, cap, "%.4s-%.2s-%.2s %.2s:%.2s:%.2s", base, base + 4, base + 6, base + 9, base + 11, base + 13);
    return;
  }
  std::snprintf(out, cap, "%s", base);
  char *dot = std::strrchr(out, '.');
  if (dot != nullptr)
  {
    *dot = '\0';
  }
}

static bool name_in(const char names[][56], int count, const char *name)
{
  for (int i = 0; i < count; i++)
  {
    if (std::strcmp(names[i], name) == 0)
    {
      return true;
    }
  }
  return false;
}

static int name_index(const char names[][56], int count, const char *name)
{
  for (int i = 0; i < count; i++)
  {
    if (std::strcmp(names[i], name) == 0)
    {
      return i;
    }
  }
  return -1;
}

static bool dropped_has(const char *name)
{
  return name_index(dropped_names, dropped_count, name) >= 0;
}

static void dropped_add(const char *name)
{
  if (name == nullptr || name[0] == '\0' || dropped_has(name) || dropped_count >= SESSION_LIST_MAX)
  {
    return;
  }
  std::snprintf(dropped_names[dropped_count], sizeof(dropped_names[0]), "%s", name);
  dropped_count++;
}

static void dropped_remove_at(int index)
{
  for (int j = index; j + 1 < dropped_count; j++)
  {
    std::memmove(dropped_names[j], dropped_names[j + 1], sizeof(dropped_names[j]));
  }
  dropped_count--;
}

static void publish_remove_locked(const char *name)
{
  for (int i = 0; i < published_count; i++)
  {
    if (std::strcmp(published[i].name, name) != 0)
    {
      continue;
    }
    if (published_store.used_bytes >= published[i].bytes)
    {
      published_store.used_bytes -= published[i].bytes;
    }
    else
    {
      published_store.used_bytes = 0;
    }
    for (int j = i; j + 1 < published_count; j++)
    {
      published[j] = published[j + 1];
    }
    published_count--;
    published_store.count = published_count;
    published_gen = published_gen + 1;
    return;
  }
}

static void insert_newest(int *count, const SessionEntry *item)
{
  int place = *count;
  for (int i = 0; i < *count; i++)
  {
    if (std::strcmp(item->name, staging[i].name) > 0)
    {
      place = i;
      break;
    }
  }
  if (place >= SESSION_LIST_MAX)
  {
    return;
  }
  const int last = *count < SESSION_LIST_MAX ? *count : SESSION_LIST_MAX - 1;
  for (int i = last; i > place; i--)
  {
    staging[i] = staging[i - 1];
  }
  staging[place] = *item;
  if (*count < SESSION_LIST_MAX)
  {
    *count += 1;
  }
}

static bool recording_file(const char *base)
{
  return session_open && session_path[0] == '/' && std::strcmp(base, session_path + 1) == 0;
}

static void write_ready_file(const char names[][56], int count)
{
  SD_MMC.remove("/ready.txt");
  if (count <= 0)
  {
    return;
  }
  File file = SD_MMC.open("/ready.txt", FILE_WRITE);
  if (!file)
  {
    return;
  }
  for (int i = 0; i < count; i++)
  {
    file.print(names[i]);
    file.print('\n');
  }
  file.close();
}

static void load_ready_file()
{
  ready_count = 0;
  File file = SD_MMC.open("/ready.txt", FILE_READ);
  if (!file)
  {
    return;
  }
  char line[56];
  size_t used = 0;
  while (file.available() && ready_count < SESSION_LIST_MAX)
  {
    const char c = static_cast<char>(file.read());
    if (c == '\n' || c == '\r')
    {
      line[used] = '\0';
      if (used > 0 && is_session_file(line))
      {
        std::snprintf(ready_names[ready_count], sizeof(ready_names[ready_count]), "%s", line);
        ready_count++;
      }
      used = 0;
      continue;
    }
    if (used + 1 < sizeof(line))
    {
      line[used++] = c;
    }
  }
  line[used] = '\0';
  if (used > 0 && ready_count < SESSION_LIST_MAX && is_session_file(line))
  {
    std::snprintf(ready_names[ready_count], sizeof(ready_names[ready_count]), "%s", line);
    ready_count++;
  }
  file.close();
}

static void ready_add(const char *name)
{
  if (!is_session_file(name) || ready_count >= SESSION_LIST_MAX || name_in(ready_names, ready_count, name))
  {
    return;
  }
  std::snprintf(ready_names[ready_count], sizeof(ready_names[ready_count]), "%s", name);
  ready_count++;
}

static void ready_remove_name(const char *name)
{
  for (int i = 0; i < ready_count; i++)
  {
    if (std::strcmp(ready_names[i], name) != 0)
    {
      continue;
    }
    for (int j = i; j + 1 < ready_count; j++)
    {
      std::memmove(ready_names[j], ready_names[j + 1], sizeof(ready_names[j]));
    }
    ready_count--;
    return;
  }
}

static int collect_names(char names[][56], int cap)
{
  int count = 0;
  File root = SD_MMC.open("/");
  if (!root)
  {
    return 0;
  }
  for (File entry = root.openNextFile(); entry && count < cap; entry = root.openNextFile())
  {
    const char *base = file_base(entry.name());
    if (!entry.isDirectory() && is_session_file(base) && !recording_file(base))
    {
      std::snprintf(names[count], 56, "%s", base);
      count++;
    }
    entry.close();
  }
  root.close();
  return count;
}

static void remember_ready_file()
{
  int count = ready_count;
  if (row_lock != nullptr)
  {
    xSemaphoreTake(row_lock, portMAX_DELAY);
    count = ready_count;
    for (int i = 0; i < count; i++)
    {
      std::snprintf(scratch_names[i], sizeof(scratch_names[i]), "%s", ready_names[i]);
    }
    xSemaphoreGive(row_lock);
  }
  lock_sd();
  write_ready_file(scratch_names, count);
  unlock_sd();
}

static void mark_saved(const char *only)
{
  if (!card_ready)
  {
    return;
  }
  int found = 0;
  lock_sd();
  if (only != nullptr && only[0] != '\0')
  {
    char path[72];
    std::snprintf(path, sizeof(path), "/%s", only);
    if (is_session_file(only) && !recording_file(only) && SD_MMC.exists(path))
    {
      std::snprintf(scratch_names[0], sizeof(scratch_names[0]), "%s", only);
      found = 1;
    }
  }
  else
  {
    found = collect_names(scratch_names, SESSION_LIST_MAX);
  }
  unlock_sd();
  if (found == 0)
  {
    return;
  }
  if (row_lock != nullptr)
  {
    xSemaphoreTake(row_lock, portMAX_DELAY);
  }
  for (int i = 0; i < found; i++)
  {
    ready_add(scratch_names[i]);
  }
  if (row_lock != nullptr)
  {
    xSemaphoreGive(row_lock);
  }
  remember_ready_file();
  catalog_dirty = true;
  screen_link_nudge();
}

static void drop_saved(const char *name)
{
  if (!card_ready || name == nullptr || !is_session_file(name) || recording_file(name))
  {
    return;
  }
  char path[72];
  std::snprintf(path, sizeof(path), "/%s", name);
  lock_sd();
  remove_saved(path);
  unlock_sd();
  if (row_lock != nullptr)
  {
    xSemaphoreTake(row_lock, portMAX_DELAY);
  }
  ready_remove_name(name);
  if (row_lock != nullptr)
  {
    xSemaphoreGive(row_lock);
  }
  remember_ready_file();
  catalog_dirty = true;
}

static bool same_catalog(int count, uint64_t card, uint64_t used)
{
  if (count != published_count || card != published_store.card_bytes || used != published_store.used_bytes)
  {
    return false;
  }
  for (int i = 0; i < count; i++)
  {
    if (std::strcmp(published[i].name, staging[i].name) != 0 || published[i].bytes != staging[i].bytes || published[i].ready != staging[i].ready)
    {
      return false;
    }
  }
  return true;
}

static void rebuild_catalog()
{
  if (!card_ready)
  {
    return;
  }
  int ready_n = 0;
  int dropped_n = 0;
  static char dropped_scan[SESSION_LIST_MAX][56];
  static uint8_t dropped_seen[SESSION_LIST_MAX];
  if (row_lock != nullptr)
  {
    xSemaphoreTake(row_lock, portMAX_DELAY);
    ready_n = ready_count;
    for (int i = 0; i < ready_n; i++)
    {
      std::snprintf(scratch_names[i], sizeof(scratch_names[i]), "%s", ready_names[i]);
    }
    dropped_n = dropped_count;
    for (int i = 0; i < dropped_n; i++)
    {
      std::snprintf(dropped_scan[i], sizeof(dropped_scan[i]), "%s", dropped_names[i]);
      dropped_seen[i] = 0;
    }
    xSemaphoreGive(row_lock);
  }
  int count = 0;
  uint64_t used = 0;
  lock_sd();
  File root = SD_MMC.open("/");
  if (root)
  {
    for (File entry = root.openNextFile(); entry; entry = root.openNextFile())
    {
      const char *base = file_base(entry.name());
      const int dropped_i = name_index(dropped_scan, dropped_n, base);
      if (dropped_i >= 0)
      {
        dropped_seen[dropped_i] = 1;
      }
      else if (!entry.isDirectory() && is_session_file(base) && !recording_file(base))
      {
        SessionEntry item = {};
        std::snprintf(item.name, sizeof(item.name), "%s", base);
        when_from_name(base, item.when, sizeof(item.when));
        item.bytes = static_cast<uint32_t>(entry.size());
        item.ready = name_in(scratch_names, ready_n, base) ? 1 : 0;
        used += item.bytes;
        insert_newest(&count, &item);
      }
      entry.close();
    }
    root.close();
  }
  uint64_t card = SD_MMC.cardSize();
  if (card == 0)
  {
    card = SD_MMC.totalBytes();
  }
  unlock_sd();

  int kept = 0;
  for (int i = 0; i < ready_n; i++)
  {
    bool found = false;
    for (int j = 0; j < count; j++)
    {
      if (std::strcmp(staging[j].name, scratch_names[i]) == 0)
      {
        found = true;
        break;
      }
    }
    if (found)
    {
      if (kept != i)
      {
        std::memmove(scratch_names[kept], scratch_names[i], sizeof(scratch_names[kept]));
      }
      kept++;
    }
  }
  if (kept != ready_n)
  {
    if (row_lock != nullptr)
    {
      xSemaphoreTake(row_lock, portMAX_DELAY);
    }
    ready_count = kept;
    for (int i = 0; i < kept; i++)
    {
      std::snprintf(ready_names[i], sizeof(ready_names[i]), "%s", scratch_names[i]);
    }
    if (row_lock != nullptr)
    {
      xSemaphoreGive(row_lock);
    }
    lock_sd();
    write_ready_file(scratch_names, kept);
    unlock_sd();
  }

  if (row_lock != nullptr)
  {
    xSemaphoreTake(row_lock, portMAX_DELAY);
  }
  for (int i = 0; i < dropped_n; i++)
  {
    if (dropped_seen[i] != 0)
    {
      continue;
    }
    const int live = name_index(dropped_names, dropped_count, dropped_scan[i]);
    if (live >= 0)
    {
      dropped_remove_at(live);
    }
  }
  int shown = 0;
  uint64_t shown_used = 0;
  for (int i = 0; i < count; i++)
  {
    if (dropped_has(staging[i].name))
    {
      continue;
    }
    if (shown != i)
    {
      staging[shown] = staging[i];
    }
    shown_used += staging[shown].bytes;
    shown++;
  }
  count = shown;
  used = shown_used;
  if (!same_catalog(count, card, used))
  {
    published_count = count;
    if (count > 0)
    {
      std::memcpy(published, staging, sizeof(SessionEntry) * static_cast<size_t>(count));
    }
    published_store.card_bytes = card;
    published_store.used_bytes = used;
    published_store.count = count;
    published_gen = published_gen + 1;
  }
  if (row_lock != nullptr)
  {
    xSemaphoreGive(row_lock);
  }
}

static void send_status(WiFiClient &client, int code, const char *text)
{
  client.printf("HTTP/1.1 %d %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", code, text);
}

static void send_list(WiFiClient &client)
{
  int ready_n = 0;
  if (row_lock != nullptr)
  {
    xSemaphoreTake(row_lock, portMAX_DELAY);
    ready_n = ready_count;
    for (int i = 0; i < ready_n; i++)
    {
      std::snprintf(http_ready[i], sizeof(http_ready[i]), "%s", ready_names[i]);
    }
    xSemaphoreGive(row_lock);
  }
  char body[2048];
  size_t used = 0;
  used += static_cast<size_t>(std::snprintf(body + used, sizeof(body) - used, "{\"files\":["));
  bool first = true;
  lock_sd();
  File root = SD_MMC.open("/");
  if (root)
  {
    for (File entry = root.openNextFile(); entry; entry = root.openNextFile())
    {
      const char *base = file_base(entry.name());
      const bool current = recording_file(base);
      if (!entry.isDirectory() && is_session_file(base) && !current && name_in(http_ready, ready_n, base) &&
          used + std::strlen(base) + 4 < sizeof(body))
      {
        used += static_cast<size_t>(std::snprintf(body + used, sizeof(body) - used, "%s\"%s\"", first ? "" : ",", base));
        first = false;
      }
      entry.close();
    }
    root.close();
  }
  unlock_sd();
  used += static_cast<size_t>(std::snprintf(body + used, sizeof(body) - used, "]}"));
  client.printf(
      "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
      static_cast<unsigned>(used));
  client.write(reinterpret_cast<const uint8_t *>(body), used);
}

static void send_file(WiFiClient &client, const char *name)
{
  char path[64];
  std::snprintf(path, sizeof(path), "/%s", name);
  if (session_open && std::strcmp(path, session_path) == 0)
  {
    send_status(client, 409, "Busy");
    return;
  }
  lock_sd();
  File file = SD_MMC.open(path, FILE_READ);
  const bool missing = !file || file.isDirectory();
  const uint32_t size = missing ? 0 : file.size();
  if (missing && file)
  {
    file.close();
  }
  unlock_sd();
  if (missing)
  {
    send_status(client, 404, "Not Found");
    return;
  }
  const bool ndjson = std::strstr(name, ".ndjson") != nullptr;
  client.printf(
      "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
      ndjson ? "application/x-ndjson" : "application/json",
      static_cast<unsigned>(size));
  uint8_t chunk[512];
  for (;;)
  {
    lock_sd();
    const int count = file.read(chunk, sizeof(chunk));
    unlock_sd();
    if (count <= 0)
    {
      break;
    }
    client.write(chunk, static_cast<size_t>(count));
    vTaskDelay(1);
  }
  lock_sd();
  file.close();
  unlock_sd();
}

static int read_line(WiFiClient &client, char *out, size_t cap)
{
  size_t used = 0;
  const uint32_t start = millis();
  while (millis() - start < 400)
  {
    if (!client.available())
    {
      vTaskDelay(1);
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
      vTaskDelay(1);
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
    char name[56];
    std::snprintf(name, sizeof(name), "%s", path + 10);
    char *done = std::strstr(name, "/done");
    if (done && done[5] == '\0' && std::strcmp(method, "POST") == 0)
    {
      *done = '\0';
      char file_path[64];
      std::snprintf(file_path, sizeof(file_path), "/%s", name);
      if (!safe_name(name) || (session_open && std::strcmp(file_path, session_path) == 0))
      {
        send_status(client, 400, "Bad Request");
      }
      else
      {
        lock_sd();
        remove_saved(file_path);
        unlock_sd();
        catalog_dirty = true;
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

static void http_task(void *)
{
  for (;;)
  {
    if (!card_ready || WiFi.status() != WL_CONNECTED)
    {
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }
    const IPAddress local = WiFi.localIP();
    if (local[0] == 0 || (local[0] == 192 && local[1] == 168 && local[2] == 4))
    {
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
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
    if (!client)
    {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    client.setTimeout(2000);
    handle_client(client);
  }
}

static bool enqueue(const LogMsg &msg, uint32_t wait_ms)
{
  if (!log_queue)
  {
    return false;
  }
  if (xQueueSend(log_queue, &msg, pdMS_TO_TICKS(wait_ms)) == pdTRUE)
  {
    return true;
  }
  if (msg.kind == MSG_SAMPLE)
  {
    dropped_samples = dropped_samples + 1;
  }
  return false;
}

static bool peek_ready(char *out, size_t cap)
{
  if (out == nullptr || cap == 0 || row_lock == nullptr)
  {
    return false;
  }
  xSemaphoreTake(row_lock, portMAX_DELAY);
  const char *name = nullptr;
  for (int i = 0; i < ready_count; i++)
  {
    if (!recording_file(ready_names[i]))
    {
      name = ready_names[i];
      break;
    }
  }
  if (name != nullptr)
  {
    std::snprintf(out, cap, "%s", name);
  }
  xSemaphoreGive(row_lock);
  return name != nullptr;
}

static void meta_name_from(const char *ndjson, char *out, size_t cap)
{
  out[0] = '\0';
  const size_t length = std::strlen(ndjson);
  if (length < 8 || length + 1 > cap || std::strcmp(ndjson + length - 7, ".ndjson") != 0)
  {
    return;
  }
  std::memcpy(out, ndjson, length - 7);
  std::memcpy(out + length - 7, ".json", 6);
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

static bool write_all(Client &client, const uint8_t *data, size_t length)
{
  size_t sent = 0;
  while (sent < length)
  {
    const size_t wrote = client.write(data + sent, length - sent);
    if (wrote == 0)
    {
      return false;
    }
    sent += wrote;
  }
  return true;
}

static bool ws_client_send(Client &client, uint8_t opcode, const uint8_t *data, size_t length)
{
  if (length > 512)
  {
    return false;
  }
  uint8_t header[4];
  size_t header_len = 0;
  header[header_len++] = static_cast<uint8_t>(0x80 | opcode);
  if (length < 126)
  {
    header[header_len++] = static_cast<uint8_t>(0x80 | length);
  }
  else
  {
    header[header_len++] = static_cast<uint8_t>(0x80 | 126);
    header[header_len++] = static_cast<uint8_t>((length >> 8) & 0xff);
    header[header_len++] = static_cast<uint8_t>(length & 0xff);
  }
  uint8_t mask[4];
  for (int i = 0; i < 4; i++)
  {
    mask[i] = static_cast<uint8_t>(esp_random() & 0xff);
  }
  uint8_t masked[512];
  for (size_t i = 0; i < length; i++)
  {
    masked[i] = data[i] ^ mask[i & 3];
  }
  return write_all(client, header, header_len) && write_all(client, mask, 4) && (length == 0 || write_all(client, masked, length));
}

static bool client_find(Client &client, char *buf, size_t cap, size_t *used, const char *needle, uint32_t timeout_ms)
{
  const uint32_t start = millis();
  while (millis() - start < timeout_ms)
  {
    if (*used > 0 && std::strstr(buf, needle) != nullptr)
    {
      return true;
    }
    while (client.available() && *used + 1 < cap)
    {
      buf[(*used)++] = static_cast<char>(client.read());
      buf[*used] = '\0';
    }
    if (*used + 1 >= cap)
    {
      const size_t keep = 80;
      std::memmove(buf, buf + *used - keep, keep);
      *used = keep;
      buf[*used] = '\0';
    }
    if (!client.connected() && !client.available())
    {
      return *used > 0 && std::strstr(buf, needle) != nullptr;
    }
    if (!client.available())
    {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  return *used > 0 && std::strstr(buf, needle) != nullptr;
}

static bool send_file(Client &client, const char *name)
{
  char path[72];
  std::snprintf(path, sizeof(path), "/%s", name);
  lock_sd();
  File file = SD_MMC.open(path, FILE_READ);
  const bool missing = !file || file.isDirectory();
  const uint32_t size = missing ? 0 : file.size();
  if (missing)
  {
    if (file)
    {
      file.close();
    }
    unlock_sd();
    return false;
  }
  char header[220];
  std::snprintf(
      header,
      sizeof(header),
      "{\"type\":\"session\",\"screenId\":\"%s\",\"name\":\"%s\",\"bytes\":%u}",
      screen_id(),
      name,
      static_cast<unsigned>(size));
  bool ok = ws_client_send(client, 0x1, reinterpret_cast<const uint8_t *>(header), std::strlen(header));
  uint8_t chunk[512];
  uint32_t sent = 0;
  while (ok && sent < size)
  {
    const int count = file.read(chunk, sizeof(chunk));
    if (count <= 0)
    {
      ok = false;
      break;
    }
    ok = ws_client_send(client, 0x2, chunk, static_cast<size_t>(count));
    sent += static_cast<uint32_t>(count);
  }
  file.close();
  unlock_sd();
  if (!ok || sent != size)
  {
    return false;
  }
  char commit[120];
  std::snprintf(commit, sizeof(commit), "{\"type\":\"commit\",\"name\":\"%s\"}", name);
  if (!ws_client_send(client, 0x1, reinterpret_cast<const uint8_t *>(commit), std::strlen(commit)))
  {
    return false;
  }
  char buf[640];
  size_t used = 0;
  buf[0] = '\0';
  if (!client_find(client, buf, sizeof(buf), &used, "\"type\":\"stored\"", 30000))
  {
    return false;
  }
  return std::strstr(buf, name) != nullptr;
}

static bool connect_receive(WiFiClient &plain, WiFiClientSecure &secure, Client **active)
{
  char host[64];
  uint16_t port = 0;
  bool secure_link = false;
  if (!screen_link_receive_host(host, sizeof(host), &port, &secure_link))
  {
    return false;
  }
  Client *client = nullptr;
  if (secure_link)
  {
    secure.stop();
    secure.setInsecure();
    secure.setTimeout(12);
    if (!secure.connect(host, port))
    {
      return false;
    }
    client = &secure;
  }
  else
  {
    plain.stop();
    plain.setTimeout(12);
    if (!plain.connect(host, port))
    {
      return false;
    }
    client = &plain;
  }
  uint8_t key_raw[16];
  for (int i = 0; i < 16; i++)
  {
    key_raw[i] = static_cast<uint8_t>(esp_random() & 0xff);
  }
  char key[25];
  base64_16(key_raw, key);
  char host_header[80];
  if ((secure_link && port == 443) || (!secure_link && port == 80))
  {
    std::snprintf(host_header, sizeof(host_header), "%s", host);
  }
  else
  {
    std::snprintf(host_header, sizeof(host_header), "%s:%u", host, static_cast<unsigned>(port));
  }
  char request[360];
  std::snprintf(
      request,
      sizeof(request),
      "GET /impulse-receive-data HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
      host_header,
      key);
  client->print(request);
  char buf[1280];
  size_t used = 0;
  buf[0] = '\0';
  if (!client_find(*client, buf, sizeof(buf), &used, "101", 8000) || !client_find(*client, buf, sizeof(buf), &used, "\"type\":\"ready\"", 8000))
  {
    client->stop();
    return false;
  }
  *active = client;
  return true;
}

static void upload_task(void *)
{
  static WiFiClient plain;
  static WiFiClientSecure secure;
  for (;;)
  {
    vTaskDelay(pdMS_TO_TICKS(2000));
    char name[56];
    if (session_open || !card_ready || !peek_ready(name, sizeof(name)))
    {
      continue;
    }
    Client *client = nullptr;
    if (!connect_receive(plain, secure, &client) || client == nullptr)
    {
      Serial.println("searching /impulse-receive-data");
      vTaskDelay(pdMS_TO_TICKS(3000));
      continue;
    }
    Serial.println("impulse-receive-data connected");
    bool failed = false;
    while (!failed && !session_open && peek_ready(name, sizeof(name)))
    {
      if (!send_file(*client, name))
      {
        failed = true;
        break;
      }
      char meta[56];
      meta_name_from(name, meta, sizeof(meta));
      if (meta[0] != '\0')
      {
        char meta_path[72];
        std::snprintf(meta_path, sizeof(meta_path), "/%s", meta);
        lock_sd();
        const bool exists = SD_MMC.exists(meta_path);
        unlock_sd();
        if (exists && !send_file(*client, meta))
        {
          failed = true;
          break;
        }
      }
      drop_saved(name);
      Serial.printf("stored %s\n", name);
    }
    client->stop();
    if (failed)
    {
      vTaskDelay(pdMS_TO_TICKS(4000));
    }
  }
}

void session_log_begin()
{
  card_ready = mount_card();
  Serial.println(card_ready ? "sd ready" : "sd missing");
  sd_lock = xSemaphoreCreateMutex();
  row_lock = xSemaphoreCreateMutex();
  log_queue = xQueueCreate(64, sizeof(LogMsg));
  cmd_queue = xQueueCreate(8, sizeof(LogCmd));
  if (!log_queue || !sd_lock || !row_lock)
  {
    Serial.println("session queue failed");
    return;
  }
  if (card_ready)
  {
    lock_sd();
    load_ready_file();
    unlock_sd();
  }
  xTaskCreatePinnedToCore(logger_task, "sdlog", 8192, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(http_task, "sessions", 8192, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(upload_task, "upload", 16384, nullptr, 1, nullptr, 0);
}

bool session_log_start(const char *oarlock_id)
{
  if (!card_ready || !log_queue)
  {
    return false;
  }
  LogMsg msg = {};
  msg.kind = MSG_START;
  if (oarlock_id)
  {
    std::snprintf(msg.id, sizeof(msg.id), "%s", oarlock_id);
  }
  if (!enqueue(msg, 20))
  {
    return false;
  }
  rec_phase = 1;
  return true;
}

void session_log_pause()
{
  rec_phase = 2;
  LogMsg msg = {};
  msg.kind = MSG_PAUSE;
  enqueue(msg, 20);
}

void session_log_resume()
{
  rec_phase = 1;
  LogMsg msg = {};
  msg.kind = MSG_RESUME;
  enqueue(msg, 20);
}

void session_log_sample(uint32_t t_ms, int32_t raw, float angle, float ax, float ay, float az, float gx, float gy, float gz, int power_w, uint8_t present)
{
  if (rec_phase != 1)
  {
    return;
  }
  LogMsg msg = {};
  msg.kind = MSG_SAMPLE;
  msg.t_ms = t_ms;
  msg.raw = raw;
  msg.power_w = static_cast<int16_t>(power_w > 32767 ? 32767 : power_w);
  msg.angle = angle;
  msg.ax = ax;
  msg.ay = ay;
  msg.az = az;
  msg.gx = gx;
  msg.gy = gy;
  msg.gz = gz;
  msg.present = present;
  enqueue(msg, 0);
}

void session_log_stop()
{
  rec_phase = 0;
  LogMsg msg = {};
  msg.kind = MSG_STOP;
  enqueue(msg, 20);
}

void session_log_poll() {}

void session_log_note_loop(uint32_t us)
{
  if (us > loop_max_us)
  {
    loop_max_us = us;
  }
}

void session_log_note_paint(uint32_t us)
{
  if (us > paint_max_us)
  {
    paint_max_us = us;
  }
}

uint32_t session_log_revision()
{
  return published_gen;
}

int session_log_copy(SessionEntry *out, int cap, SessionStore *store, uint32_t *rev)
{
  if (rev != nullptr)
  {
    *rev = 0;
  }
  if (out == nullptr || cap <= 0 || row_lock == nullptr)
  {
    return 0;
  }
  xSemaphoreTake(row_lock, portMAX_DELAY);
  int count = published_count;
  if (count > cap)
  {
    count = cap;
  }
  if (count > 0)
  {
    std::memcpy(out, published, sizeof(SessionEntry) * static_cast<size_t>(count));
  }
  if (store != nullptr)
  {
    *store = published_store;
  }
  if (rev != nullptr)
  {
    *rev = published_gen;
  }
  xSemaphoreGive(row_lock);
  return count;
}

static void enqueue_cmd(uint8_t kind, const char *name)
{
  if (cmd_queue == nullptr)
  {
    return;
  }
  LogCmd cmd = {};
  cmd.kind = kind;
  if (name != nullptr)
  {
    std::snprintf(cmd.name, sizeof(cmd.name), "%s", name);
  }
  xQueueSend(cmd_queue, &cmd, pdMS_TO_TICKS(20));
}

void session_log_upload(const char *name)
{
  enqueue_cmd(name != nullptr && name[0] != '\0' ? CMD_ONE : CMD_ALL, name);
}

void session_log_delete(const char *name)
{
  if (name == nullptr || name[0] == '\0' || cmd_queue == nullptr)
  {
    return;
  }
  LogCmd cmd = {};
  cmd.kind = CMD_DROP;
  std::snprintf(cmd.name, sizeof(cmd.name), "%s", name);
  if (xQueueSend(cmd_queue, &cmd, pdMS_TO_TICKS(20)) != pdTRUE)
  {
    return;
  }
  if (row_lock != nullptr)
  {
    xSemaphoreTake(row_lock, portMAX_DELAY);
    dropped_add(name);
    publish_remove_locked(name);
    xSemaphoreGive(row_lock);
  }
}
