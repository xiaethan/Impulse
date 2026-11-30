#ifndef SCREEN_UI_H
#define SCREEN_UI_H

#include <stdint.h>

struct ScreenOarlock
{
  char name[24];
  char target[64];
  char pairing[9];
  bool access_point;
};

void screen_show_oarlocks(const ScreenOarlock *items, int count);
bool screen_take_oarlock(ScreenOarlock *out);
void screen_assign_pairing(const char *id);
void screen_remember_pairing(const char *id);
const char *screen_pairing_id();

bool screen_begin();
void screen_set_identity(const char *id);
const char *screen_id();
void screen_set_link(bool connected);
void screen_set_battery(int percent, bool charging);
void screen_set_clock(int hour, int minute, int second);
bool screen_clock_is_set();
void screen_set_pair(bool paired, int seat, const char *boat, const char *team = "");
bool screen_is_paired();
int screen_paired_seat();
const char *screen_paired_boat();
const char *screen_paired_team();
bool screen_unpair_pending();
void screen_hold_unpair();
void screen_unpair_sent();
void screen_note_sample();
void screen_set_angle(float degrees);
void screen_poll();
void screen_draw();

#if defined(SCREEN_SIM)
bool screen_copy_bgr(uint8_t *dst);
#endif

#endif
