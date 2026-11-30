/**
 * LEAF SoftAP + BLE NUS on ESP32-WROOM-32 + MCP2515 (8 MHz)
 * WiFi: LEAF / 12345678 → http://192.168.4.1/  (off when LEAF_BLE_ONLY=1)
 * BLE: "LEAF" Nordic UART — 1 Hz SOC/SOH/RX/V/A/IDS (phone app / nRF Connect)
 * SPI: CS=5 SCK=18 MISO=19 MOSI=23 INT=4 (optional)
 * Bench default: NORMAL @ 500 kbps. MCP 120 Ω jumper OFF on car OBD.
 * APK path: pio run -e esp32dev_ble -t upload  (SoftAP OFF — BT coexistence)
 */
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <SPI.h>
#include <mcp_can.h>
#include <math.h>
#include "web_page.h"
#include "uds_cells.h"
#include "can_logs.h"
#include "ble_nus.h"
#include "obd_ze1.h"

#ifndef LEAF_BLE_ONLY
#define LEAF_BLE_ONLY 0
#endif

#define PIN_CS 5
#define PIN_SCK 18
#define PIN_MISO 19
#define PIN_MOSI 23
#define PIN_INT 4

#define WIFI_AP_SSID "LEAF"
#define WIFI_AP_PASS "12345678"
#define SERIAL_BAUD 115200

#define CAN_ID_1DB 0x1DB
#define CAN_ID_1DC 0x1DC
#define CAN_ID_55A 0x55A
#define CAN_ID_55B 0x55B
#define CAN_ID_59E 0x59E
#define CAN_ID_5BC 0x5BC
#define CAN_ID_5C0 0x5C0

#define HIST_CAPACITY 720
#define HIST_SAMPLE_MS 1000
#define CAN_OK_TIMEOUT_MS 5000
#define RAW_ID_RING 16

static const IPAddress AP_IP(192, 168, 4, 1);
static const IPAddress AP_GW(192, 168, 4, 1);
static const IPAddress AP_MASK(255, 255, 255, 0);

MCP_CAN CAN(PIN_CS);
WebServer server(80);
DNSServer dnsServer;

struct HistPoint {
  uint32_t t_ms;
  float v;
};

struct CanBusState {
  uint16_t bitrate_kbps = 500;
  bool listen_only = true;  // car-first default: passive sniff on OBD/EV-CAN
  bool pins_swapped = false;  // N/A on MCP module (SPI fixed)
  bool installed = false;
  uint32_t rx_total = 0;
  uint32_t rx_ext = 0;
  uint32_t rx_rtr = 0;
  uint32_t last_ids[RAW_ID_RING] = {};
  uint8_t last_id_count = 0;
  uint8_t last_id_head = 0;
  uint32_t last_id = 0;
  uint32_t last_rx_ms = 0;
  uint32_t tec = 0;
  uint32_t rec = 0;
  uint32_t bus_errors = 0;
  bool bus_off = false;
};

struct Metrics {
  float soc = NAN, dash_soc = NAN, soh = NAN;
  float hx = NAN, ah = NAN, ah_rem = NAN, speed_kmh = NAN;
  uint16_t gids = 0;
  bool gids_valid = false;
  float pack_v = NAN, pack_a = NAN, pack_kw = NAN;
  float p_discharge_kw = NAN, p_charge_kw = NAN, p_charger_kw = NAN;
  uint8_t power_limit_reason = 0xFF;
  bool relay_on = false, relay_valid = false;
  bool interlock = false, interlock_valid = false;
  uint8_t failsafe = 0, relay_cut = 0;
  bool status_valid = false;
  float bat_temp_c = NAN, temp_min = NAN, temp_max = NAN, temp_avg = NAN, temp_seg_pct = NAN;
  uint16_t cell_min_mv = 0, cell_max_mv = 0, cell_avg_mv = 0;
  bool cell_valid = false;
  float motor_c = NAN, inv_c = NAN;
  uint32_t soc_ms = 0, soh_ms = 0, last_can_ms = 0, rx = 0, interesting = 0;
  bool twai_ok = false;
};

static CanBusState g_can;
static Metrics g;
static HistPoint g_soc_hist[HIST_CAPACITY], g_cur_hist[HIST_CAPACITY], g_tmp_hist[HIST_CAPACITY];
static uint16_t g_soc_len = 0, g_cur_len = 0, g_tmp_len = 0;
static uint16_t g_soc_head = 0, g_cur_head = 0, g_tmp_head = 0;
static uint32_t g_last_hist_ms = 0;
static uint32_t g_last_print_ms = 0;
static uint32_t g_last_ap_ms = 0;

static bool startCan();
static bool applyCanParams(uint16_t br, bool listen, bool swap);
static void handleBleCommand(const char *line);
static bool mcpSend(uint32_t id, const uint8_t data[8]);
static void handleCan();
static void handleScan();
static void handleLogs();
static void handleLogGet();
static void handleLogDelete();
static void handleStatus();
static void handleCells();
static void handleCellsScan();
static void handleHistory();

static bool canOk() {
  return g.twai_ok && g_can.last_rx_ms && (millis() - g_can.last_rx_ms) < CAN_OK_TIMEOUT_MS;
}

static void rawPushId(uint32_t id) {
  g_can.last_id = id;
  g_can.last_ids[g_can.last_id_head] = id;
  g_can.last_id_head = (uint8_t)((g_can.last_id_head + 1) % RAW_ID_RING);
  if (g_can.last_id_count < RAW_ID_RING) g_can.last_id_count++;
}

static void pollErrors() {
  if (!g_can.installed) return;
  g_can.tec = CAN.errorCountTX();
  g_can.rec = CAN.errorCountRX();
  if (CAN.checkError()) g_can.bus_errors++;
}

