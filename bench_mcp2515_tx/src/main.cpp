/**
 * Bench CAN "car" simulator — ESP32-WROOM-32 + MCP2515 (8 MHz quartz)
 * SPI: CS=5  MISO=19  MOSI=23  SCK=18  INT=4 (INT unused; mcp_can polls TX)
 *
 * Uses coryjfowler mcp_can: sendMsgBuf waits for TXREQ clear (works without INT).
 * Crystal MUST be 8 MHz → MCP_8MHZ. Bitrate CAN_500KBPS.
 *
 * Note: without a NORMAL ACK peer, MCP still completes one TX attempt then
 * reports fail via return code; we keep sending (no stuck TX buffers).
 */
#include <Arduino.h>
#include <SPI.h>
#include <mcp_can.h>

static const uint8_t PIN_CS = 5;
static const uint8_t PIN_SCK = 18;
static const uint8_t PIN_MISO = 19;
static const uint8_t PIN_MOSI = 23;

MCP_CAN CAN(PIN_CS);

static uint32_t g_ok = 0;
static uint32_t g_fail = 0;

static float g_soc = 72.5f;
static float g_dash_soc = 68.0f;
static uint16_t g_gids = 280;
static uint8_t g_soh = 92;
static float g_pack_v = 360.0f;
static float g_pack_a = 12.0f;

static bool sendStd(uint32_t id, const uint8_t data[8]) {
  // 0 = std frame; mcp_can polls until TX done or timeout
  if (CAN.sendMsgBuf(id, 0, 8, const_cast<uint8_t *>(data)) == CAN_OK) {
    g_ok++;
    return true;
  }
  g_fail++;
  return false;
}

static void pack55B(uint8_t d[8], float soc_pct) {
  memset(d, 0, 8);
  uint16_t raw = (uint16_t)(soc_pct * 10.0f + 0.5f);
  if (raw > 1000) raw = 1000;
  d[0] = (uint8_t)(raw >> 2);
  d[1] = (uint8_t)((raw & 0x03) << 6);
}

static void pack59E(uint8_t d[8], float dash_pct) {
  memset(d, 0, 8);
  uint8_t b = (uint8_t)(dash_pct * 2.0f + 0.5f);
  if (b > 200) b = 200;
  d[7] = b;
}

static void pack5BC(uint8_t d[8], uint16_t gids, uint8_t soh) {
  memset(d, 0, 8);
  if (gids > 0x3FF) gids = 0x3FF;
  d[0] = (uint8_t)(gids >> 2);
  d[1] = (uint8_t)((gids & 0x03) << 6);
  d[3] = 60;
  if (soh > 100) soh = 100;
  d[4] = (uint8_t)(soh << 1);
}

static void pack1DB(uint8_t d[8], float volts, float amps_discharge) {
  memset(d, 0, 8);
  int16_t nl = (int16_t)(-amps_discharge * 2.0f);
  uint16_t cur11 = (uint16_t)(nl & 0x07FF);
  d[0] = (uint8_t)(cur11 >> 3);
  d[1] = (uint8_t)((cur11 & 0x07) << 5);
  uint16_t v10 = (uint16_t)(volts * 2.0f + 0.5f);
  if (v10 > 0x3FF) v10 = 0x3FF;
  d[2] = (uint8_t)(v10 >> 2);
  d[3] = (uint8_t)(((v10 & 0x03) << 6) | (1 << 5) | (1 << 3));
}

static void pack1DC(uint8_t d[8], float p_dis_kw, float p_chg_kw, float p_chr_kw) {
  memset(d, 0, 8);
  uint16_t dis = (uint16_t)(p_dis_kw * 4.0f + 0.5f);
  uint16_t chg = (uint16_t)(p_chg_kw * 4.0f + 0.5f);
  uint16_t chr = (uint16_t)(p_chr_kw * 10.0f + 0.5f);
  d[0] = (uint8_t)(dis >> 2);
  d[1] = (uint8_t)(((dis & 0x03) << 6) | ((chg >> 2) & 0x3F));
  d[2] = (uint8_t)(((chg & 0x03) << 4) | ((chr >> 6) & 0x0F));
  d[3] = (uint8_t)((chr & 0x3F) << 2);
}

static void pack55A(uint8_t d[8], float inv_c, float motor_c) {
  memset(d, 0, 8);
  d[1] = (uint8_t)(inv_c * 2.0f + 0.5f);
  d[2] = (uint8_t)(inv_c * 2.0f + 0.5f);
  d[5] = (uint8_t)(motor_c * 2.0f + 0.5f);
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println(F("LEAF bench — MCP2515 CAR SIM (mcp_can)"));
  Serial.println(F("Crystal MCP_8MHZ | CAN_500KBPS | MCP_ANY"));
  Serial.println(F("IDs: 0x55B 0x59E 0x5BC 0x1DB 0x1DC 0x55A"));
  Serial.printf("SPI CS=%u SCK=%u MISO=%u MOSI=%u\n", PIN_CS, PIN_SCK, PIN_MISO, PIN_MOSI);

  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);

  if (CAN.begin(MCP_ANY, CAN_500KBPS, MCP_8MHZ) != CAN_OK) {
    Serial.println(F("MCP2515 begin FAILED — check CS/SPI / 8MHz crystal"));
    while (true) {
      delay(1000);
    }
  }
  CAN.setMode(MCP_NORMAL);

  // Enable One-Shot Mode (CANCTRL.OSM bit3): TX once, clear TXREQ even if no ACK.
  // Without OSM, missing ACK makes sendMsgBuf time out and ok stays 0.
  // SPI BIT MODIFY 0x05 → addr CANCTRL 0x0F, mask 0x08, data 0x08
  digitalWrite(PIN_CS, LOW);
  SPI.transfer(0x05);
  SPI.transfer(0x0F);
  SPI.transfer(0x08);
  SPI.transfer(0x08);
  digitalWrite(PIN_CS, HIGH);

  Serial.println(F("MCP2515 OK — NORMAL+OSM (8MHz/500k, TX without ACK retry)"));
}

void loop() {
  static uint32_t last_fast = 0;
  static uint32_t last_slow = 0;
  static uint32_t last_log = 0;
  const uint32_t now = millis();

  if (now - last_fast >= 100) {
    last_fast = now;
    g_pack_a = 10.0f + 4.0f * sinf(now / 1500.0f);
    uint8_t d[8];
    pack1DB(d, g_pack_v, g_pack_a);
    sendStd(0x1DB, d);
    pack1DC(d, 80.0f, 50.0f, 6.6f);
    sendStd(0x1DC, d);
  }

  if (now - last_slow >= 250) {
    last_slow = now;
    g_soc = 70.0f + 5.0f * sinf(now / 20000.0f);
    g_dash_soc = g_soc - 4.0f;
    if (g_dash_soc < 1.0f) g_dash_soc = 1.0f;
    g_gids = (uint16_t)(250 + (g_soc / 100.0f) * 50.0f);

    uint8_t d[8];
    pack55B(d, g_soc);
    sendStd(0x55B, d);
    pack59E(d, g_dash_soc);
    sendStd(0x59E, d);
    pack5BC(d, g_gids, g_soh);
    sendStd(0x5BC, d);
    pack55A(d, 42.0f, 38.0f);
    sendStd(0x55A, d);
  }

  if (now - last_log >= 1000) {
    last_log = now;
    Serial.printf(
        "TX ok=%lu fail=%lu | SOC=%.1f | need C3 NORMAL+swap1 ACK for ok>>fail\n",
        (unsigned long)g_ok, (unsigned long)g_fail, g_soc);
  }
}
