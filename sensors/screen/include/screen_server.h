#ifndef SCREEN_SERVER_H
#define SCREEN_SERVER_H

/* Device only. The screen opens its own Wi-Fi and HTTPS server so the
   dashboard can connect to it. The preview keeps polling the dashboard. */
void screen_server_begin();
void screen_pair_store(bool paired, int seat, const char *boat, const char *team);
void screen_release_store(bool release);

#endif