static void histPush(HistPoint *buf, uint16_t &len, uint16_t &head, float v) {
  buf[head] = {millis(), v};
  head = (uint16_t)((head + 1) % HIST_CAPACITY);
  if (len < HIST_CAPACITY) len++;
}

static void histJson(String &j, const HistPoint *buf, uint16_t len, uint16_t head) {
  // UI draw() expects [{t,v}, ...] (same as C3 SoftAP), not [[t,v], ...]
  j += '[';
  for (uint16_t n = 0; n < len; n++) {
    const uint16_t i = (uint16_t)((head + HIST_CAPACITY - len + n) % HIST_CAPACITY);
    if (n) j += ',';
    j += "{\"t\":";
    j += buf[i].t_ms;
    j += ",\"v\":";
    j += String(buf[i].v, 2);
    j += '}';
  }
  j += ']';
}

static void jsonNum(String &j, const char *k, float v, int dec, bool ok) {
  j += '"';
  j += k;
  j += "\":";
  if (!ok || isnan(v)) j += "null";
  else j += String(v, dec);
}
static void jsonUInt(String &j, const char *k, uint32_t v, bool ok) {
  j += '"';
  j += k;
  j += "\":";
  if (!ok) j += "null";
  else j += v;
}
static void jsonBool(String &j, const char *k, bool v, bool ok) {
  j += '"';
  j += k;
  j += "\":";
  if (!ok) j += "null";
  else j += v ? "true" : "false";
}

static bool mcpSend(uint32_t id, const uint8_t data[8]) {
  if (g_can.listen_only || !g_can.installed) return false;
  return CAN.sendMsgBuf(id, 0, 8, const_cast<uint8_t *>(data)) == CAN_OK;
}

static bool startCan() {
  pinMode(PIN_CS, OUTPUT);
  digitalWrite(PIN_CS, HIGH);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
  delay(50);
  // Hardware-ish reset pulse on CS then SPI reset via mcp_can begin retries
  digitalWrite(PIN_CS, LOW);
  delay(1);
  digitalWrite(PIN_CS, HIGH);
  delay(10);
  const INT8U speed = (g_can.bitrate_kbps == 250) ? CAN_250KBPS : CAN_500KBPS;
  bool ok = false;
  INT8U crystal = MCP_8MHZ;
  // Prefer 8 MHz (this module); fall back to 16 MHz if SPI answers but clock select fails
  const INT8U crystals[2] = {MCP_8MHZ, MCP_16MHZ};
  for (INT8U ci = 0; ci < 2 && !ok; ci++) {
    crystal = crystals[ci];
    for (int i = 0; i < 3; i++) {
      if (CAN.begin(MCP_ANY, speed, crystal) == CAN_OK) {
        ok = true;
        break;
      }
      Serial.printf("MCP begin fail try xtal=%uMHz #%d\n", crystal == MCP_8MHZ ? 8 : 16, i + 1);
      delay(40);
    }
  }
  if (!ok) {
    Serial.println("MCP2515 begin FAIL — SPI dead? CS=5 SCK=18 MISO=19 MOSI=23, module 5V+GND, 8MHz quartz");
    g_can.installed = false;
    g.twai_ok = false;
    return false;
  }
  if (crystal == MCP_16MHZ) Serial.println("WARN: MCP answered only with MCP_16MHZ");
  CAN.setMode(g_can.listen_only ? MCP_LISTENONLY : MCP_NORMAL);
  g_can.installed = true;
  g.twai_ok = true;
  Serial.printf("MCP OK %uk %s CS=%u (8MHz)\n", (unsigned)g_can.bitrate_kbps,
                g_can.listen_only ? "LISTEN" : "NORMAL", PIN_CS);
  if (g_can.listen_only) {
    Serial.println("Car test hint: 500k LISTEN; ZE1 stock OBD is often silent until OBD/UDS poll");
  }
  return true;
}

static bool applyCanParams(uint16_t br, bool listen, bool swap) {
  (void)swap;  // SPI fixed; pin-swap N/A
  const bool need_full_init =
      !g_can.installed || !g.twai_ok || (g_can.bitrate_kbps != br);
  g_can.bitrate_kbps = br;
  g_can.listen_only = listen;
  g_can.rx_total = 0;
  g_can.rx_ext = 0;
  g_can.rx_rtr = 0;
  g_can.last_id_count = 0;
  g_can.last_id_head = 0;
  g_can.last_id = 0;
  g_can.last_rx_ms = 0;
  g.rx = 0;
  g.interesting = 0;
  // Mode-only changes: avoid full MCP begin (was failing and leaving twai_ok=false)
  if (!need_full_init && g_can.installed) {
    CAN.setMode(listen ? MCP_LISTENONLY : MCP_NORMAL);
    Serial.printf("MCP mode -> %uk %s\n", (unsigned)br, listen ? "LISTEN" : "NORMAL");
    return true;
  }
  return startCan();
}

static void resetRawCounters() {
  g_can.rx_total = 0;
  g_can.rx_ext = 0;
  g_can.rx_rtr = 0;
  g_can.last_id_count = 0;
  g_can.last_id_head = 0;
  g_can.last_id = 0;
  g_can.last_rx_ms = 0;
  g_can.tec = 0;
  g_can.rec = 0;
  g_can.bus_errors = 0;
  g_can.bus_off = false;
  g.rx = 0;
  g.interesting = 0;
  Serial.println("BLE/serial reset raw counters");
}

