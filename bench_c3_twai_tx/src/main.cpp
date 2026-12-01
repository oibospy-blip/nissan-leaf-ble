/**
 * C3 TWAI Leaf bench sim — 500k / 250k + UDS/OBD replies
 * Pins swap=1: TX=GPIO5 (D5), RX=GPIO4 (D4)
 * TWAI_MODE_NO_ACK so WROOM LISTEN still receives broadcasts
 * Serial: '5' = lock 500k, '2' = lock 250k, 'R' = rotate every 20s
 * Broadcast: 0x55B 0x59E 0x5BC 0x1DB 0x1DC 0x55A
 * Replies: 79B/7BB 21 02, 21 01, 21 61 and 743/763 22 0E2D
 */
#include <Arduino.h>
#include "driver/twai.h"
#include <math.h>
#include <string.h>

#define CAN_TX_PIN GPIO_NUM_5
#define CAN_RX_PIN GPIO_NUM_4

#define ID_55A 0x55A
#define ID_55B 0x55B
#define ID_59E 0x59E
#define ID_5BC 0x5BC
#define ID_1DB 0x1DB
#define ID_1DC 0x1DC

#define UDS_TX_ID 0x79B
#define UDS_RX_ID 0x7BB
#define OBD_METER_TX 0x743
#define OBD_METER_RX 0x763

#define PHASE_MS 20000UL

struct IsoTpReply {
  bool active;
  uint32_t req_id;
  uint32_t resp_id;
  uint16_t len;
  uint16_t sent;
  uint8_t seq;
  uint8_t payload[200];
};

static uint32_t g_ok = 0;
static uint32_t g_fail = 0;
static uint32_t g_rx_req = 0;
static float g_soc = 72.5f;
static float g_dash = 68.0f;
static float g_v = 360.0f;
static float g_a = 12.0f;
static uint16_t g_gids = 280;
static uint8_t g_soh = 92;
static IsoTpReply g_reply = {};
static uint16_t g_bitrate = 500;
static bool g_rotate = true;
static uint32_t g_phase_start_ms = 0;

static bool sendFrame(uint32_t id, const uint8_t *data, uint8_t len) {
  twai_message_t msg = {};
  msg.identifier = id;
  msg.extd = 0;
  msg.rtr = 0;
  msg.data_length_code = len;
  memcpy(msg.data, data, len);
  if (twai_transmit(&msg, pdMS_TO_TICKS(20)) == ESP_OK) {
    g_ok++;
    return true;
  }
  g_fail++;
  return false;
}

static bool sendStd8(uint32_t id, const uint8_t data[8]) { return sendFrame(id, data, 8); }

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
  if (gids > 0x3FF) gids = 0x3FF;
  d[0] = (uint8_t)(gids >> 2);
  d[1] = (uint8_t)((gids & 0x03) << 6);
  d[3] = 60;
  if (soh > 100) soh = 100;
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
  d[1] = 84;
  d[5] = 76;
}

static bool startTwai(uint16_t bitrate_kbps) {
  twai_stop();
  twai_driver_uninstall();
  twai_general_config_t gc = TWAI_GENERAL_CONFIG_DEFAULT(CAN_TX_PIN, CAN_RX_PIN, TWAI_MODE_NO_ACK);
  gc.tx_queue_len = 32;
  gc.rx_queue_len = 32;
  twai_timing_config_t tc = TWAI_TIMING_CONFIG_500KBITS();
  if (bitrate_kbps == 250) tc = TWAI_TIMING_CONFIG_250KBITS();
  twai_filter_config_t fc = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&gc, &tc, &fc) != ESP_OK) return false;
  if (twai_start() != ESP_OK) return false;
  return true;
}

static void setBitrate(uint16_t br, bool announce) {
  g_bitrate = (br == 250) ? 250 : 500;
  g_phase_start_ms = millis();
  g_reply.active = false;
  if (!startTwai(g_bitrate)) {
    Serial.println("TWAI reinit FAIL");
    while (true) delay(1000);
  }
  if (announce) {
    Serial.printf("PHASE -> %uk leaf | rotate=%s | IDs=55B 59E 5BC 1DB 1DC 55A\n",
                  (unsigned)g_bitrate, g_rotate ? "on" : "off");
  }
}

static void fillCellsPayload() {
  memset(g_reply.payload, 0, sizeof(g_reply.payload));
  g_reply.len = 2 + 96 * 2;
  g_reply.payload[0] = 0x61;
  g_reply.payload[1] = 0x02;
  for (uint8_t i = 0; i < 96; i++) {
    const uint16_t mv = (uint16_t)(3940 + (i % 12) * 2);
    g_reply.payload[2 + i * 2] = (uint8_t)(mv >> 8);
    g_reply.payload[3 + i * 2] = (uint8_t)(mv & 0xFF);
  }
}

