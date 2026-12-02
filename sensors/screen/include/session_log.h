#ifndef SCREEN_SESSION_LOG_H
#define SCREEN_SESSION_LOG_H

#include <stdint.h>

/* Bits in the mask passed to session_log_sample. A clear bit is written as null. */
static const uint8_t SESSION_HAS_RAW = 1u << 0;
static const uint8_t SESSION_HAS_ANGLE = 1u << 1;
static const uint8_t SESSION_HAS_AX = 1u << 2;
static const uint8_t SESSION_HAS_AY = 1u << 3;
static const uint8_t SESSION_HAS_AZ = 1u << 4;
static const uint8_t SESSION_HAS_GX = 1u << 5;
static const uint8_t SESSION_HAS_GY = 1u << 6;
static const uint8_t SESSION_HAS_GZ = 1u << 7;

/* One NDJSON file per workout on the microSD card. Samples are queued and
   written on a separate task. The dashboard only receives sessions marked
   ready; until then they stay on the card. */
static const int SESSION_LIST_MAX = 20;

struct SessionEntry
{
  char name[56];
  char when[24];
  uint32_t bytes;
  uint8_t ready;
};

struct SessionStore
{
  uint64_t card_bytes;
  uint64_t used_bytes;
  int count;
};

void session_log_begin();
bool session_log_start(const char *oarlock_id);
void session_log_pause();
void session_log_resume();
void session_log_sample(uint32_t t_ms, int32_t raw, float angle, float ax, float ay, float az, float gx, float gy, float gz, int power_w, uint8_t present);
void session_log_stop();
void session_log_poll();
void session_log_note_loop(uint32_t us);
void session_log_note_paint(uint32_t us);
uint32_t session_log_revision();
int session_log_copy(SessionEntry *out, int cap, SessionStore *store, uint32_t *rev);
void session_log_upload(const char *name);
void session_log_delete(const char *name);

#endif
