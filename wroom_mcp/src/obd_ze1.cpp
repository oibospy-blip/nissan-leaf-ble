#include "obd_ze1.h"
#include <string.h>
#include <math.h>

enum ObdStep : uint8_t {
  OBD_STEP_IDLE = 0,
  OBD_STEP_DASH_SOC,
  OBD_STEP_LBC_01,
  OBD_STEP_LBC_04,
  OBD_STEP_VCM_SPD,
  OBD_STEP_LBC_61,
};

enum ObdTxn : uint8_t {
  OBD_TXN_IDLE = 0,
  OBD_TXN_WAIT_RESP,
  OBD_TXN_WAIT_CF,
};

static CanSendFn g_send = nullptr;
static bool g_enabled = false;
static bool g_oneshot = false;
static bool g_spd_fast = false;
static bool g_soh_done = false;
static bool g_want_normal_hint = false;
static ObdStep g_step = OBD_STEP_IDLE;
static ObdTxn g_txn = OBD_TXN_IDLE;
static uint32_t g_tx_id = 0;
static uint32_t g_rx_id = 0;
static uint32_t g_txn_start_ms = 0;
static uint32_t g_next_cycle_ms = 0;
static uint32_t g_silent_since_ms = 0;
static uint16_t g_need = 0;
static uint16_t g_got = 0;
static uint8_t g_expect_sn = 1;
static uint8_t g_payload[OBD_PAYLOAD_MAX];
static ObdZe1Metrics g_m = {};

static void setStatus(const char *s) { g_m.status = s; }

static bool canSend(uint32_t id, const uint8_t data[8]) {
  return g_send && g_send(id, data);
}

static void abortTxn(const char *why) {
  setStatus(why);
  g_txn = OBD_TXN_IDLE;
  g_step = OBD_STEP_IDLE;
  g_oneshot = false;
  g_next_cycle_ms = millis() + OBD_CYCLE_MS;  // calm backoff (no TX hammer)
}

static bool startSfRequest(uint32_t tx, uint32_t rx, const uint8_t *uds, uint8_t uds_len) {
  if (!g_send || uds_len == 0 || uds_len > 7) return false;
  uint8_t frame[8] = {};
  frame[0] = (uint8_t)uds_len;  // ISO-TP SF
  memcpy(frame + 1, uds, uds_len);
  if (!canSend(tx, frame)) return false;
  g_tx_id = tx;
  g_rx_id = rx;
  g_need = 0;
  g_got = 0;
  g_expect_sn = 1;
  g_txn_start_ms = millis();
  g_txn = OBD_TXN_WAIT_RESP;
  return true;
}

static void finishDashSoc() {
  // Strip positive response header 62 0E 2D, then byte 14 = dash SOC %
  if (g_got < 3 + 15) {
    setStatus("dash_short");
    return;
  }
  if (g_payload[0] != 0x62 || g_payload[1] != 0x0E || g_payload[2] != 0x2D) {
    setStatus("dash_hdr");
    return;
  }
  const uint8_t soc = g_payload[3 + 14];
  if (soc > 100) {
    setStatus("dash_range");
    return;
  }
  g_m.dash_soc = (float)soc;
  g_m.dash_ok = true;
  g_m.updated_ms = millis();
  setStatus("dash_ok");
  Serial.printf("OBD dash SOC=%u%%\n", (unsigned)soc);
}

static uint32_t beBytes(const uint8_t *p, uint8_t n) {
  uint32_t v = 0;
  for (uint8_t i = 0; i < n; i++) v = (v << 8) | p[i];
  return v;
}

