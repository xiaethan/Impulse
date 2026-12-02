#ifndef SCREEN_SESSION_META_H
#define SCREEN_SESSION_META_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static inline void json_quoted(char *out, size_t cap, const char *text)
{
  if (!text || text[0] == '\0')
  {
    snprintf(out, cap, "null");
    return;
  }
  snprintf(out, cap, "\"%s\"", text);
}

/* Facts kept beside an NDJSON workout and written to the matching .json file. */

struct SessionFacts
{
  uint32_t started_ms;
  uint32_t paused_ms;
  uint32_t pause_from;
  int pausing;
  time_t started_wall;
  int64_t started_us;
  int samples;
  int strokes;
  int power_sum;
  int power_max;
  float catch_deg;
  float peak_deg;
  int driving;
  int caught;
};

static inline void session_facts_clear(SessionFacts *facts, uint32_t now_ms, time_t wall)
{
  memset(facts, 0, sizeof(*facts));
  facts->started_ms = now_ms;
  facts->started_wall = wall > 1700000000 ? wall : 0;
}

static inline void session_facts_pause(SessionFacts *facts, uint32_t now_ms)
{
  if (!facts->pausing)
  {
    facts->pausing = 1;
    facts->pause_from = now_ms;
  }
}

static inline void session_facts_resume(SessionFacts *facts, uint32_t now_ms)
{
  if (facts->pausing)
  {
    facts->paused_ms += now_ms - facts->pause_from;
    facts->pausing = 0;
  }
}

static inline uint32_t session_facts_paused(const SessionFacts *facts, uint32_t now_ms)
{
  uint32_t paused = facts->paused_ms;
  if (facts->pausing && now_ms >= facts->pause_from)
  {
    paused += now_ms - facts->pause_from;
  }
  return paused;
}

/* One stroke is a drive that leaves the catch by 25 degrees and then comes back. */
static inline void session_facts_sample(SessionFacts *facts, int has_angle, float angle, int power_w)
{
  facts->samples += 1;
  facts->power_sum += power_w;
  if (facts->samples == 1 || power_w > facts->power_max)
  {
    facts->power_max = power_w;
  }
  if (!has_angle)
  {
    return;
  }
  if (!facts->caught)
  {
    facts->caught = 1;
    facts->catch_deg = angle;
    facts->peak_deg = angle;
    return;
  }
  if (!facts->driving)
  {
    if (angle < facts->catch_deg)
    {
      facts->catch_deg = angle;
    }
    if (angle - facts->catch_deg >= 25.0f)
    {
      facts->driving = 1;
      facts->peak_deg = angle;
    }
    return;
  }
  if (angle > facts->peak_deg)
  {
    facts->peak_deg = angle;
  }
  if (facts->peak_deg - facts->catch_deg >= 25.0f && facts->peak_deg - angle >= 8.0f)
  {
    facts->strokes += 1;
    facts->driving = 0;
    facts->catch_deg = angle;
    facts->peak_deg = angle;
  }
}

static inline int format_i64(char *dst, size_t cap, int64_t value)
{
  if (cap == 0)
  {
    return 0;
  }
  uint64_t magnitude = 0;
  if (value < 0)
  {
    magnitude = static_cast<uint64_t>(-(value + 1)) + 1;
  }
  else
  {
    magnitude = static_cast<uint64_t>(value);
  }
  char digits[24];
  int count = 0;
  do
  {
    digits[count++] = static_cast<char>('0' + magnitude % 10);
    magnitude /= 10;
  } while (magnitude > 0 && count < static_cast<int>(sizeof(digits)));
  size_t used = 0;
  if (value < 0 && used + 1 < cap)
  {
    dst[used++] = '-';
  }
  while (count > 0 && used + 1 < cap)
  {
    dst[used++] = digits[--count];
  }
  dst[used] = '\0';
  return static_cast<int>(used);
}