static void handleBleCommand(const char *line) {
  if (!line || !line[0]) return;
  String cmd(line);
  cmd.trim();
  cmd.toUpperCase();
  Serial.printf("BLE RX cmd: %s\n", cmd.c_str());

  if (cmd == "LISTEN" || cmd == "500" || cmd == "CAN 500" || cmd == "CAN 500 LISTEN" ||
      cmd == "500 LISTEN") {
    applyCanParams(500, true, false);
    return;
  }
  if (cmd == "NORMAL" || cmd == "CAN 500 NORMAL" || cmd == "500 NORMAL") {
    applyCanParams(500, false, false);
    return;
  }
  if (cmd == "RESET" || cmd == "CLR" || cmd == "CLEAR") {
    resetRawCounters();
    return;
  }
  if (cmd == "UDS" || cmd == "CELLS") {
    // Keep cell-pair group 21 02 as a separate Field control
    if (g_can.listen_only) applyCanParams(500, false, false);
    udsRequestScan();
    return;
  }
  if (cmd == "OBD" || cmd == "OBD ON" || cmd == "POLL" || cmd == "SCAN") {
    // LeafSpy-style ZE1 OBD: meter + LBC 21 01/04/61 + VCM 22 121A speed
    if (g_can.listen_only) applyCanParams(500, false, false);
    obdSetEnabled(true);
    obdRequestNow();
    return;
  }
  if (cmd == "OBD OFF") {
    obdSetSpeedFast(false);
    obdSetEnabled(false);
    return;
  }
  if (cmd == "SPDFAST ON" || cmd == "SPD FAST ON" || cmd == "RACE ON") {
    // VCM speed-only @ ~200 ms + faster NUS while APK race timer armed
    if (g_can.listen_only) applyCanParams(500, false, false);
    obdSetSpeedFast(true);
    return;
  }
  if (cmd == "SPDFAST OFF" || cmd == "SPD FAST OFF" || cmd == "RACE OFF") {
    obdSetSpeedFast(false);
    return;
  }
  Serial.println("BLE cmd ? Use: LISTEN, NORMAL, RESET, UDS, OBD, SPDFAST ON/OFF");
}

static void decode1DB(const uint8_t *d) {
  int16_t cur = (int16_t)(((uint16_t)d[0] << 3) | (d[1] >> 5));
  if (cur & 0x0400) cur |= 0xF800;
  g.pack_a = -cur / 2.0f;
  const uint16_t vraw = (uint16_t)(((uint16_t)d[2] << 2) | (d[3] >> 6));
  g.pack_v = vraw / 2.0f;
  g.pack_kw = g.pack_v * g.pack_a / 1000.0f;
  g.failsafe = d[1] & 0x07;
  g.relay_cut = (d[1] >> 3) & 0x03;
  g.interlock = (d[3] >> 3) & 0x01;
  g.interlock_valid = true;
  g.relay_on = (d[3] >> 5) & 0x01;
  g.relay_valid = true;
  g.status_valid = true;
}
static void decode1DC(const uint8_t *d) {
  g.p_discharge_kw = ((d[0] << 2) | (d[1] >> 6)) / 4.0f;
  g.p_charge_kw = (((d[1] & 0x3F) << 2) | (d[2] >> 4)) / 4.0f;
  g.p_charger_kw = (((d[2] & 0x0F) << 6) | (d[3] >> 2)) / 10.0f;
}
static void decode55A(const uint8_t *d) {
  g.inv_c = d[1] / 2.0f;
  g.motor_c = d[5] / 2.0f;
}
static void decode55B(const uint8_t *d) {
  const uint16_t raw = (uint16_t)((d[0] << 2) | (d[1] >> 6));
  if (raw == 0x3FFu) return;
  const float soc = raw / 10.0f;
  if (soc > 100.0f) return;
  g.soc = soc;
  g.soc_ms = millis();
}
static void decode59E(const uint8_t *d) {
  const float dash = d[7] / 2.0f;
  if (dash > 0.0f && dash <= 100.0f) g.dash_soc = dash;
}
static void decode5BC(const uint8_t *d) {
  const uint16_t gids = (uint16_t)((d[0] << 2) | (d[1] >> 6));
  if (gids != 0x3FF) {
    g.gids = gids;
    g.gids_valid = true;
  }
  g.temp_seg_pct = d[3] * (5.0f / 12.0f);
  const uint8_t soh = (uint8_t)((d[4] >> 1) & 0x7F);
  if (soh >= 1 && soh <= 100) {
    g.soh = soh;
    g.soh_ms = millis();
  }
  g.power_limit_reason = (d[5] >> 5) & 0x07;
}
static void decode5C0(const uint8_t *d) {
  const uint8_t mux_hi = d[0] >> 6;
  if (mux_hi >= 1 && mux_hi <= 3) {
    const float t = d[2] / 2.0f - 40.0f;
    if (t > -39.0f && t < 85.0f) {
      g.bat_temp_c = t;
      if (mux_hi == 1) g.temp_max = t;
      else if (mux_hi == 2) g.temp_avg = t;
      else g.temp_min = t;
    }
  }
  const uint8_t mux_lo = d[0] & 0x07;
  if (mux_lo >= 1 && mux_lo <= 3) {
    const float tdbc = ((d[2] >> 1) & 0x7F) - 40.0f;
    if (tdbc > -39.0f && tdbc < 85.0f) {
      if (mux_lo == 1) g.temp_max = tdbc;
      else if (mux_lo == 2) g.temp_avg = tdbc;
      else g.temp_min = tdbc;
      if (isnan(g.bat_temp_c)) g.bat_temp_c = tdbc;
    }
    const uint16_t cell = (uint16_t)(((d[5] >> 2) & 0x3F) * 40 + 1900);
    if (cell >= 1900 && cell <= 4380) {
      if (mux_lo == 1) g.cell_max_mv = cell;
      else if (mux_lo == 2) g.cell_avg_mv = cell;
      else g.cell_min_mv = cell;
      if (g.cell_min_mv && g.cell_max_mv) g.cell_valid = true;
    }
  }
}

static void sendPortalHtml() {
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "0");
  // send_P avoids chunked PROGMEM streaming glitches on SoftAP phones
  server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
}