static void finishLbc01() {
  // Strip 61 01 header, then OVMS/LeafSpy positions (ZE1 reply ~51 bytes)
  if (g_got < 2 + 38) {
    setStatus("bms_short");
    return;
  }
  if (g_payload[0] != 0x61 || g_payload[1] != 0x01) {
    setStatus("bms_hdr");
    return;
  }
  const uint8_t *d = g_payload + 2;
  const uint32_t soc_raw = beBytes(d + 31, 3);
  const float pack_soc = soc_raw / 10000.0f;
  if (pack_soc > 0.0f && pack_soc <= 120.0f) {
    g_m.pack_soc = pack_soc;
    g_m.pack_ok = true;
  }
  const uint32_t hx_raw = beBytes(d + 28, 2);
  g_m.hx = hx_raw / 102.4f;
  // OVMS ms_v_bat_cac: degraded full capacity Ah
  const uint32_t ah_raw = beBytes(d + 35, 3);
  g_m.ah = ah_raw / 10000.0f;
  if (!isnan(g_m.pack_soc) && g_m.ah > 0.0f) {
    g_m.ah_rem = g_m.pack_soc / 100.0f * g_m.ah;
  }
  // current: 4 bytes signed BE / 1024 (+ charge / - discharge)
  const uint32_t cur_u = beBytes(d + 6, 4);
  const int32_t cur = (int32_t)cur_u;
  g_m.current_a = cur / 1024.0f;
  g_m.updated_ms = millis();
  setStatus("bms_ok");
  Serial.printf("OBD pack SOC=%.2f Hx=%.1f Ah=%.2f AHr=%.2f I=%.1f\n", g_m.pack_soc, g_m.hx,
                g_m.ah, g_m.ah_rem, g_m.current_a);
}

static void finishLbc04() {
  // 61 04 — ZE0/AZE0 ~14 bytes, ZE1 ~29 bytes (OVMS PollReply_BMS_Temp)
  if (g_got < 2 + 12) {
    setStatus("temp_short");
    return;
  }
  if (g_payload[0] != 0x61 || g_payload[1] != 0x04) {
    setStatus("temp_hdr");
    return;
  }
  const uint8_t *d = g_payload + 2;
  float temps[6];
  uint8_t n = 0;
  // Integer °C at offsets 2,5,8,11 (and 12,13 when present); skip 0xFF unused
  const uint8_t offs[] = {2, 5, 8, 11, 12, 13};
  for (uint8_t i = 0; i < 6; i++) {
    if (offs[i] >= g_got - 2) break;
    const uint8_t raw = d[offs[i]];
    if (raw == 0xFF) continue;
    // Signed-ish: values > 100 are implausible pack temps
    if (raw > 80) continue;
    temps[n++] = (float)(int8_t)raw;
  }
  // Fallback: thermistor formula at 0,3,6,9 if no integers
  if (n == 0) {
    for (uint8_t i = 0; i < 4; i++) {
      const uint16_t thr = (uint16_t)beBytes(d + i * 3, 2);
      if (thr == 0xFFFF) continue;
      const float t = -0.102f * ((float)thr - 710.0f);
      if (t > -40.0f && t < 85.0f) temps[n++] = t;
    }
  }
  if (n == 0) {
    setStatus("temp_none");
    return;
  }
  float mn = temps[0], mx = temps[0], sum = 0;
  for (uint8_t i = 0; i < n; i++) {
    if (temps[i] < mn) mn = temps[i];
    if (temps[i] > mx) mx = temps[i];
    sum += temps[i];
  }
  g_m.temp_min = mn;
  g_m.temp_max = mx;
  g_m.temp_avg = sum / (float)n;
  g_m.temp_ok = true;
  g_m.updated_ms = millis();
  setStatus("temp_ok");
  Serial.printf("OBD temps min=%.1f max=%.1f avg=%.1f (n=%u)\n", mn, mx, g_m.temp_avg,
                (unsigned)n);
}

