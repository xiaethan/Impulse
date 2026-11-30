#include <Arduino.h>
#include <Preferences.h>

#include <cstdio>
#include <cstring>

#include "screen_server.h"
#include "screen_ui.h"

static bool stored_known = false;
static bool stored_on = false;
static int stored_seat = 0;
static char stored_boat[81] = "";
static char stored_team[81] = "";
static bool release_known = false;
static bool release_on = false;

static void remember(bool on, int seat, const char *boat, const char *team)
{
  stored_known = true;
  stored_on = on;
  stored_seat = seat;
  std::snprintf(stored_boat, sizeof(stored_boat), "%s", boat ? boat : "");
  std::snprintf(stored_team, sizeof(stored_team), "%s", team ? team : "");
}

void screen_pair_store(bool on, int seat, const char *boat, const char *team)
{
  const char *name = boat ? boat : "";
  const char *label = team ? team : "";
  if (stored_known && stored_on == on && stored_seat == seat && std::strcmp(stored_boat, name) == 0 &&
      std::strcmp(stored_team, label) == 0)
  {
    return;
  }
  Preferences prefs;
  if (!prefs.begin("screen", false))
  {
    return;
  }
  prefs.putBool("paired", on);
  prefs.putInt("seat", seat);
  prefs.putString("boat", name);
  prefs.putString("team", label);
  prefs.end();
  remember(on, seat, name, label);
}

void screen_release_store(bool release)
{
  if (release_known && release_on == release)
  {
    return;
  }
  Preferences prefs;
  if (!prefs.begin("screen", false))
  {
    return;
  }
  prefs.putBool("release", release);
  prefs.end();
  release_known = true;
  release_on = release;
}

static void screen_pair_load()
{
  Preferences prefs;
  if (!prefs.begin("screen", true))
  {
    return;
  }
  const bool on = prefs.getBool("paired", false);
  const int seat = prefs.getInt("seat", 0);
  const String boat = prefs.getString("boat", "");
  const String team = prefs.getString("team", "");
  const bool release = prefs.getBool("release", false);
  const String pair_id = prefs.getString("pairid", "");
  prefs.end();
  if (pair_id.length() == 8)
  {
    screen_remember_pairing(pair_id.c_str());
  }
  remember(on, seat, boat.c_str(), team.c_str());
  release_known = true;
  release_on = release;
  if (on && seat > 0)
  {
    screen_set_pair(true, seat, boat.c_str(), team.c_str());
  }
  else if (release)
  {
    screen_hold_unpair();
  }
}

void screen_server_begin()
{
  screen_pair_load();
}