static void handleCaptive() { sendPortalHtml(); }
static void sendRedirectRoot() {
  server.sendHeader("Location", String("http://") + AP_IP.toString() + "/", true);
  server.send(302, "text/plain", "Redirect");
}

static void handleStatus() {
  const uint32_t now = millis();
  const bool ok = canOk();
  const bool ever_rx = g_can.rx_total > 0;
  const bool car_silent = !ok && !ever_rx && now > 15000;
  const char *status_txt =
      ok ? "ok"
         : (car_silent
                ? "silent bus @500k: ZE1 OBD gatewayed — use OBD poll (NORMAL) while READY"
                : "waiting for CAN");
  String j;
  j.reserve(900);
  j = '{';
  jsonNum(j, "soc", g.soc, 1, !isnan(g.soc));
  j += ",\"soc_valid\":";
  j += isnan(g.soc) ? "false" : "true";
  j += ",\"soc_age_ms\":";
  j += isnan(g.soc) ? String("null") : String(now - g.soc_ms);
  j += ',';
  jsonNum(j, "soh", g.soh, 0, !isnan(g.soh));
  j += ",\"soh_valid\":";
  j += isnan(g.soh) ? "false" : "true";
  j += ",\"soh_age_ms\":";
  j += isnan(g.soh) ? String("null") : String(now - g.soh_ms);
  j += ',';
  jsonNum(j, "dash_soc", g.dash_soc, 1, !isnan(g.dash_soc));
  j += ',';
  jsonUInt(j, "gids", g.gids, g.gids_valid);
  j += ',';
  jsonNum(j, "pack_v", g.pack_v, 1, !isnan(g.pack_v));
  j += ',';
  jsonNum(j, "pack_a", g.pack_a, 1, !isnan(g.pack_a));
  j += ',';
  jsonNum(j, "pack_kw", g.pack_kw, 2, !isnan(g.pack_kw));
  j += ',';
  jsonNum(j, "p_discharge_kw", g.p_discharge_kw, 2, !isnan(g.p_discharge_kw));
  j += ',';
  jsonNum(j, "p_charge_kw", g.p_charge_kw, 2, !isnan(g.p_charge_kw));
  j += ',';
  jsonNum(j, "p_charger_kw", g.p_charger_kw, 2, !isnan(g.p_charger_kw));
  j += ',';
  jsonUInt(j, "power_limit_reason", g.power_limit_reason, g.power_limit_reason != 0xFF);
  j += ',';
  jsonBool(j, "relay_on", g.relay_on, g.relay_valid);
  j += ',';
  jsonBool(j, "interlock", g.interlock, g.interlock_valid);
  j += ',';
  jsonUInt(j, "failsafe", g.failsafe, g.status_valid);
  j += ',';
  jsonUInt(j, "relay_cut", g.relay_cut, g.status_valid);
  j += ',';
  jsonNum(j, "bat_temp_c", g.bat_temp_c, 1, !isnan(g.bat_temp_c));
  j += ',';
  jsonNum(j, "temp_min", g.temp_min, 1, !isnan(g.temp_min));
  j += ',';
  jsonNum(j, "temp_max", g.temp_max, 1, !isnan(g.temp_max));
  j += ',';
  jsonNum(j, "temp_avg", g.temp_avg, 1, !isnan(g.temp_avg));
  j += ',';
  jsonNum(j, "temp_seg_pct", g.temp_seg_pct, 0, !isnan(g.temp_seg_pct));
  j += ',';
  jsonUInt(j, "cell_min_mv", g.cell_min_mv, g.cell_valid);
  j += ',';
  jsonUInt(j, "cell_max_mv", g.cell_max_mv, g.cell_valid);
  j += ',';
  jsonUInt(j, "cell_avg_mv", g.cell_avg_mv, g.cell_valid);
  j += ',';
  if (g.cell_valid && g.cell_max_mv >= g.cell_min_mv)
    jsonUInt(j, "cell_delta_mv", g.cell_max_mv - g.cell_min_mv, true);
  else
    j += "\"cell_delta_mv\":null";
  j += ',';
  jsonNum(j, "motor_c", g.motor_c, 1, !isnan(g.motor_c));
  j += ',';
  jsonNum(j, "inv_c", g.inv_c, 1, !isnan(g.inv_c));
  j += ",\"can_ok\":";
  j += ok ? "true" : "false";
  j += ",\"age\":";
  j += isnan(g.soc) ? String("null") : String(now - g.soc_ms);
  j += ",\"rx\":";
  j += g_can.rx_total;
  j += ",\"interesting\":";
  j += g.interesting;
  j += ",\"bitrate_kbps\":";
  j += g_can.bitrate_kbps;
  j += ",\"can_mode\":\"";
  j += g_can.listen_only ? "listen" : "normal";
  j += "\",\"last_id\":";
  j += g_can.rx_total ? String(g_can.last_id) : String("null");
  j += ",\"tec\":";
  j += g_can.tec;
  j += ",\"rec\":";
  j += g_can.rec;
  j += ",\"bus_errors\":";
  j += g_can.bus_errors;
  j += ",\"bus_off\":";
  j += g_can.bus_off ? "true" : "false";
  j += ",\"uptime_ms\":";
  j += now;
  j += ",\"ever_rx\":";
  j += ever_rx ? "true" : "false";
  j += ",\"cells_uds\":";
  j += udsGet().valid ? "true" : "false";
  j += ",\"uds_status\":\"";
  j += udsGet().status ? udsGet().status : "idle";
  j += "\",\"status\":\"";
  j += status_txt;
  j += "\",\"hw\":\"WROOM+MCP2515\"}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.sendHeader("Pragma", "no-cache");
  server.send(200, "application/json", j);
}

