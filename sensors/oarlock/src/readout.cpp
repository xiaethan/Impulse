#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>

#include "../include/config.h"

#define SENSOR_NAME "Oarlock Test"

int32_t tare_offset = 0;
float filtered_force = 0.0f;
const float alpha = 0.15f;

// Test load: (raw_counts_with_load / known_load_value)
float calibration_factor = 1000.0f; 

// Deadband in CALIBRATED units (e.g: 0.5 N or 0.5 lbs)
const float DEADBAND = 0.5f; 

// Separate SPI settings for each device on the shared bus
static const SPISettings ads_spi(1000000, MSBFIRST, SPI_MODE1);
static const SPISettings ma600_spi(1000000, MSBFIRST, SPI_MODE3);

static WebServer server(80);
static int32_t latest_raw = 0;
static float latest_force = 0.0f;
static float latest_angle = 0.0f;
static float latest_ax = 0.0f;
static float latest_ay = 0.0f;
static float latest_az = 0.0f;
static float latest_gx = 0.0f;
static float latest_gy = 0.0f;
static float latest_gz = 0.0f;
static bool latest_ready = false;

static void log_begin(void)
{
    Serial.begin(115200);
    Serial0.begin(115200);
}

static void log_println(const char *text)
{
    Serial.println(text);
    Serial0.println(text);
}

static void log_println(int32_t value)
{
    Serial.println(value);
    Serial0.println(value);
}

static void log_println(float value)
{
    Serial.println(value, 2);
    Serial0.println(value, 2);
}

static void ads_command(uint8_t command)
{
    SPI.beginTransaction(ads_spi);
    digitalWrite(PIN_CS, LOW);
    SPI.transfer(command);
    digitalWrite(PIN_CS, HIGH);
    SPI.endTransaction();
}

static void ads_configure(void)
{
    uint8_t buf[5] = {
        BRIDGE_WREG,
        BRIDGE_REG0,
        BRIDGE_REG1,
        BRIDGE_REG2,
        BRIDGE_REG3
    };

    SPI.beginTransaction(ads_spi);
    digitalWrite(PIN_CS, LOW);
    SPI.transfer(buf, 5);
    digitalWrite(PIN_CS, HIGH);
    SPI.endTransaction();
}

static int32_t ads_read(void)
{
    uint8_t buf[4] = { CMD_RDATA, 0x00, 0x00, 0x00 };

    SPI.beginTransaction(ads_spi);
    digitalWrite(PIN_CS, LOW);
    SPI.transfer(buf, 4);
    digitalWrite(PIN_CS, HIGH);
    SPI.endTransaction();

    uint32_t value =
        ((uint32_t)buf[1] << 16) |
        ((uint32_t)buf[2] << 8) |
        buf[3];

    // Sign extend 24-bit value
    if (value & 0x00800000u) {
        value |= 0xff000000u;
    }

    return (int32_t)value;
}

static uint16_t ma600_read_raw(void)
{
    SPI.beginTransaction(ma600_spi);
    digitalWrite(PIN_CS_MA600, LOW);
    uint16_t raw = SPI.transfer16(0x0000);
    digitalWrite(PIN_CS_MA600, HIGH);
    SPI.endTransaction();

    return raw;
}

static float ma600_read_degrees(void)
{
    uint16_t raw = ma600_read_raw();
    return (raw / 65536.0f) * 360.0f;
}

/* MPU6050 on the M5Stamp C3: SDA G1, SCL G0. */
static const int imu_sda = 1;
static const int imu_scl = 0;
static const uint8_t imu_addr = 0x68;
static bool imu_ok = false;

static bool imu_write(uint8_t reg, uint8_t value)
{
    Wire.beginTransmission(imu_addr);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

static bool imu_read(uint8_t reg, uint8_t *buf, size_t len)
{
    Wire.beginTransmission(imu_addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) {
        return false;
    }
    if (Wire.requestFrom(imu_addr, len) != len) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        buf[i] = static_cast<uint8_t>(Wire.read());
    }
    return true;
}

static void imu_begin(void)
{
    Wire.begin(imu_sda, imu_scl);
    Wire.setClock(100000);
    Wire.setTimeOut(20);

    uint8_t who = 0;
    if (!imu_read(0x75, &who, 1) || (who != 0x68 && who != 0x70) || !imu_write(0x6B, 0x00)) {
        log_println("IMU not found");
        return;
    }
    imu_ok = true;
}

static void imu_sample(float *x, float *y, float *z, float *gyro_x, float *gyro_y, float *gyro_z)
{
    *x = 0.0f;
    *y = 0.0f;
    *z = 0.0f;
    *gyro_x = 0.0f;
    *gyro_y = 0.0f;
    *gyro_z = 0.0f;
    if (!imu_ok) {
        return;
    }

    uint8_t buf[14];
    if (!imu_read(0x3B, buf, 14)) {
        return;
    }
    auto axis = [](uint8_t hi, uint8_t lo) -> int16_t {
        return static_cast<int16_t>((static_cast<uint16_t>(hi) << 8) | lo);
    };
    *x = axis(buf[0], buf[1]) / 16384.0f;
    *y = axis(buf[2], buf[3]) / 16384.0f;
    *z = axis(buf[4], buf[5]) / 16384.0f;
    *gyro_x = axis(buf[8], buf[9]) / 131.0f;
    *gyro_y = axis(buf[10], buf[11]) / 131.0f;
    *gyro_z = axis(buf[12], buf[13]) / 131.0f;
}

