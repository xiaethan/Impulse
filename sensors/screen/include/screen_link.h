#ifndef SCREEN_LINK_H
#define SCREEN_LINK_H

/* Device only. Bluetooth hands the screen the laptop network, then the
   screen keeps a WebSocket to the dashboard. */
void screen_link_begin();
void screen_link_poll();
void screen_link_resume();
void screen_link_pause();
bool screen_link_using_dashboard();
bool screen_link_target(char *host, size_t host_n, uint16_t *port);

#endif