static void handleCan() {
  bool reinited = false;
  if (server.hasArg("bitrate")) {
    const int br = server.arg("bitrate").toInt();
    if (br == 250 || br == 500) {
      g_can.bitrate_kbps = (uint16_t)br;
      reinited = true;
    }
  }
  if (server.hasArg("mode")) {
    g_can.listen_only = (server.arg("mode") != "normal");
    reinited = true;
  }
  if (server.hasArg("swap")) {
    g_can.pins_swapped = server.arg("swap").toInt() != 0;  // stored only; N/A electrically
  }
  if (reinited) startCan();

  String j = "{\"bitrate_kbps\":";
  j += g_can.bitrate_kbps;
  j += ",\"mode\":\"";
  j += g_can.listen_only ? "listen" : "normal";
  j += "\",\"swap\":";
  j += g_can.pins_swapped ? "true" : "false";
  j += ",\"tx_silk\":\"MCP\",\"rx_silk\":\"MCP\"";
  j += ",\"rx_total\":";
  j += g_can.rx_total;
  j += ",\"rx_ext\":";
  j += g_can.rx_ext;
  j += ",\"rx_rtr\":";
  j += g_can.rx_rtr;
  j += ",\"last_id\":";
  j += g_can.rx_total ? String(g_can.last_id) : String("null");
  j += ",\"last_ids\":[";
  for (uint8_t n = 0; n < g_can.last_id_count; n++) {
    const uint8_t idx =
        (uint8_t)((g_can.last_id_head + RAW_ID_RING - g_can.last_id_count + n) % RAW_ID_RING);
    if (n) j += ',';
    j += "\"0x";
    char hex[8];
    snprintf(hex, sizeof(hex), "%03X", (unsigned)g_can.last_ids[idx]);
    j += hex;
    j += '"';
  }
  j += "],\"tec\":";
  j += g_can.tec;
  j += ",\"rec\":";
  j += g_can.rec;
  j += ",\"bus_errors\":";
  j += g_can.bus_errors;
  j += ",\"bus_off\":";
  j += g_can.bus_off ? "true" : "false";
  j += ",\"can_ok\":";
  j += canOk() ? "true" : "false";
  j += ",\"note\":\"MCP2515 8MHz · car: 120Ω jumper OFF on OBD\"}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.sendHeader("Pragma", "no-cache");
  server.send(200, "application/json", j);
}

static void handleScan() {
  if (server.hasArg("bitrate") || server.hasArg("seconds") || server.hasArg("mode") ||
      server.method() == HTTP_POST) {
    if (scanBusy()) {
      server.send(409, "application/json", "{\"error\":\"scan_busy\"}");
      return;
    }
    uint16_t br = g_can.bitrate_kbps;
    bool listen = g_can.listen_only;
    bool swap = g_can.pins_swapped;
    uint16_t sec = SCAN_DEFAULT_SEC;
    if (server.hasArg("bitrate")) br = (uint16_t)server.arg("bitrate").toInt();
    if (server.hasArg("mode")) listen = server.arg("mode") != "normal";
    if (server.hasArg("swap")) swap = server.arg("swap").toInt() != 0;
    if (server.hasArg("seconds")) sec = (uint16_t)server.arg("seconds").toInt();
    scanRememberRestore(g_can.bitrate_kbps, g_can.listen_only, g_can.pins_swapped);
    if (!scanStart(br, listen, swap, sec)) {
      server.send(500, "application/json", "{\"error\":\"start_failed\"}");
      return;
    }
  }
  const ScanStatus &st = scanGetStatus();
  const ScanResult &last = scanGetLast();
  String j = "{\"phase\":";
  j += (int)st.phase;
  j += ",\"status\":\"";
  j += st.status ? st.status : "idle";
  j += "\",\"busy\":";
  j += scanBusy() ? "true" : "false";
  j += ",\"duration_s\":";
  j += st.duration_s;
  j += ",\"bitrate_kbps\":";
  j += st.bitrate_kbps;
  j += ",\"mode\":\"";
  j += st.listen_only ? "listen" : "normal";
  j += "\",\"swap\":";
  j += st.swap ? "true" : "false";
  j += ",\"rx_now\":";
  j += st.rx_now;
  j += ",\"remain_ms\":";
  if (st.phase == SCAN_RUNNING) {
    const int32_t rem = (int32_t)(st.ends_ms - millis());
    j += rem > 0 ? rem : 0;
  } else
    j += 0;
  j += ",\"last_file\":\"";
  j += st.last_file;
  j += "\",\"last_rx\":";
  j += last.ok ? String(last.rx_count) : String("null");
  j += '}';
  server.send(200, "application/json", j);
}