static void finishVcmSpeed() {
  // 62 12 1A + INT16 BE / 10 → km/h (Torque/LeafSpy ZE-VCM Speed precision)
  if (g_got < 3 + 2) {
    setStatus("spd_short");
    return;
  }
  if (g_payload[0] != 0x62 || g_payload[1] != 0x12 || g_payload[2] != 0x1A) {
    setStatus("spd_hdr");
    return;
  }
  const int16_t raw = (int16_t)((g_payload[3] << 8) | g_payload[4]);
  const float kmh = raw / 10.0f;
  if (kmh < -5.0f || kmh > 250.0f) {
    setStatus("spd_range");
    return;
  }
  g_m.speed_kmh = kmh < 0.0f ? 0.0f : kmh;
  g_m.speed_ok = true;
  g_m.updated_ms = millis();
  setStatus("spd_ok");
  Serial.printf("OBD speed=%.1f km/h\n", g_m.speed_kmh);
}

static void finishLbc61() {
  if (g_got < 2 + 4) {
    setStatus("soh_short");
    return;
  }
  if (g_payload[0] != 0x61 || g_payload[1] != 0x61) {
    setStatus("soh_hdr");
    return;
  }
  const uint8_t *d = g_payload + 2;
  // OVMS: soh { pos: 2, bytes: 2, div: 100 } after stripping 61 61
  const float soh = beBytes(d + 2, 2) / 100.0f;
  if (soh > 0.0f && soh <= 120.0f) {
    g_m.soh = soh;
    g_m.soh_ok = true;
    g_soh_done = true;
    g_m.updated_ms = millis();
    setStatus("soh_ok");
    Serial.printf("OBD SOH=%.2f%%\n", soh);
  } else {
    setStatus("soh_range");
  }
}

static void advanceAfterTxnOk() {
  g_txn = OBD_TXN_IDLE;
  if (g_spd_fast) {
    // Speed-only loop: finish VCM then idle until next fast tick
    if (g_step == OBD_STEP_VCM_SPD) finishVcmSpeed();
    g_step = OBD_STEP_IDLE;
    g_oneshot = false;
    g_next_cycle_ms = millis() + OBD_SPD_FAST_MS;
    setStatus(g_enabled ? "spd_fast" : "idle");
    return;
  }
  if (g_step == OBD_STEP_DASH_SOC) {
    finishDashSoc();
    g_step = OBD_STEP_LBC_01;
  } else if (g_step == OBD_STEP_LBC_01) {
    finishLbc01();
    g_step = OBD_STEP_LBC_04;
  } else if (g_step == OBD_STEP_LBC_04) {
    finishLbc04();
    g_step = OBD_STEP_VCM_SPD;
  } else if (g_step == OBD_STEP_VCM_SPD) {
    finishVcmSpeed();
    g_step = g_soh_done ? OBD_STEP_IDLE : OBD_STEP_LBC_61;
  } else if (g_step == OBD_STEP_LBC_61) {
    finishLbc61();
    g_step = OBD_STEP_IDLE;
  } else {
    g_step = OBD_STEP_IDLE;
  }
  if (g_step == OBD_STEP_IDLE) {
    g_oneshot = false;
    g_next_cycle_ms = millis() + OBD_CYCLE_MS;
    setStatus(g_enabled ? "idle_cycle" : "idle");
  }
}