static void fillDashPayload() {
  memset(g_reply.payload, 0, sizeof(g_reply.payload));
  g_reply.len = 18;
  g_reply.payload[0] = 0x62;
  g_reply.payload[1] = 0x0E;
  g_reply.payload[2] = 0x2D;
  g_reply.payload[3 + 14] = (uint8_t)(g_dash + 0.5f);
}

static void fillLbc01Payload() {
  memset(g_reply.payload, 0, sizeof(g_reply.payload));
  g_reply.len = 40;
  g_reply.payload[0] = 0x61;
  g_reply.payload[1] = 0x01;

  const int32_t cur_raw = (int32_t)(g_a * 1024.0f);
  g_reply.payload[2 + 6] = (uint8_t)((cur_raw >> 24) & 0xFF);
  g_reply.payload[2 + 7] = (uint8_t)((cur_raw >> 16) & 0xFF);
  g_reply.payload[2 + 8] = (uint8_t)((cur_raw >> 8) & 0xFF);
  g_reply.payload[2 + 9] = (uint8_t)(cur_raw & 0xFF);

  const uint16_t hx_raw = (uint16_t)(97.5f * 102.4f + 0.5f);
  g_reply.payload[2 + 28] = (uint8_t)(hx_raw >> 8);
  g_reply.payload[2 + 29] = (uint8_t)(hx_raw & 0xFF);

  const uint32_t soc_raw = (uint32_t)(g_soc * 10000.0f + 0.5f);
  g_reply.payload[2 + 31] = (uint8_t)((soc_raw >> 16) & 0xFF);
  g_reply.payload[2 + 32] = (uint8_t)((soc_raw >> 8) & 0xFF);
  g_reply.payload[2 + 33] = (uint8_t)(soc_raw & 0xFF);

  const uint32_t ah_raw = (uint32_t)(57.30f * 10000.0f + 0.5f);
  g_reply.payload[2 + 35] = (uint8_t)((ah_raw >> 16) & 0xFF);
  g_reply.payload[2 + 36] = (uint8_t)((ah_raw >> 8) & 0xFF);
  g_reply.payload[2 + 37] = (uint8_t)(ah_raw & 0xFF);
}

static void sendIsoTpSingle(uint32_t resp_id, const uint8_t *payload, uint8_t payload_len) {
  uint8_t f[8] = {};
  f[0] = payload_len;
  memcpy(f + 1, payload, payload_len);
  sendStd8(resp_id, f);
}

static void continueIsoTpReply() {
  while (g_reply.active && g_reply.sent < g_reply.len) {
    uint8_t cf[8] = {};
    cf[0] = (uint8_t)(0x20 | (g_reply.seq & 0x0F));
    uint8_t n = 0;
    while (n < 7 && g_reply.sent < g_reply.len) {
      cf[1 + n] = g_reply.payload[g_reply.sent++];
      n++;
    }
    sendStd8(g_reply.resp_id, cf);
    g_reply.seq = (uint8_t)((g_reply.seq + 1) & 0x0F);
    delay(2);
  }
  g_reply.active = false;
}

static void startIsoTpReply(uint32_t req_id, uint32_t resp_id) {
  uint8_t ff[8] = {};
  ff[0] = 0x10 | ((g_reply.len >> 8) & 0x0F);
  ff[1] = (uint8_t)(g_reply.len & 0xFF);
  const uint8_t first = g_reply.len > 6 ? 6 : (uint8_t)g_reply.len;
  memcpy(ff + 2, g_reply.payload, first);
  g_reply.active = true;
  g_reply.req_id = req_id;
  g_reply.resp_id = resp_id;
  g_reply.sent = first;
  g_reply.seq = 1;
  sendStd8(resp_id, ff);
}