static void handleLogs() {
  if (server.hasArg("clear")) logsClearAll();
  server.send(200, "application/json", logsListJson());
}
static void handleLogGet() {
  if (!server.hasArg("name")) {
    server.send(400, "text/plain", "name required");
    return;
  }
  String body;
  if (!logsReadFile(server.arg("name"), body)) {
    server.send(404, "text/plain", "not found");
    return;
  }
  server.sendHeader("Content-Disposition",
                    "attachment; filename=\"" + server.arg("name") + "\"");
  server.send(200, "application/json", body);
}
static void handleLogDelete() {
  if (!server.hasArg("name")) {
    server.send(400, "application/json", "{\"error\":\"name\"}");
    return;
  }
  const bool ok = logsDeleteFile(server.arg("name"));
  server.send(ok ? 200 : 404, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
}

static void handleCells() {
  const UdsCells &c = udsGet();
  const uint32_t now = millis();
  String j = "{\"ok\":";
  j += c.valid ? "true" : "false";
  j += ",\"count\":96,\"state\":";
  j += (int)c.state;
  j += ",\"status\":\"";
  j += c.status ? c.status : "idle";
  j += "\",\"age_ms\":";
  j += c.valid ? String(now - c.updated_ms) : String("null");
  j += ",\"next_poll_ms\":";
  j += (c.next_poll_ms > now) ? (c.next_poll_ms - now) : 0;
  j += ",\"min_mv\":";
  j += c.valid ? String(c.min_mv) : String("null");
  j += ",\"max_mv\":";
  j += c.valid ? String(c.max_mv) : String("null");
  j += ",\"delta_mv\":";
  j += c.valid ? String(c.delta_mv) : String("null");
  j += ",\"cells\":[";
  if (c.valid) {
    for (int i = 0; i < UDS_CELL_COUNT; i++) {
      if (i) j += ',';
      j += c.mv[i];
    }
  }
  j += "]}";
  server.send(200, "application/json", j);
}
static void handleCellsScan() {
  udsRequestScan();
  server.send(200, "application/json", "{\"queued\":true}");
}
static void handleHistory() {
  String j = "{\"soc\":";
  histJson(j, g_soc_hist, g_soc_len, g_soc_head);
  j += ",\"current\":";
  histJson(j, g_cur_hist, g_cur_len, g_cur_head);
  j += ",\"temp\":";
  histJson(j, g_tmp_hist, g_tmp_len, g_tmp_head);
  j += '}';
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.sendHeader("Pragma", "no-cache");
  server.send(200, "application/json", j);
}

static void initSoftAp() {
  WiFi.persistent(false);
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);
  delay(150);
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  WiFi.softAPConfig(AP_IP, AP_GW, AP_MASK);
  WiFi.softAP(WIFI_AP_SSID, WIFI_AP_PASS, 1, 0, 4);
  delay(300);
  WiFi.softAPConfig(AP_IP, AP_GW, AP_MASK);
  Serial.printf("SoftAP SSID=%s pass=%s IP=%s\n", WIFI_AP_SSID, WIFI_AP_PASS,
                WiFi.softAPIP().toString().c_str());
  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(53, "*", AP_IP);
}

static void initWeb() {
  server.on("/", HTTP_ANY, handleCaptive);
  server.on("/api/status", HTTP_ANY, handleStatus);
  server.on("/api/can", HTTP_ANY, handleCan);
  server.on("/api/scan", HTTP_ANY, handleScan);
  server.on("/api/logs", HTTP_ANY, handleLogs);
  server.on("/api/log", HTTP_ANY, handleLogGet);
  server.on("/api/log/delete", HTTP_ANY, handleLogDelete);
  server.on("/api/history", HTTP_ANY, handleHistory);
  server.on("/api/cells", HTTP_ANY, handleCells);
  server.on("/api/cells/scan", HTTP_ANY, handleCellsScan);
  server.on("/health", HTTP_ANY, []() { server.send(200, "text/plain", "ok"); });
  server.on("/generate_204", HTTP_ANY, handleCaptive);
  server.on("/gen_204", HTTP_ANY, handleCaptive);
  server.on("/hotspot-detect.html", HTTP_ANY, handleCaptive);
  server.on("/ncsi.txt", HTTP_ANY, []() { server.send(200, "text/plain", "Microsoft NCSI"); });
  server.on("/fwlink/", HTTP_ANY, sendRedirectRoot);
  server.onNotFound([]() { handleCaptive(); });
  server.begin();
  Serial.println("HTTP ready http://192.168.4.1/");
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(500);
  Serial.println();
#if LEAF_BLE_ONLY
  Serial.println("LEAF BLE-only — WROOM + MCP2515 8MHz (SoftAP OFF)");
#else
  Serial.println("LEAF SoftAP — WROOM + MCP2515 8MHz");
#endif
  Serial.println("Car OBD: pin6=H pin14=L pin4=GND | MCP 120 jumper OFF");
  pinMode(PIN_INT, INPUT_PULLUP);
  logsBegin();
  scanSetTwaiApply(applyCanParams);
  udsInit();
  udsSetSend(mcpSend);
  udsSetAutoPoll(false);
  obdInit();
  obdSetSend(mcpSend);
  bleSetCommandHandler(handleBleCommand);
  // Bring MCP up BEFORE NimBLE — SPI init was flaking after BLE start
  g.twai_ok = startCan();
#if LEAF_BLE_ONLY
  // Classic ESP32: SoftAP + NimBLE share the 2.4 GHz radio; SoftAP often
  // starves advertising so phones show LEAF missing / BT "inactive".
  WiFi.persistent(false);
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);
  delay(200);
  bleBegin("LEAF");
#else
  initSoftAp();
  delay(100);
  initWeb();
  bleBegin("LEAF");
#endif
#if LEAF_BLE_ONLY
  Serial.println("SoftAP disabled · BLE NUS only (phone APK path)");
#else
  Serial.printf("Stations=%u  SoftAP LEAF / 12345678 + BLE NUS\n", WiFi.softAPgetStationNum());
#endif
  if (!g.twai_ok) {
    Serial.println("MCP retry after radio init...");
    g.twai_ok = startCan();
  }
}