static inline int json_escape(char *dst, size_t cap, const char *text)
{
  size_t used = 0;
  if (!text)
  {
    text = "";
  }
  for (size_t i = 0; text[i] != '\0' && used + 2 < cap; i++)
  {
    const char c = text[i];
    if (c == '"' || c == '\\')
    {
      dst[used++] = '\\';
    }
    if (c >= 32)
    {
      dst[used++] = c;
    }
  }
  dst[used] = '\0';
  return static_cast<int>(used);
}

static inline void format_local(char *dst, size_t cap, time_t wall)
{
  struct tm parts
  {
  };
  if (wall <= 1700000000 || localtime_r(&wall, &parts) == nullptr)
  {
    dst[0] = '\0';
    return;
  }
  snprintf(
      dst,
      cap,
      "%04d-%02d-%02dT%02d:%02d:%02d",
      parts.tm_year + 1900,
      parts.tm_mon + 1,
      parts.tm_mday,
      parts.tm_hour,
      parts.tm_min,
      parts.tm_sec);
}

static inline int session_facts_json(
    char *dst,
    size_t cap,
    const SessionFacts *facts,
    uint32_t ended_ms,
    time_t ended_wall,
    const char *team,
    const char *boat,
    int seat,
    int paired,
    const char *pairing,
    const char *screen,
    const char *ndjson_name)
{
  char started[32];
  char ended[32];
  char team_out[160];
  char boat_out[160];
  format_local(started, sizeof(started), facts->started_wall);
  format_local(ended, sizeof(ended), ended_wall > 1700000000 ? ended_wall : 0);
  json_escape(team_out, sizeof(team_out), team);
  json_escape(boat_out, sizeof(boat_out), boat);
  const uint32_t paused = session_facts_paused(facts, ended_ms);
  uint32_t active = 0;
  if (ended_ms >= facts->started_ms)
  {
    const uint32_t span = ended_ms - facts->started_ms;
    active = span > paused ? span - paused : 0;
  }
  const int avg = facts->samples > 0 ? (facts->power_sum + facts->samples / 2) / facts->samples : 0;
  char seat_buf[16];
  if (paired && seat > 0)
  {
    snprintf(seat_buf, sizeof(seat_buf), "%d", seat);
  }
  else
  {
    snprintf(seat_buf, sizeof(seat_buf), "null");
  }
  char started_json[40];
  char ended_json[40];
  char team_json[180];
  char boat_json[180];
  char pairing_json[24];
  char screen_json[24];
  char file_json[80];
  char started_us[24];
  json_quoted(started_json, sizeof(started_json), started);
  json_quoted(ended_json, sizeof(ended_json), ended);
  json_quoted(team_json, sizeof(team_json), team_out);
  json_quoted(boat_json, sizeof(boat_json), boat_out);
  json_quoted(pairing_json, sizeof(pairing_json), pairing && strlen(pairing) == 8 ? pairing : "");
  json_quoted(screen_json, sizeof(screen_json), screen && screen[0] != '\0' && screen[0] != '-' ? screen : "");
  json_quoted(file_json, sizeof(file_json), ndjson_name);
  format_i64(started_us, sizeof(started_us), facts->started_us);
  return snprintf(
      dst,
      cap,
      "{\"file\":%s,\"pairing_id\":%s,\"screen_id\":%s,\"team\":%s,\"boat\":%s,\"seat\":%s,"
      "\"started_at\":%s,\"started_us\":%s,\"ended_at\":%s,\"duration_s\":%.1f,\"paused_s\":%.1f,"
      "\"strokes\":%d,\"samples\":%d,\"avg_power_w\":%d,\"max_power_w\":%d}\n",
      file_json,
      pairing_json,
      screen_json,
      team_json,
      boat_json,
      seat_buf,
      started_json,
      started_us,
      ended_json,
      static_cast<double>(active) / 1000.0,
      static_cast<double>(paused) / 1000.0,
      facts->strokes,
      facts->samples,
      avg,
      facts->samples > 0 ? facts->power_max : 0);
}

#endif