static bool kickStep() {
  if (g_txn != OBD_TXN_IDLE) return false;
  bool ok = false;
  if (g_step == OBD_STEP_DASH_SOC) {
    const uint8_t req[] = {0x22, 0x0E, 0x2D};
    setStatus("dash_req");
    ok = startSfRequest(OBD_METER_TX, OBD_METER_RX, req, 3);
    if (ok) Serial.println("OBD TX 743 22 0E2D");
  } else if (g_step == OBD_STEP_LBC_01) {
    const uint8_t req[] = {0x21, 0x01};
    setStatus("bms_req");
    ok = startSfRequest(OBD_LBC_TX, OBD_LBC_RX, req, 2);
    if (ok) Serial.println("OBD TX 79B 21 01");
  } else if (g_step == OBD_STEP_LBC_04) {
    const uint8_t req[] = {0x21, 0x04};
    setStatus("temp_req");
    ok = startSfRequest(OBD_LBC_TX, OBD_LBC_RX, req, 2);
    if (ok) Serial.println("OBD TX 79B 21 04");
  } else if (g_step == OBD_STEP_VCM_SPD) {
    const uint8_t req[] = {0x22, 0x12, 0x1A};
    setStatus("spd_req");
    ok = startSfRequest(OBD_VCM_TX, OBD_VCM_RX, req, 3);
    if (ok) Serial.println("OBD TX 797 22 121A");
  } else if (g_step == OBD_STEP_LBC_61) {
    const uint8_t req[] = {0x21, 0x61};
    setStatus("soh_req");
    ok = startSfRequest(OBD_LBC_TX, OBD_LBC_RX, req, 2);
    if (ok) Serial.println("OBD TX 79B 21 61");
  }
  if (!ok) {
    Serial.println("OBD TX fail (backoff)");
    abortTxn("tx_fail");
  }
  return ok;
}

static void startCycle() {
  g_step = g_spd_fast ? OBD_STEP_VCM_SPD : OBD_STEP_DASH_SOC;
  g_txn = OBD_TXN_IDLE;
  kickStep();  // abortTxn + backoff already on fail
}

void obdInit() {
  memset(&g_m, 0, sizeof(g_m));
  g_m.dash_soc = NAN;
  g_m.pack_soc = NAN;
  g_m.soh = NAN;
  g_m.hx = NAN;
  g_m.ah = NAN;
  g_m.ah_rem = NAN;
  g_m.current_a = NAN;
  g_m.speed_kmh = NAN;
  g_m.temp_min = NAN;
  g_m.temp_max = NAN;
  g_m.temp_avg = NAN;
  g_m.pack_v = NAN;
  setStatus("idle");
  g_enabled = false;
  g_oneshot = false;
  g_spd_fast = false;
  g_soh_done = false;
  g_step = OBD_STEP_IDLE;
  g_txn = OBD_TXN_IDLE;
  g_next_cycle_ms = 0;
  g_silent_since_ms = 0;
}

void obdSetSend(CanSendFn fn) { g_send = fn; }

void obdSetEnabled(bool on) {
  g_enabled = on;
  if (on) {
    g_oneshot = true;
    g_next_cycle_ms = millis();  // allow first cycle, then OBD_CYCLE_MS spacing
    g_want_normal_hint = true;
    setStatus("armed");
    Serial.println("OBD ZE1 poll ENABLED");
  } else {
    g_oneshot = false;
    g_step = OBD_STEP_IDLE;
    g_txn = OBD_TXN_IDLE;
    setStatus("off");
    Serial.println("OBD ZE1 poll DISABLED");
  }
}

bool obdEnabled() { return g_enabled; }

void obdSetSpeedFast(bool on) {
  g_spd_fast = on;
  if (on) {
    g_enabled = true;
    g_oneshot = true;
    g_next_cycle_ms = millis();
    g_want_normal_hint = true;
    // Abort multi-step cycle so next tick starts VCM-only
    g_step = OBD_STEP_IDLE;
    g_txn = OBD_TXN_IDLE;
    setStatus("spd_fast_on");
    Serial.println("OBD SPD FAST ON (VCM ~200ms)");
  } else {
    setStatus(g_enabled ? "spd_fast_off" : "off");
    Serial.println("OBD SPD FAST OFF");
    if (g_enabled) {
      g_oneshot = true;
      g_next_cycle_ms = millis();
    }
  }
}

bool obdSpeedFast() { return g_spd_fast; }

void obdRequestNow() {
  g_enabled = true;
  g_oneshot = true;
  g_next_cycle_ms = millis();
  g_want_normal_hint = true;
  setStatus("oneshot");
  Serial.println("OBD ZE1 poll NOW");
}

bool obdBusy() { return g_txn != OBD_TXN_IDLE || g_step != OBD_STEP_IDLE; }

