/**
 * LEAF — ZE1 CAN sniffer + SoftAP + optional LeafSpy-style UDS cells
 * SoftAP: LEAF / 12345678 → http://192.168.4.1/
 * Default: LISTEN_ONLY @ 500 kbps, raw frame counter (any ID). UDS oneshot only in NORMAL.
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <math.h>
#include "driver/twai.h"
#include "web_page.h"
#include "uds_cells.h"
#include "can_logs.h"

// ESP32-C3 Zero / SuperMini silkscreen: D0..D10 = GPIO0..10, then 18/19/20/21.
// Default CAN: silkscreen D4 -> TX, D5 -> RX (same numbers as GPIO).
#define CAN_TX_PIN GPIO_NUM_4  // board D4
#define CAN_RX_PIN GPIO_NUM_5  // board D5
#define SERIAL_BAUD 115200

#define WIFI_AP_SSID "LEAF"
#define WIFI_AP_PASS "12345678"

#define CAN_ID_1DB 0x1DB  // current, voltage, relay, usable SOC
#define CAN_ID_1DC 0x1DC  // charge/discharge power limits
#define CAN_ID_55A 0x55A  // motor / inverter temps
#define CAN_ID_55B 0x55B  // LB_SOC
#define CAN_ID_59E 0x59E  // ZE1 dash SOC
#define CAN_ID_5BC 0x5BC  // GIDS, SOH, temp segment, power limit reason
#define CAN_ID_5C0 0x5C0  // muxed hist temp / cell V (AZE0-style; ZE1 partial)

#define HIST_CAPACITY 720
#define HIST_SAMPLE_MS 5000
#define CAN_OK_TIMEOUT_MS 5000
#define RAW_ID_RING 16

struct HistPoint {
  uint32_t t_ms;
  float v;
};

struct CanBusState {
  uint16_t bitrate_kbps = 500;
  bool listen_only = false;   // bench default NORMAL (ACK); SoftAP / Serial L → LISTEN
  bool pins_swapped = true;   // bench: TX=D5 RX=D4 (matches many SN65HVD230 wiring)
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
  uint32_t rx_missed = 0;
  uint32_t arb_lost = 0;
  bool bus_off = false;
  twai_state_t state = TWAI_STATE_STOPPED;
};

static CanBusState g_can;
static gpio_num_t g_tx_pin = CAN_TX_PIN;
static gpio_num_t g_rx_pin = CAN_RX_PIN;

static void handleCan();
static bool startTwai();
static bool applyTwaiParams(uint16_t bitrate_kbps, bool listen_only, bool swap);
static void handleScan();
static void handleLogs();
static void handleLogGet();
static void handleLogDelete();

struct Metrics {
  float soc = NAN;
  float dash_soc = NAN;
  float soh = NAN;
  uint16_t gids = 0;
  bool gids_valid = false;

  float pack_v = NAN;
  float pack_a = NAN;   // + = battery discharge (OVMS convention)
  float pack_kw = NAN;

  float p_discharge_kw = NAN;
  float p_charge_kw = NAN;
  float p_charger_kw = NAN;
  uint8_t power_limit_reason = 0xFF;

  bool relay_on = false;
  bool relay_valid = false;
  bool interlock = false;
  bool interlock_valid = false;
  uint8_t failsafe = 0;
  uint8_t relay_cut = 0;
  bool status_valid = false;

  float bat_temp_c = NAN;
  float temp_min = NAN;
  float temp_max = NAN;
  float temp_avg = NAN;
  float temp_seg_pct = NAN;

  uint16_t cell_min_mv = 0;
  uint16_t cell_max_mv = 0;
  uint16_t cell_avg_mv = 0;
  bool cell_valid = false;

  float motor_c = NAN;
  float inv_c = NAN;

  uint32_t soc_ms = 0;
  uint32_t soh_ms = 0;
  uint32_t last_can_ms = 0;
  uint32_t rx = 0;
  uint32_t interesting = 0;
  bool twai_ok = false;
};

static Metrics g;
static WebServer server(80);
static DNSServer dnsServer;
static const IPAddress AP_IP(192, 168, 4, 1);
static const IPAddress AP_GW(192, 168, 4, 1);
static const IPAddress AP_MASK(255, 255, 255, 0);
static uint32_t g_last_ap_log_ms = 0;

static HistPoint g_soc_hist[HIST_CAPACITY];
static uint16_t g_soc_len = 0, g_soc_head = 0;
static HistPoint g_cur_hist[HIST_CAPACITY];
static uint16_t g_cur_len = 0, g_cur_head = 0;
static HistPoint g_tmp_hist[HIST_CAPACITY];
static uint16_t g_tmp_len = 0, g_tmp_head = 0;
static uint32_t g_last_hist_ms = 0;
static uint32_t g_last_print_ms = 0;

static void histPush(HistPoint *buf, uint16_t &len, uint16_t &head, float v) {
  const uint16_t i = (uint16_t)((head + len) % HIST_CAPACITY);
  buf[i].t_ms = millis();
  buf[i].v = v;
  if (len < HIST_CAPACITY) {
    len++;
  } else {
    head = (uint16_t)((head + 1) % HIST_CAPACITY);
  }
}

static void histJson(String &out, const HistPoint *buf, uint16_t len, uint16_t head) {
  out += '[';
  for (uint16_t n = 0; n < len; n++) {
    const HistPoint &p = buf[(head + n) % HIST_CAPACITY];
    if (n) out += ',';
    out += "{\"t\":";
    out += p.t_ms;
    out += ",\"v\":";
    out += String(p.v, 2);
    out += '}';
  }
  out += ']';
}

static bool canOk() {
  return g.twai_ok && g_can.last_rx_ms != 0 &&
         (millis() - g_can.last_rx_ms) < CAN_OK_TIMEOUT_MS;
}

static void rawPushId(uint32_t id) {
  g_can.last_id = id;
  g_can.last_ids[g_can.last_id_head] = id;
  g_can.last_id_head = (uint8_t)((g_can.last_id_head + 1) % RAW_ID_RING);
  if (g_can.last_id_count < RAW_ID_RING) {
    g_can.last_id_count++;
  }
}

static void pollTwaiErrors() {
  if (!g_can.installed) {
    return;
  }
  twai_status_info_t st = {};
  if (twai_get_status_info(&st) != ESP_OK) {
    return;
  }
  g_can.tec = st.tx_error_counter;
  g_can.rec = st.rx_error_counter;
  g_can.bus_errors = st.bus_error_count;
  g_can.rx_missed = st.rx_missed_count;
  g_can.arb_lost = st.arb_lost_count;
  g_can.state = st.state;
  g_can.bus_off = (st.state == TWAI_STATE_BUS_OFF);
  if (g_can.bus_off) {
    twai_initiate_recovery();
  }
}

static void stopTwai() {
  if (!g_can.installed) {
    return;
  }
  twai_stop();
  twai_driver_uninstall();
  g_can.installed = false;
  g.twai_ok = false;
}

static bool startTwai() {
  stopTwai();
  g_tx_pin = g_can.pins_swapped ? CAN_RX_PIN : CAN_TX_PIN;
  g_rx_pin = g_can.pins_swapped ? CAN_TX_PIN : CAN_RX_PIN;
  const twai_mode_t mode =
      g_can.listen_only ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL;
  twai_general_config_t gc = TWAI_GENERAL_CONFIG_DEFAULT(g_tx_pin, g_rx_pin, mode);
  gc.rx_queue_len = 64;
  twai_timing_config_t tc;
  if (g_can.bitrate_kbps == 250) {
    tc = TWAI_TIMING_CONFIG_250KBITS();
  } else {
    tc = TWAI_TIMING_CONFIG_500KBITS();
  }
  twai_filter_config_t fc = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&gc, &tc, &fc) != ESP_OK) {
    Serial.println("TWAI install fail");
    return false;
  }
  if (twai_start() != ESP_OK) {
    Serial.println("TWAI start fail");
    twai_driver_uninstall();
    return false;
  }
  g_can.installed = true;
  g.twai_ok = true;
  udsSetAutoPoll(false);
  Serial.printf("TWAI OK %uk %s TX=GPIO%d(%s) RX=GPIO%d(%s) swap=%d\n",
                (unsigned)g_can.bitrate_kbps, g_can.listen_only ? "LISTEN" : "NORMAL",
                (int)g_tx_pin, g_can.pins_swapped ? "D5" : "D4", (int)g_rx_pin,
                g_can.pins_swapped ? "D4" : "D5", (int)g_can.pins_swapped);
  return true;
}

static bool applyTwaiParams(uint16_t bitrate_kbps, bool listen_only, bool swap) {
  g_can.bitrate_kbps = bitrate_kbps;
  g_can.listen_only = listen_only;
  g_can.pins_swapped = swap;
  // Reset counters for clean scan window visibility (lifetime still in logs as delta)
  g_can.rx_total = 0;
  g_can.rx_ext = 0;
  g_can.rx_rtr = 0;
  g_can.last_id_count = 0;
  g_can.last_id_head = 0;
  g_can.last_id = 0;
  g_can.last_rx_ms = 0;
  g.rx = 0;
  return startTwai();
}

static void jsonNum(String &s, const char *key, float v, int decimals, bool valid) {
  s += '"';
  s += key;
  s += "\":";
  if (!valid || isnan(v)) {
    s += "null";
  } else {
    s += String(v, decimals);
  }
}

static void jsonUInt(String &s, const char *key, uint32_t v, bool valid) {
  s += '"';
  s += key;
  s += "\":";
  if (!valid) {
    s += "null";
  } else {
    s += v;
  }
}

static void jsonBool(String &s, const char *key, bool v, bool valid) {
  s += '"';
  s += key;
  s += "\":";
  if (!valid) {
    s += "null";
  } else {
    s += v ? "true" : "false";
  }
}

static void handleStatus() {
  const uint32_t now = millis();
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
  if (g.cell_valid && g.cell_max_mv >= g.cell_min_mv) {
    jsonUInt(j, "cell_delta_mv", g.cell_max_mv - g.cell_min_mv, true);
  } else {
    j += "\"cell_delta_mv\":null";
  }
  j += ',';
  jsonNum(j, "motor_c", g.motor_c, 1, !isnan(g.motor_c));
  j += ',';
  jsonNum(j, "inv_c", g.inv_c, 1, !isnan(g.inv_c));
  j += ",\"can_ok\":";
  j += canOk() ? "true" : "false";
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
  j += "\"";
  j += ",\"last_id\":";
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
  j += ",\"cells_uds\":";
  j += udsGet().valid ? "true" : "false";
  j += ",\"uds_status\":\"";
  j += udsGet().status ? udsGet().status : "idle";
  j += "\"";
  j += ",\"status\":\"";
  j += canOk() ? "ok" : "waiting for CAN";
  j += "\"}";
  server.send(200, "application/json", j);
}

static void handleCells() {
  const UdsCells &c = udsGet();
  const uint32_t now = millis();
  String j;
  j.reserve(800);
  j = "{\"ok\":";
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
  String j;
  j.reserve(96 + (g_soc_len + g_cur_len + g_tmp_len) * 28);
  j = "{\"soc\":";
  histJson(j, g_soc_hist, g_soc_len, g_soc_head);
  j += ",\"current\":";
  histJson(j, g_cur_hist, g_cur_len, g_cur_head);
  j += ",\"temp\":";
  histJson(j, g_tmp_hist, g_tmp_len, g_tmp_head);
  j += '}';
  server.send(200, "application/json", j);
}

static void sendRedirectRoot() {
  server.sendHeader("Cache-Control", "no-cache");
  server.sendHeader("Location", String("http://") + AP_IP.toString() + "/", true);
  server.send(302, "text/plain", "Redirect");
}

static void sendPortalHtml() {
  // Stream PROGMEM in chunks — more reliable than one big write on SoftAP
  const size_t len = strlen_P(INDEX_HTML);
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
  server.setContentLength(len);
  server.send(200, "text/html; charset=utf-8", "");
  const size_t chunk = 512;
  char buf[chunk + 1];
  size_t sent = 0;
  while (sent < len) {
    const size_t n = (len - sent > chunk) ? chunk : (len - sent);
    memcpy_P(buf, INDEX_HTML + sent, n);
    buf[n] = 0;
    server.sendContent(buf);
    sent += n;
    yield();
  }
}

static void handleCaptive() {
  Serial.printf("HTTP %s %s\n", (server.method() == HTTP_GET) ? "GET" : "OTH",
                server.uri().c_str());
  sendPortalHtml();
}

static void initSoftAp() {
  // Clean AP-only bring-up (no STA, no sleep)
  WiFi.persistent(false);
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);
  delay(150);
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);

  const bool cfg_ok = WiFi.softAPConfig(AP_IP, AP_GW, AP_MASK);
  const bool ap_ok = WiFi.softAP(WIFI_AP_SSID, WIFI_AP_PASS, 1, 0, 4);
  delay(300);
  WiFi.softAPConfig(AP_IP, AP_GW, AP_MASK);
  delay(50);

  Serial.printf("SoftAP cfg=%d ap=%d SSID=%s pass=%s IP=%s\n",
                (int)cfg_ok, (int)ap_ok, WIFI_AP_SSID, WIFI_AP_PASS,
                WiFi.softAPIP().toString().c_str());

  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(53, "*", AP_IP);
  Serial.println("DNS captive * -> 192.168.4.1");
}

static void initWeb() {
  server.on("/", HTTP_ANY, []() { handleCaptive(); });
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
  server.on("/library/test/success.html", HTTP_ANY, handleCaptive);
  server.on("/ncsi.txt", HTTP_ANY, []() { server.send(200, "text/plain", "Microsoft NCSI"); });
  server.on("/connecttest.txt", HTTP_ANY,
            []() { server.send(200, "text/plain", "Microsoft Connect Test"); });
  server.on("/fwlink/", HTTP_ANY, sendRedirectRoot);
  server.on("/canonical.html", HTTP_ANY, handleCaptive);

  server.onNotFound([]() {
    Serial.printf("HTTP miss %s -> portal\n", server.uri().c_str());
    handleCaptive();
  });

  server.begin();
  Serial.println("HTTP ready http://192.168.4.1/  (/health = ok)");
}

static bool initTwai() { return startTwai(); }

static void handleCan() {
  // Query: /api/can
  // Toggles: /api/can?bitrate=250|500  /api/can?mode=listen|normal  /api/can?swap=1|0
  bool reinited = false;
  if (server.hasArg("bitrate")) {
    const int br = server.arg("bitrate").toInt();
    if (br == 250 || br == 500) {
      g_can.bitrate_kbps = (uint16_t)br;
      reinited = true;
    }
  }
  if (server.hasArg("mode")) {
    const String m = server.arg("mode");
    if (m == "listen" || m == "LISTEN") {
      g_can.listen_only = true;
      reinited = true;
    } else if (m == "normal" || m == "NORMAL") {
      g_can.listen_only = false;
      reinited = true;
    }
  }
  if (server.hasArg("swap")) {
    g_can.pins_swapped = server.arg("swap").toInt() != 0;
    reinited = true;
  }
  if (reinited) {
    startTwai();
  }
  pollTwaiErrors();

  String j = "{";
  j += "\"bitrate_kbps\":";
  j += g_can.bitrate_kbps;
  j += ",\"mode\":\"";
  j += g_can.listen_only ? "listen" : "normal";
  j += "\",\"swap\":";
  j += g_can.pins_swapped ? "true" : "false";
  j += ",\"tx_gpio\":";
  j += (int)g_tx_pin;
  j += ",\"rx_gpio\":";
  j += (int)g_rx_pin;
  j += ",\"tx_silk\":\"";
  j += g_can.pins_swapped ? "D5" : "D4";
  j += "\",\"rx_silk\":\"";
  j += g_can.pins_swapped ? "D4" : "D5";
  j += "\",\"rx_total\":";
  j += g_can.rx_total;
  j += ",\"rx_ext\":";
  j += g_can.rx_ext;
  j += ",\"rx_rtr\":";
  j += g_can.rx_rtr;
  j += ",\"last_id\":";
  j += g_can.rx_total ? String(g_can.last_id) : String("null");
  j += ",\"last_ids\":[";
  for (uint8_t n = 0; n < g_can.last_id_count; n++) {
    // oldest → newest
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
  j += ",\"rx_missed\":";
  j += g_can.rx_missed;
  j += ",\"arb_lost\":";
  j += g_can.arb_lost;
  j += ",\"bus_off\":";
  j += g_can.bus_off ? "true" : "false";
  j += ",\"state\":";
  j += (int)g_can.state;
  j += ",\"age_ms\":";
  j += g_can.last_rx_ms ? String(millis() - g_can.last_rx_ms) : String("null");
  j += ",\"can_ok\":";
  j += canOk() ? "true" : "false";
  j += ",\"note\":\"ZE1 OBD 6/14 often CAR-CAN behind gateway — Ready/ignition ON. EV-CAN preferred for SOC.\"";
  j += '}';
  server.send(200, "application/json", j);
}

static void handleScan() {
  // GET = status; POST/GET with args starts: ?bitrate=500&mode=listen&swap=0&seconds=8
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
    if (server.hasArg("bitrate")) {
      br = (uint16_t)server.arg("bitrate").toInt();
    }
    if (server.hasArg("mode")) {
      listen = server.arg("mode") != "normal";
    }
    if (server.hasArg("swap")) {
      swap = server.arg("swap").toInt() != 0;
    }
    if (server.hasArg("seconds")) {
      sec = (uint16_t)server.arg("seconds").toInt();
    }
    scanRememberRestore(g_can.bitrate_kbps, g_can.listen_only, g_can.pins_swapped);
    if (!scanStart(br, listen, swap, sec)) {
      server.send(500, "application/json", "{\"error\":\"start_failed\"}");
      return;
    }
  }
  const ScanStatus &st = scanGetStatus();
  const ScanResult &last = scanGetLast();
  String j = "{";
  j += "\"phase\":";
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
  } else {
    j += 0;
  }
  j += ",\"last_file\":\"";
  j += st.last_file;
  j += "\",\"last_rx\":";
  j += last.ok ? String(last.rx_count) : String("null");
  j += '}';
  server.send(200, "application/json", j);
}

static void handleLogs() {
  if (server.hasArg("clear")) {
    logsClearAll();
  }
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

// --- EV-CAN decoders (ZE1 DBC + OVMS / LeafSpy community) ---

static void decode1DB(const uint8_t *d) {
  // Current: 11-bit motorola signed @ bit7, 0.5 A/bit; OVMS flips sign (+ = discharge)
  int16_t cur = (int16_t)(((uint16_t)d[0] << 3) | (d[1] >> 5));
  if (cur & 0x0400) {
    cur |= 0xF800;
  }
  g.pack_a = -cur / 2.0f;

  // Voltage: 10-bit motorola @ bit23, 0.5 V/bit
  const uint16_t vraw = (uint16_t)(((uint16_t)d[2] << 2) | (d[3] >> 6));
  g.pack_v = vraw / 2.0f;
  g.pack_kw = g.pack_v * g.pack_a / 1000.0f;

  // Status bits (Intel @1+)
  g.failsafe = (d[1] & 0x07);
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
  // DBC: °C = raw/2 for inverter board (byte1), IGBT (byte2), motor (byte5)
  g.inv_c = d[1] / 2.0f;
  g.motor_c = d[5] / 2.0f;
}

static void decode55B(const uint8_t *d) {
  const uint16_t raw = (uint16_t)((d[0] << 2) | (d[1] >> 6));
  if (raw == 0x3FFu) {
    return;
  }
  const float soc = raw / 10.0f;
  if (soc > 100.0f) {
    return;
  }
  g.soc = soc;
  g.soc_ms = millis();
}

static void decode59E(const uint8_t *d) {
  // ZE1 dash SOC: byte7 * 0.5 (OVMS / community captures)
  const float dash = d[7] / 2.0f;
  if (dash > 0.0f && dash <= 100.0f) {
    g.dash_soc = dash;
  }
}

static void decode5BC(const uint8_t *d) {
  const uint16_t gids = (uint16_t)((d[0] << 2) | (d[1] >> 6));
  if (gids != 0x3FF) {
    g.gids = gids;
    g.gids_valid = true;
  }
  g.temp_seg_pct = d[3] * (5.0f / 12.0f);  // DBC 0.4166666 ≈ 5/12
  const uint8_t soh = (uint8_t)((d[4] >> 1) & 0x7F);
  if (soh >= 1 && soh <= 100) {
    g.soh = soh;
    g.soh_ms = millis();
  }
  g.power_limit_reason = (d[5] >> 5) & 0x07;
}

static void decode5C0(const uint8_t *d) {
  // AZE0/OVMS style: high mux bits → live-ish pack temp
  const uint8_t mux_hi = d[0] >> 6;
  if (mux_hi == 1 || mux_hi == 2 || mux_hi == 3) {
    const float t = d[2] / 2.0f - 40.0f;
    if (t > -39.0f && t < 85.0f) {
      g.bat_temp_c = t;
      if (mux_hi == 1) {
        g.temp_max = t;
      } else if (mux_hi == 2) {
        g.temp_avg = t;
      } else {
        g.temp_min = t;
      }
    }
  }

  // DBC ZE1 hist mux (low 3 bits): temp @ bit17, cell V @ bit42
  const uint8_t mux_lo = d[0] & 0x07;
  if (mux_lo >= 1 && mux_lo <= 3) {
    const float tdbc = ((d[2] >> 1) & 0x7F) - 40.0f;
    if (tdbc > -39.0f && tdbc < 85.0f) {
      if (mux_lo == 1) {
        g.temp_max = tdbc;
      } else if (mux_lo == 2) {
        g.temp_avg = tdbc;
      } else {
        g.temp_min = tdbc;
      }
      if (isnan(g.bat_temp_c)) {
        g.bat_temp_c = tdbc;
      }
    }
    const uint16_t cell = (uint16_t)(((d[5] >> 2) & 0x3F) * 40 + 1900);
    if (cell >= 1900 && cell <= 4380) {
      if (mux_lo == 1) {
        g.cell_max_mv = cell;
      } else if (mux_lo == 2) {
        g.cell_avg_mv = cell;
      } else {
        g.cell_min_mv = cell;
      }
      if (g.cell_min_mv && g.cell_max_mv) {
        g.cell_valid = true;
      }
    }
  }
}

static void printLine() {
  pollTwaiErrors();
  Serial.printf(
      "RX=%lu last=0x%03lX %uk/%s TEC=%lu REC=%lu bus_err=%lu off=%d | SOC=%.1f SOH=%.0f\n",
      (unsigned long)g_can.rx_total, (unsigned long)g_can.last_id,
      (unsigned)g_can.bitrate_kbps, g_can.listen_only ? "LISTEN" : "NORMAL",
      (unsigned long)g_can.tec, (unsigned long)g_can.rec, (unsigned long)g_can.bus_errors,
      (int)g_can.bus_off, isnan(g.soc) ? -1.0f : g.soc, isnan(g.soh) ? -1.0f : g.soh);
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(500);
  Serial.println();
  Serial.println("LEAF raw CAN sniffer + SoftAP (NORMAL 500k + swap=1 bench default)");
  Serial.println("Bench: TX=D5 RX=D4 | Serial: N=normal L=listen S=toggle swap");
  logsBegin();
  scanSetTwaiApply(applyTwaiParams);
  initSoftAp();
  delay(100);
  initWeb();
  udsInit();
  udsSetAutoPoll(false);
  g.twai_ok = initTwai();
  Serial.printf("Stations=%u  http://192.168.4.1/  /api/scan /api/logs\n",
                WiFi.softAPgetStationNum());
}

void loop() {
  dnsServer.processNextRequest();
  server.handleClient();

  if (g.twai_ok) {
    twai_message_t msg;
    while (twai_receive(&msg, 0) == ESP_OK) {
      g_can.rx_total++;
      g.rx = g_can.rx_total;
      g_can.last_rx_ms = millis();
      g.last_can_ms = g_can.last_rx_ms;

      if (msg.rtr) {
        g_can.rx_rtr++;
        continue;
      }
      if (msg.extd) {
        g_can.rx_ext++;
        rawPushId(msg.identifier);
        continue;
      }

      const uint32_t id = msg.identifier;
      rawPushId(id);
      const uint8_t *d = msg.data;
      const uint8_t n = msg.data_length_code;
      scanOnFrame(id, n, d);

      if (!g_can.listen_only && (id == UDS_TX_ID || id == UDS_RX_ID)) {
        udsOnFrame(msg);
      }

      switch (id) {
        case CAN_ID_1DB:
          if (n >= 4) {
            g.interesting++;
            decode1DB(d);
          }
          break;
        case CAN_ID_1DC:
          if (n >= 4) {
            g.interesting++;
            decode1DC(d);
          }
          break;
        case CAN_ID_55A:
          if (n >= 6) {
            g.interesting++;
            decode55A(d);
          }
          break;
        case CAN_ID_55B:
          if (n >= 2) {
            g.interesting++;
            decode55B(d);
          }
          break;
        case CAN_ID_59E:
          if (n >= 8) {
            g.interesting++;
            decode59E(d);
          }
          break;
        case CAN_ID_5BC:
          if (n >= 6) {
            g.interesting++;
            decode5BC(d);
          }
          break;
        case CAN_ID_5C0:
          if (n >= 6) {
            g.interesting++;
            decode5C0(d);
          }
          break;
        default:
          break;
      }
    }
  }

  // Serial force (bench): N=NORMAL L=LISTEN S=toggle TX/RX swap
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == 'N' || c == 'n') {
      applyTwaiParams(g_can.bitrate_kbps, false, g_can.pins_swapped);
      Serial.println("Serial -> NORMAL");
    } else if (c == 'L' || c == 'l') {
      applyTwaiParams(g_can.bitrate_kbps, true, g_can.pins_swapped);
      Serial.println("Serial -> LISTEN");
    } else if (c == 'S' || c == 's') {
      applyTwaiParams(g_can.bitrate_kbps, g_can.listen_only, !g_can.pins_swapped);
      Serial.printf("Serial -> swap=%d TX=%s RX=%s\n", (int)g_can.pins_swapped,
                    g_can.pins_swapped ? "D5" : "D4", g_can.pins_swapped ? "D4" : "D5");
    }
  }

  const uint32_t now = millis();
  pollTwaiErrors();
  scanTick(now, g_can.rx_total, g_can.tec, g_can.rec, g_can.bus_errors, g_can.bus_off);

  if (g.twai_ok && !g_can.listen_only && !scanBusy()) {
    // Enable gentle auto UDS only after we have seen bus traffic
    if (g_can.rx_total > 0 && !udsAutoPollEnabled()) {
      udsSetAutoPoll(true);
    }
    udsTick(now);
    const UdsCells &uc = udsGet();
    if (uc.valid) {
      g.cell_min_mv = uc.min_mv;
      g.cell_max_mv = uc.max_mv;
      g.cell_avg_mv = (uint16_t)((uc.min_mv + uc.max_mv) / 2);
      g.cell_valid = true;
    }
  }
  if ((now - g_last_hist_ms) >= HIST_SAMPLE_MS) {
    if (!isnan(g.soc)) {
      histPush(g_soc_hist, g_soc_len, g_soc_head, g.soc);
    }
    if (!isnan(g.pack_a)) {
      histPush(g_cur_hist, g_cur_len, g_cur_head, g.pack_a);
    }
    if (!isnan(g.bat_temp_c)) {
      histPush(g_tmp_hist, g_tmp_len, g_tmp_head, g.bat_temp_c);
    }
    g_last_hist_ms = now;
  }
  if (now - g_last_print_ms >= 2000) {
    printLine();
    g_last_print_ms = now;
  }
  if (now - g_last_ap_log_ms >= 10000) {
    Serial.printf("AP IP=%s stations=%u\n", WiFi.softAPIP().toString().c_str(),
                  WiFi.softAPgetStationNum());
    g_last_ap_log_ms = now;
  }
}