void loop() {
#if !LEAF_BLE_ONLY
  dnsServer.processNextRequest();
  server.handleClient();
#endif

  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == 'N' || c == 'n') {
      applyCanParams(500, false, false);
      Serial.println("Serial -> 500k NORMAL");
    } else if (c == 'L' || c == 'l') {
      applyCanParams(500, true, false);
      Serial.println("Serial -> 500k LISTEN");
    } else if (c == 'U' || c == 'u') {
      handleBleCommand("UDS");
    } else if (c == 'O' || c == 'o') {
      handleBleCommand("OBD");
    }
  }

  if (g.twai_ok) {
    while (CAN_MSGAVAIL == CAN.checkReceive()) {
      long unsigned id = 0;
      uint8_t len = 0;
      uint8_t d[8] = {};
      if (CAN.readMsgBuf(&id, &len, d) != CAN_OK) break;
      g_can.rx_total++;
      g.rx = g_can.rx_total;
      g_can.last_rx_ms = millis();
      g.last_can_ms = g_can.last_rx_ms;
      rawPushId((uint32_t)id);
      scanOnFrame((uint32_t)id, len, d);

      CanFrame fr = {};
      fr.id = (uint32_t)id;
      fr.len = len > 8 ? 8 : len;
      memcpy(fr.data, d, fr.len);
      if (!g_can.listen_only) {
        if (fr.id == UDS_TX_ID || fr.id == UDS_RX_ID) udsOnFrame(fr);
        if (fr.id == OBD_METER_RX || fr.id == OBD_LBC_RX || fr.id == OBD_VCM_RX ||
            fr.id == OBD_METER_TX || fr.id == OBD_LBC_TX || fr.id == OBD_VCM_TX)
          obdOnFrame(fr);
      }

      switch (fr.id) {
        case CAN_ID_1DB:
          if (len >= 4) {
            g.interesting++;
            decode1DB(d);
          }
          break;
        case CAN_ID_1DC:
          if (len >= 4) {
            g.interesting++;
            decode1DC(d);
          }
          break;
        case CAN_ID_55A:
          if (len >= 6) {
            g.interesting++;
            decode55A(d);
          }
          break;
        case CAN_ID_55B:
          if (len >= 2) {
            g.interesting++;
            decode55B(d);
          }
          break;
        case CAN_ID_59E:
          if (len >= 8) {
            g.interesting++;
            decode59E(d);
          }
          break;
        case CAN_ID_5BC:
          if (len >= 6) {
            g.interesting++;
            decode5BC(d);
          }
          break;
        case CAN_ID_5C0:
          if (len >= 6) {
            g.interesting++;
            decode5C0(d);
          }
          break;
        default:
          break;
      }
    }
  }

  const uint32_t now = millis();
  pollErrors();
  scanTick(now, g_can.rx_total, g_can.tec, g_can.rec, g_can.bus_errors, g_can.bus_off);

  // ZE1 OBD active poll: auto when silent, or Field-control OBD button.
  // If poll arms while still LISTEN, flip to NORMAL and tick again so TX starts.
  if (g.twai_ok && !scanBusy()) {
    obdTick(now, g_can.rx_total, g_can.listen_only);
    if ((obdEnabled() || obdWantsNormal()) && g_can.listen_only) {
      applyCanParams(g_can.bitrate_kbps ? g_can.bitrate_kbps : 500, false, false);
      Serial.println("OBD -> NORMAL (needed for UDS TX)");
      obdTick(now, g_can.rx_total, g_can.listen_only);
    }
    const ObdZe1Metrics &om = obdGet();
    if (om.dash_ok && !isnan(om.dash_soc)) {
      g.dash_soc = om.dash_soc;
      // Prefer dash SOC on silent OBD (no 0x55B broadcast)
      if (isnan(g.soc) || (now - g.soc_ms) > 5000) {
        g.soc = om.dash_soc;
        g.soc_ms = om.updated_ms ? om.updated_ms : now;
      }
    }
    if (om.pack_ok && !isnan(om.pack_soc)) {
      // Prefer precise pack SOC from LBC when present
      g.soc = om.pack_soc;
      g.soc_ms = om.updated_ms ? om.updated_ms : now;
    }
    if (om.soh_ok && !isnan(om.soh)) {
      g.soh = om.soh;
      g.soh_ms = om.updated_ms ? om.updated_ms : now;
    }
    if (!isnan(om.hx)) g.hx = om.hx;
    if (!isnan(om.ah)) g.ah = om.ah;
    if (!isnan(om.ah_rem)) g.ah_rem = om.ah_rem;
    if (!isnan(om.current_a)) {
      g.pack_a = om.current_a;
      if (!isnan(g.pack_v)) g.pack_kw = g.pack_v * g.pack_a / 1000.0f;
    }
    if (om.speed_ok && !isnan(om.speed_kmh)) g.speed_kmh = om.speed_kmh;
    if (om.temp_ok) {
      if (!isnan(om.temp_min)) g.temp_min = om.temp_min;
      if (!isnan(om.temp_max)) g.temp_max = om.temp_max;
      if (!isnan(om.temp_avg)) {
        g.temp_avg = om.temp_avg;
        g.bat_temp_c = om.temp_avg;
      }
    }
  }

  static uint32_t g_cells_ble_ms = 0;
  if (g.twai_ok && !g_can.listen_only && !scanBusy()) {
    if (g_can.rx_total > 0 && !udsAutoPollEnabled()) udsSetAutoPoll(true);
    udsTick(now);
    const UdsCells &uc = udsGet();
    if (uc.valid) {
      g.cell_min_mv = uc.min_mv;
      g.cell_max_mv = uc.max_mv;
      g.cell_avg_mv = (uint16_t)((uc.min_mv + uc.max_mv) / 2);
      g.cell_valid = true;
      // ZE1 96sNp: sum of series cell-pair mV ≈ pack voltage (OVMS also has trailer V/100)
      {
        uint32_t sum_mv = 0;
        uint16_t n_ok = 0;
        for (int i = 0; i < UDS_CELL_COUNT; i++) {
          if (uc.mv[i] >= 500 && uc.mv[i] < 5000) {
            sum_mv += uc.mv[i];
            n_ok++;
          }
        }
        if (n_ok >= 90) {
          g.pack_v = sum_mv / 1000.0f;
          if (!isnan(g.pack_a)) g.pack_kw = g.pack_v * g.pack_a / 1000.0f;
        }
      }
      // Push 96 cells to phone APK once per successful UDS parse
      if (bleConnected() && uc.updated_ms != 0 && uc.updated_ms != g_cells_ble_ms) {
        g_cells_ble_ms = uc.updated_ms;
        char hdr[96];
        snprintf(hdr, sizeof(hdr), "CELLS n=96 min=%u max=%u dV=%u",
                 (unsigned)uc.min_mv, (unsigned)uc.max_mv, (unsigned)uc.delta_mv);
        bleNotifyLine(hdr);
        delay(20);
        for (int chunk = 0; chunk < 6; chunk++) {
          char line[160];
          int pos = snprintf(line, sizeof(line), "CV%d=", chunk);
          for (int i = 0; i < 16 && pos > 0 && pos < (int)sizeof(line) - 8; i++) {
            const int idx = chunk * 16 + i;
            pos += snprintf(line + pos, sizeof(line) - (size_t)pos, "%s%u", i ? "," : "",
                            (unsigned)uc.mv[idx]);
          }
          bleNotifyLine(line);
          delay(20);
        }
        Serial.println("BLE NUS sent CELLS + CV0..CV5");
      }
    }
  }

  if ((now - g_last_hist_ms) >= HIST_SAMPLE_MS) {
    if (!isnan(g.soc)) histPush(g_soc_hist, g_soc_len, g_soc_head, g.soc);
    if (!isnan(g.pack_a)) histPush(g_cur_hist, g_cur_len, g_cur_head, g.pack_a);
    if (!isnan(g.bat_temp_c)) histPush(g_tmp_hist, g_tmp_len, g_tmp_head, g.bat_temp_c);
    g_last_hist_ms = now;
  }

  // Keep advertising alive if phone never connected / dropped without callback
  static uint32_t g_last_adv_ms = 0;
  if ((now - g_last_adv_ms) >= 3000) {
    g_last_adv_ms = now;
    bleEnsureAdvertising();
  }

  // If MCP failed at boot (loose CS / power glitch), keep retrying
  static uint32_t g_last_mcp_retry_ms = 0;
  if (!g.twai_ok && (now - g_last_mcp_retry_ms) >= 5000) {
    g_last_mcp_retry_ms = now;
    Serial.println("MCP periodic retry...");
    g.twai_ok = startCan();
  }

  // NUS: 1 Hz normal; ~5 Hz while SPDFAST (race timer) so APK stopwatch has denser SPD
  const uint32_t nus_period_ms = obdSpeedFast() ? 200UL : 1000UL;
  if ((now - g_last_print_ms) >= nus_period_ms) {
    g_last_print_ms = now;
    // Compact NUS line for phone chart app (MTU usually >=100 after connect)
    char ids[48] = {0};
    size_t idpos = 0;
    const uint8_t nshow = g_can.last_id_count < 6 ? g_can.last_id_count : 6;
    for (uint8_t n = 0; n < nshow; n++) {
      const uint8_t idx =
          (uint8_t)((g_can.last_id_head + RAW_ID_RING - nshow + n) % RAW_ID_RING);
      char hex[8];
      snprintf(hex, sizeof(hex), "%s%03X", idpos ? "," : "",
               (unsigned)g_can.last_ids[idx]);
      const size_t hl = strlen(hex);
      if (idpos + hl + 1 >= sizeof(ids)) break;
      memcpy(ids + idpos, hex, hl + 1);
      idpos += hl;
    }
    // Stable KEY=value tokens for APK (MTU 185). Sentinels: -1 missing, A=-999 missing.
    char ble_line[200];
    const float kw =
        (!isnan(g.pack_v) && !isnan(g.pack_a)) ? (g.pack_v * g.pack_a / 1000.0f) : NAN;
    snprintf(ble_line, sizeof(ble_line),
             "SOC=%.1f SOH=%.0f HX=%.1f AH=%.2f AHR=%.2f SPD=%.1f "
             "TMIN=%.1f TMAX=%.1f TAVG=%.1f V=%.1f A=%.1f KW=%.2f RX=%lu IDS=%s",
             isnan(g.soc) ? -1.0f : g.soc, isnan(g.soh) ? -1.0f : g.soh,
             isnan(g.hx) ? -1.0f : g.hx, isnan(g.ah) ? -1.0f : g.ah,
             isnan(g.ah_rem) ? -1.0f : g.ah_rem, isnan(g.speed_kmh) ? -1.0f : g.speed_kmh,
             isnan(g.temp_min) ? -1.0f : g.temp_min, isnan(g.temp_max) ? -1.0f : g.temp_max,
             isnan(g.temp_avg) ? -1.0f : g.temp_avg, isnan(g.pack_v) ? -1.0f : g.pack_v,
             isnan(g.pack_a) ? -999.0f : g.pack_a, isnan(kw) ? -999.0f : kw,
             (unsigned long)g_can.rx_total, ids[0] ? ids : "-");
    bleNotifyLine(ble_line);
    Serial.printf(
        "RX=%lu last=0x%03lX %uk/%s | SOC=%.1f SOH=%.0f Hx=%.1f SPD=%.1f V=%.1f A=%.1f BLE=%u\n",
        (unsigned long)g_can.rx_total, (unsigned long)g_can.last_id,
        (unsigned)g_can.bitrate_kbps, g_can.listen_only ? "LISTEN" : "NORMAL",
        isnan(g.soc) ? -1.0f : g.soc, isnan(g.soh) ? -1.0f : g.soh,
        isnan(g.hx) ? -1.0f : g.hx, isnan(g.speed_kmh) ? -1.0f : g.speed_kmh,
        isnan(g.pack_v) ? -1.0f : g.pack_v, isnan(g.pack_a) ? -999.0f : g.pack_a,
        bleConnected() ? 1u : 0u);
  }
  if ((now - g_last_ap_ms) >= 10000) {
    g_last_ap_ms = now;
#if LEAF_BLE_ONLY
    Serial.printf("BLE-only mode · connected=%u\n", bleConnected() ? 1u : 0u);
#else
    Serial.printf("AP IP=%s stations=%u\n", WiFi.softAPIP().toString().c_str(),
                  WiFi.softAPgetStationNum());
#endif
  }
}
