#ifndef SCREEN_LINK_H
#define SCREEN_LINK_H

/* Device only. Bluetooth hands the screen the network of a device running
   the Impulse app, then the screen keeps a WebSocket to that device.
   Finished sessions go to /impulse-receive-data on the same device. */
void screen_link_begin();
void screen_link_poll();
void screen_link_resume();
void screen_link_pause();
bool screen_link_using_dashboard();
bool screen_link_connected();
void screen_link_nudge();
void screen_link_device(char *out, size_t cap);
bool screen_link_target(char *host, size_t host_n, uint16_t *port);
bool screen_link_receive_host(char *host, size_t host_n, uint16_t *port, bool *secure);

#endif