const ObdZe1Metrics &obdGet() { return g_m; }

void obdOnFrame(const CanFrame &msg) {
  if (g_txn == OBD_TXN_IDLE) return;
  if (msg.id != g_rx_id || msg.len < 1) return;
  const uint8_t *d = msg.data;
  const uint8_t n = msg.len;
  const uint8_t pci = d[0] >> 4;

  if (g_txn == OBD_TXN_WAIT_RESP) {
    if (pci == 0x0) {
      // Single frame: len in low nibble
      const uint8_t len = d[0] & 0x0F;
      if (len + 1 > n || len > OBD_PAYLOAD_MAX) {
        abortTxn("sf_len");
        return;
      }
      memcpy(g_payload, d + 1, len);
      g_got = len;
      g_need = len;
      advanceAfterTxnOk();
      if (g_step != OBD_STEP_IDLE) kickStep();
      return;
    }
    if (pci == 0x1) {
      g_need = (uint16_t)(((d[0] & 0x0F) << 8) | d[1]);
      if (g_need < 1 || g_need > OBD_PAYLOAD_MAX) {
        abortTxn("ff_len");
        return;
      }
      g_got = 0;
      for (uint8_t i = 2; i < n && g_got < g_need; i++) g_payload[g_got++] = d[i];
      const uint8_t fc[8] = {0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
      if (!canSend(g_tx_id, fc)) {
        abortTxn("fc_fail");
        return;
      }
      g_expect_sn = 1;
      g_txn = OBD_TXN_WAIT_CF;
      g_txn_start_ms = millis();
      return;
    }
    return;
  }

  if (g_txn == OBD_TXN_WAIT_CF && pci == 0x2) {
    const uint8_t sn = d[0] & 0x0F;
    if (sn != g_expect_sn) {
      abortTxn("sn");
      return;
    }
    g_expect_sn = (uint8_t)((g_expect_sn + 1) & 0x0F);
    for (uint8_t i = 1; i < n && g_got < g_need; i++) g_payload[g_got++] = d[i];
    if (g_got >= g_need) {
      advanceAfterTxnOk();
      if (g_step != OBD_STEP_IDLE) kickStep();
    }
  }
}

void obdTick(uint32_t now_ms, uint32_t rx_total, bool listen_only) {
  // Auto-arm when bus silent (typical ZE1 OBD gateway: no broadcast)
  if (rx_total == 0) {
    if (g_silent_since_ms == 0) g_silent_since_ms = now_ms;
    if (!g_enabled && (now_ms - g_silent_since_ms) >= OBD_SILENT_ARM_MS) {
      obdSetEnabled(true);
      setStatus("auto_silent");
      Serial.println("OBD auto-enable: RX=0 silent bus");
    }
  } else {
    g_silent_since_ms = 0;
  }

  if (!g_enabled && !g_oneshot) return;

  // Active diagnostics need NORMAL (ACK + TX)
  if (listen_only) {
    g_want_normal_hint = true;
    setStatus("need_normal");
    return;
  }

  if (g_txn != OBD_TXN_IDLE) {
    if ((now_ms - g_txn_start_ms) > OBD_TXN_TIMEOUT_MS) {
      Serial.println("OBD TX timeout (backoff)");
      abortTxn("timeout");
    }
    return;
  }

  // In-step retry only after backoff window (kickStep sets txn or aborts)
  if (g_step != OBD_STEP_IDLE) {
    if ((int32_t)(now_ms - g_next_cycle_ms) >= 0) kickStep();
    return;
  }

  if (g_oneshot || (g_enabled && (int32_t)(now_ms - g_next_cycle_ms) >= 0)) {
    startCycle();
  }
}

// Expose hint for main to flip LISTEN→NORMAL once
bool obdWantsNormal() {
  if (!g_want_normal_hint) return false;
  g_want_normal_hint = false;
  return true;
}
