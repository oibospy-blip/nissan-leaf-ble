/**
 * C3 TWAI Leaf-frame car-sim TX (bench)
 * Pins swap=1: TX=GPIO5 (D5), RX=GPIO4 (D4)
 * Mode: TWAI_MODE_NO_ACK — frames leave without peer ACK (WROOM may be LISTEN)
 * IDs: 0x55B 0x59E 0x5BC 0x1DB 0x1DC 0x55A @ 500 kbps
 */
#include <Arduino.h>
#include "driver/twai.h"
#include <math.h>

#define CAN_TX_PIN GPIO_NUM_5  // swap=1
#define CAN_RX_PIN GPIO_NUM_4

static uint32_t g_ok = 0;
static uint32_t g_fail = 0;
static float g_soc = 72.5f;
static float g_dash = 68.0f;
static uint16_t g_gids = 280;
static uint8_t g_soh = 92;
static float g_v = 360.0f;
static float g_a = 12.0f;

static bool sendStd(uint32_t id, const uint8_t data[8]) {
  twai_message_t msg = {};
  msg.identifier = id;
  msg.extd = 0;
  msg.rtr = 0;
  msg.data_length_code = 8;
  memcpy(msg.data, data, 8);
  if (twai_transmit(&msg, pdMS_TO_TICKS(20)) == ESP_OK) {
    g_ok++;
    return true;
  }
  g_fail++;
  return false;
}

static void pack55B(uint8_t d[8], float soc) {
  memset(d, 0, 8);
  uint16_t raw = (uint16_t)(soc * 10.0f + 0.5f);
  if (raw > 1000) raw = 1000;
  d[0] = (uint8_t)(raw >> 2);
  d[1] = (uint8_t)((raw & 0x03) << 6);
}
static void pack59E(uint8_t d[8], float dash) {
  memset(d, 0, 8);
  uint8_t b = (uint8_t)(dash * 2.0f + 0.5f);
  if (b > 200) b = 200;
  d[7] = b;
}
static void pack5BC(uint8_t d[8], uint16_t gids, uint8_t soh) {
  memset(d, 0, 8);
  d[0] = (uint8_t)(gids >> 2);
  d[1] = (uint8_t)((gids & 0x03) << 6);
  d[3] = 60;
  d[4] = (uint8_t)(soh << 1);
}
static void pack1DB(uint8_t d[8], float volts, float amps) {
  memset(d, 0, 8);
  int16_t nl = (int16_t)(-amps * 2.0f);
  uint16_t cur11 = (uint16_t)(nl & 0x07FF);
  d[0] = (uint8_t)(cur11 >> 3);
  d[1] = (uint8_t)((cur11 & 0x07) << 5);
  uint16_t v10 = (uint16_t)(volts * 2.0f + 0.5f);
  d[2] = (uint8_t)(v10 >> 2);
  d[3] = (uint8_t)(((v10 & 0x03) << 6) | (1 << 5) | (1 << 3));
}
static void pack1DC(uint8_t d[8]) {
  memset(d, 0, 8);
  uint16_t dis = (uint16_t)(80.0f * 4);
  uint16_t chg = (uint16_t)(50.0f * 4);
  uint16_t chr = (uint16_t)(6.6f * 10);
  d[0] = (uint8_t)(dis >> 2);
  d[1] = (uint8_t)(((dis & 0x03) << 6) | ((chg >> 2) & 0x3F));
  d[2] = (uint8_t)(((chg & 0x03) << 4) | ((chr >> 6) & 0x0F));
  d[3] = (uint8_t)((chr & 0x3F) << 2);
}
static void pack55A(uint8_t d[8]) {
  memset(d, 0, 8);
  d[1] = 84;  // 42°C
  d[5] = 76;  // 38°C
}

void setup() {
  Serial.begin(115200);
  delay(400);
  Serial.println();
  Serial.println(F("C3 TWAI Leaf TX (NO_ACK) swap=1 TX=D5 RX=D4"));
  Serial.println(F("IDs 0x55B 0x59E 0x5BC 0x1DB 0x1DC 0x55A @ 500k"));

  twai_general_config_t gc = TWAI_GENERAL_CONFIG_DEFAULT(CAN_TX_PIN, CAN_RX_PIN, TWAI_MODE_NO_ACK);
  gc.tx_queue_len = 16;
  twai_timing_config_t tc = TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t fc = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&gc, &tc, &fc) != ESP_OK || twai_start() != ESP_OK) {
    Serial.println(F("TWAI FAIL"));
    while (true) delay(1000);
  }
  Serial.println(F("TWAI OK — transmitting"));
}

void loop() {
  static uint32_t last_fast = 0, last_slow = 0, last_log = 0;
  const uint32_t now = millis();

  if (now - last_fast >= 50) {
    last_fast = now;
    g_a = 10.0f + 4.0f * sinf(now / 1500.0f);
    uint8_t d[8];
    pack1DB(d, g_v, g_a);
    sendStd(0x1DB, d);
    pack1DC(d);
    sendStd(0x1DC, d);
  }
  if (now - last_slow >= 200) {
    last_slow = now;
    g_soc = 70.0f + 5.0f * sinf(now / 20000.0f);
    g_dash = g_soc - 4.0f;
    if (g_dash < 1) g_dash = 1;
    g_gids = (uint16_t)(250 + g_soc * 0.5f);
    uint8_t d[8];
    pack55B(d, g_soc);
    sendStd(0x55B, d);
    pack59E(d, g_dash);
    sendStd(0x59E, d);
    pack5BC(d, g_gids, g_soh);
    sendStd(0x5BC, d);
    pack55A(d);
    sendStd(0x55A, d);
  }
  if (now - last_log >= 1000) {
    last_log = now;
    Serial.printf("TX ok=%lu fail=%lu | SOC=%.1f GIDS=%u SOH=%u V=%.0f A=%.1f\n",
                  (unsigned long)g_ok, (unsigned long)g_fail, g_soc, (unsigned)g_gids,
                  (unsigned)g_soh, g_v, g_a);
  }
}