static void maybeReplyToRequest(const twai_message_t &msg) {
  if (msg.extd || msg.rtr || msg.data_length_code < 3) return;

  if (g_reply.active && msg.identifier == g_reply.req_id && (msg.data[0] >> 4) == 0x3) {
    continueIsoTpReply();
    return;
  }

  if (msg.identifier == UDS_TX_ID && msg.data[0] == 0x02 && msg.data[1] == 0x21 &&
      msg.data[2] == 0x02) {
    fillCellsPayload();
    startIsoTpReply(UDS_TX_ID, UDS_RX_ID);
    Serial.println("REQ 79B 21 02 -> RESP 7BB 61 02 (96 cells MF)");
    g_rx_req++;
    return;
  }

  if (msg.identifier == UDS_TX_ID && msg.data[0] == 0x02 && msg.data[1] == 0x21 &&
      msg.data[2] == 0x01) {
    fillLbc01Payload();
    startIsoTpReply(UDS_TX_ID, UDS_RX_ID);
    Serial.println("REQ 79B 21 01 -> RESP 7BB 61 01 (SOC/Hx/Ah/I MF)");
    g_rx_req++;
    return;
  }

  if (msg.identifier == UDS_TX_ID && msg.data[0] == 0x02 && msg.data[1] == 0x21 &&
      msg.data[2] == 0x61) {
    const uint16_t soh100 = (uint16_t)g_soh * 100U;
    const uint8_t payload[6] = {0x61, 0x61, 0x00, 0x00, (uint8_t)(soh100 >> 8),
                                (uint8_t)(soh100 & 0xFF)};
    sendIsoTpSingle(UDS_RX_ID, payload, sizeof(payload));
    Serial.println("REQ 79B 21 61 -> RESP 7BB 61 61 (SOH SF)");
    g_rx_req++;
    return;
  }

  if (msg.identifier == OBD_METER_TX && msg.data[0] == 0x03 && msg.data[1] == 0x22 &&
      msg.data[2] == 0x0E && msg.data[3] == 0x2D) {
    fillDashPayload();
    startIsoTpReply(OBD_METER_TX, OBD_METER_RX);
    Serial.println("REQ 743 22 0E2D -> RESP 763 62 0E 2D (dash SOC MF)");
    g_rx_req++;
  }
}

static void pollRequests() {
  twai_message_t msg = {};
  while (twai_receive(&msg, 0) == ESP_OK) maybeReplyToRequest(msg);
}

static void handleSerial() {
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '5') {
      g_rotate = false;
      setBitrate(500, true);
      Serial.println("Serial -> lock 500k");
    } else if (c == '2') {
      g_rotate = false;
      setBitrate(250, true);
      Serial.println("Serial -> lock 250k");
    } else if (c == 'R' || c == 'r') {
      g_rotate = true;
      g_phase_start_ms = millis();
      Serial.println("Serial -> rotate 500k/250k every 20s");
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(400);
  Serial.println();
  Serial.println(F("C3 TWAI Leaf TX+UDS/OBD swap=1 TX=D5 RX=D4"));
  Serial.println(F("Modes: rotate 500k<->250k (20s) | serial 5=500k 2=250k R=rotate"));
  Serial.println(F("Broadcast 55B 59E 5BC 1DB 1DC 55A | reply 79B/7BB + 743/763"));
  g_rotate = true;
  setBitrate(500, true);
}

void loop() {
  static uint32_t last_fast = 0, last_slow = 0, last_log = 0;
  const uint32_t now = millis();

  handleSerial();

  if (g_rotate && (now - g_phase_start_ms) >= PHASE_MS) {
    setBitrate(g_bitrate == 500 ? 250 : 500, true);
  }

  pollRequests();

  if (now - last_fast >= 100) {
    last_fast = now;
    g_a = 10.0f + 4.0f * sinf(now / 1500.0f);
    uint8_t d[8];
    pack1DB(d, g_v, g_a);
    sendStd8(ID_1DB, d);
    pack1DC(d);
    sendStd8(ID_1DC, d);
  }

  if (now - last_slow >= 250) {
    last_slow = now;
    g_soc = 70.0f + 5.0f * sinf(now / 20000.0f);
    g_dash = g_soc - 4.0f;
    if (g_dash < 1.0f) g_dash = 1.0f;
    g_gids = (uint16_t)(250 + (g_soc / 100.0f) * 50.0f);
    uint8_t d[8];
    pack55B(d, g_soc);
    sendStd8(ID_55B, d);
    pack59E(d, g_dash);
    sendStd8(ID_59E, d);
    pack5BC(d, g_gids, g_soh);
    sendStd8(ID_5BC, d);
    pack55A(d);
    sendStd8(ID_55A, d);
  }

  if (now - last_log >= 1000) {
    last_log = now;
    Serial.printf("SIM %uk | TX ok=%lu fail=%lu req=%lu | SOC=%.1f dash=%.1f SOH=%u\n",
                  (unsigned)g_bitrate, (unsigned long)g_ok, (unsigned long)g_fail,
                  (unsigned long)g_rx_req, g_soc, g_dash, (unsigned)g_soh);
  }
}
