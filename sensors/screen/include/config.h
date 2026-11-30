#ifndef SCREEN_CONFIG_H
#define SCREEN_CONFIG_H

#define SCREEN_NAME "Impulse"
/* Landscape. The panel glass is 320x480; rotation 1 turns it on its side. */
#define SCREEN_WIDTH 480
#define SCREEN_HEIGHT 320

#define PIN_BL 45

#define WINDOW_SECONDS 15
#define REFRESH_MS 200

/* Join the oarlock access point and read each sample from it. */
#define WIFI_SSID "Oarlock-Server"
#define WIFI_PASSWORD "password123"
#if defined(SCREEN_SIM)
#define OARLOCK_URL "http://127.0.0.1:8766/data"
#else
#define OARLOCK_URL "http://192.168.4.1/data"
#endif

/* The preview asks this host whether its ID has been claimed. The board
   does the reverse: it hosts HTTPS and the dashboard connects to it. */
#define DASHBOARD_ORIGIN "http://127.0.0.1:3001"

/* The board's own network, so a laptop can reach the screen's HTTPS server.
   The password is the same string the dashboard tells the coach to join. */
#define SCREEN_AP_PASSWORD "impulse123"

/* FNK0104S battery divider lands on GPIO9. Charge status is USB, not a GPIO:
   the TP4054 CHRG pin drives an LED and is not wired to the ESP32. */
#define PIN_BAT_ADC 9

#endif
