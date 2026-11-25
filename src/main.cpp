/**
 * LEAF — ZE1 EV-CAN sniffer + SoftAP + sparse LeafSpy-style UDS cells (0x79B/0x7BB)
 * SoftAP: LEAF / 12345678 → http://192.168.4.1/
 * Broadcast: passive decode. UDS group 0x02 every 60 s (NORMAL TWAI so we can TX).
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <math.h>
#include "driver/twai.h"
#include "web_page.h"
#include "uds_cells.h"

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

struct HistPoint {
  uint32_t t_ms;
  float v;
};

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
  return g.twai_ok && g.last_can_ms != 0 && (millis() - g.last_can_ms) < CAN_OK_TIMEOUT_MS;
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
  j += g.rx;
  j += ",\"interesting\":";
  j += g.interesting;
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

static bool initTwai() {
  // NORMAL required to TX UDS; broadcast traffic is still only observed (sparse TX).
  twai_general_config_t gc =
      TWAI_GENERAL_CONFIG_DEFAULT(CAN_TX_PIN, CAN_RX_PIN, TWAI_MODE_NORMAL);
  gc.rx_queue_len = 64;
  twai_timing_config_t tc = TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t fc = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&gc, &tc, &fc) != ESP_OK) {
    Serial.println("TWAI install fail");
    return false;
  }
  if (twai_start() != ESP_OK) {
    Serial.println("TWAI start fail");
    return false;
  }
  Serial.printf("TWAI OK 500k NORMAL TX=GPIO%d RX=GPIO%d (UDS cells every %lus)\n",
                (int)CAN_TX_PIN, (int)CAN_RX_PIN, (unsigned long)(UDS_POLL_MS / 1000UL));
  return true;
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
  Serial.printf(
      "SOC=%.1f dash=%.1f SOH=%.0f V=%.1f A=%.1f kW=%.2f T=%.1f can=%s rx=%lu\n",
      isnan(g.soc) ? -1.0f : g.soc, isnan(g.dash_soc) ? -1.0f : g.dash_soc,
      isnan(g.soh) ? -1.0f : g.soh, isnan(g.pack_v) ? -1.0f : g.pack_v,
      isnan(g.pack_a) ? -1.0f : g.pack_a, isnan(g.pack_kw) ? -1.0f : g.pack_kw,
      isnan(g.bat_temp_c) ? -1.0f : g.bat_temp_c, canOk() ? "ok" : "wait",
      (unsigned long)g.rx);
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(500);
  Serial.println();
  Serial.println("LEAF ZE1 EV-CAN full sniffer + SoftAP");
  initSoftAp();
  delay(100);
  initWeb();
  g.twai_ok = initTwai();
  udsInit();
  Serial.printf("Stations=%u  open http://192.168.4.1/\n", WiFi.softAPgetStationNum());
}

void loop() {
  dnsServer.processNextRequest();
  server.handleClient();

  if (g.twai_ok) {
    twai_message_t msg;
    while (twai_receive(&msg, 0) == ESP_OK) {
      if (msg.rtr || msg.extd) {
        continue;
      }
      g.rx++;
      g.last_can_ms = millis();
      const uint32_t id = msg.identifier;
      const uint8_t *d = msg.data;
      const uint8_t n = msg.data_length_code;

      // UDS ISO-TP path (also watches foreign 0x79B)
      if (id == UDS_TX_ID || id == UDS_RX_ID) {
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

  const uint32_t now = millis();
  if (g.twai_ok) {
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