void tare_sensor(void)
{
    log_println("Zeroing sensor... Do not apply load.");
    delay(1000); 

    // Flush the first 10 samples so the ADC digital filter settles
    for (int i = 0; i < 10; i++) {
        while (digitalRead(PIN_DRDY) != LOW);
        ads_read();
    }

    int64_t sum = 0;
    const int num_samples = 60;

    for (int i = 0; i < num_samples; i++) {
        while (digitalRead(PIN_DRDY) != LOW);
        sum += ads_read();
    }

    tare_offset = (int32_t)(sum / num_samples);
    filtered_force = 0.0f; // Reset filter state on tare
    log_println("Tare complete. Offset:");
    log_println(tare_offset);
}

static void handle_data(void)
{
    char body[240];
    if (!latest_ready) {
        snprintf(body, sizeof(body), "{\"raw\":null,\"force\":null,\"angle\":null}");
    } else {
        snprintf(
            body,
            sizeof(body),
            "{\"raw\":%ld,\"force\":%.2f,\"angle\":%.2f,\"ax\":%.3f,\"ay\":%.3f,\"az\":%.3f,\"gx\":%.2f,\"gy\":%.2f,\"gz\":%.2f}",
            static_cast<long>(latest_raw),
            latest_force,
            latest_angle,
            latest_ax,
            latest_ay,
            latest_az,
            latest_gx,
            latest_gy,
            latest_gz);
    }
    server.send(200, "application/json", body);
}

static void handle_root(void)
{
    server.send(200, "text/plain", "Impulse oarlock");
}

static void wifi_begin(void)
{
    const IPAddress ap_ip(192, 168, 4, 1);
    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(ap_ip, ap_ip, IPAddress(255, 255, 255, 0));
    WiFi.softAP(WIFI_SSID, WIFI_PASSWORD);
    server.on("/", HTTP_GET, handle_root);
    server.on("/data", HTTP_GET, handle_data);
    server.begin();
    log_println("Oarlock WiFi Oarlock-Server at 192.168.4.1");
}

void setup(void)
{
    log_begin();
    delay(1500);
    wifi_begin();

    // Deselect BOTH SPI devices before starting the SPI bus
    pinMode(PIN_CS, OUTPUT);
    digitalWrite(PIN_CS, HIGH);

    pinMode(PIN_CS_MA600, OUTPUT);
    digitalWrite(PIN_CS_MA600, HIGH);

    pinMode(PIN_DRDY, INPUT_PULLUP);

    SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);

    ads_command(CMD_RESET);
    delay(10);

    ads_configure();
    ads_command(CMD_START);

    log_println(SENSOR_NAME);
    tare_sensor();
    imu_begin();
}

void loop(void)
{
    // Allow re-taring anytime by sending 't' over Serial
    if ((Serial.available() && Serial.read() == 't') || 
        (Serial0.available() && Serial0.read() == 't')) {
        tare_sensor();
    }

    if (digitalRead(PIN_DRDY) != LOW) {
        server.handleClient();
        return;
    }

    // 1. Read Strain Gauge (ADS1220)
    int32_t sample = ads_read();
    int32_t raw_counts = sample - tare_offset;

    float calibrated_force = (float)raw_counts / calibration_factor;
    filtered_force = alpha * calibrated_force + (1.0f - alpha) * filtered_force;

    float output_force = filtered_force;
    if (output_force < DEADBAND && output_force > -DEADBAND) {
        output_force = 0.0f;
    }

    // 2. Read Angle Encoder (MA600)
    float oar_angle = ma600_read_degrees();

    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float gyro_x = 0.0f;
    float gyro_y = 0.0f;
    float gyro_z = 0.0f;
    imu_sample(&x, &y, &z, &gyro_x, &gyro_y, &gyro_z);

    char message[220];
    snprintf(
        message,
        sizeof(message),
        "Raw Counts: %10ld  Calibrated Force: %9.2f  Angle (deg): %7.2f  Accel X: %7.2f  Accel Y: %7.2f  Accel Z: %7.2f  Roll: %8.2f  Pitch: %8.2f  Yaw: %8.2f",
        static_cast<long>(raw_counts),
        output_force,
        oar_angle,
        x, y, z, gyro_x, gyro_y, gyro_z);
    log_println(message);

    latest_raw = raw_counts;
    latest_force = output_force;
    latest_angle = oar_angle;
    latest_ax = x;
    latest_ay = y;
    latest_az = z;
    latest_gx = gyro_x;
    latest_gy = gyro_y;
    latest_gz = gyro_z;
    latest_ready = true;
    server.handleClient();
}