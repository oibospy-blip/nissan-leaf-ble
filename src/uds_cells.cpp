#include "uds_cells.h"

static UdsCells g_uds = {};
static uint8_t g_payload[256];
static uint16_t g_need = 0;
static uint16_t g_got = 0;
static uint8_t g_expect_sn = 1;
static uint32_t g_txn_start_ms = 0;
static uint32_t g_last_poll_ms = 0;
static bool g_we_own_txn = false;
static bool g_auto_poll = false;  // sniffer-first: off until enabled

static bool twaiSend(uint32_t id, const uint8_t data[8]) {
  twai_message_t msg = {};
  msg.identifier = id;
  msg.extd = 0;
  msg.rtr = 0;
  msg.data_length_code = 8;
  memcpy(msg.data, data, 8);
  return twai_transmit(&msg, pdMS_TO_TICKS(50)) == ESP_OK;
}

static void setStatus(const char *s) { g_uds.status = s; }

static void finishOk() {
  uint16_t mn = 0xFFFF, mx = 0;
  uint32_t sum = 0;
  uint16_t n_ok = 0;
  for (int i = 0; i < UDS_CELL_COUNT; i++) {
    const uint16_t v = (uint16_t)((g_payload[2 + i * 2] << 8) | g_payload[3 + i * 2]);
    g_uds.mv[i] = v;
    if (v >= 500 && v < 5000) {
      if (v < mn) mn = v;
      if (v > mx) mx = v;
      sum += v;
      n_ok++;
    }
  }
  if (n_ok >= 90) {
    g_uds.min_mv = mn;
    g_uds.max_mv = mx;
    g_uds.delta_mv = (uint16_t)(mx - mn);
    g_uds.valid = true;
    g_uds.updated_ms = millis();
    setStatus("ok");
    Serial.printf("UDS cells OK min=%u max=%u dV=%u\n", mn, mx, g_uds.delta_mv);
  } else {
    setStatus("bad");
    Serial.printf("UDS cells bad (ok=%u/96)\n", n_ok);
  }
  g_uds.state = UDS_IDLE;
  g_we_own_txn = false;
  g_last_poll_ms = millis();
}

static void abortTxn(const char *why) {
  Serial.printf("UDS abort: %s\n", why);
  setStatus(why);
  g_uds.state = UDS_IDLE;
  g_we_own_txn = false;
}

static bool startTxn() {
  if (g_we_own_txn) {
    return false;
  }
  if (millis() < g_uds.foreign_until_ms) {
    g_uds.state = UDS_PAUSE_FOREIGN;
    setStatus("foreign");
    return false;
  }
  const uint8_t req[8] = {0x02, 0x21, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00};
  if (!twaiSend(UDS_TX_ID, req)) {
    setStatus("tx_fail");
    return false;
  }
  g_need = 0;
  g_got = 0;
  g_expect_sn = 1;
  g_txn_start_ms = millis();
  g_we_own_txn = true;
  g_uds.state = UDS_WAIT_FF;
  setStatus("scanning");
  Serial.println("UDS TX 79B 02 21 02");
  return true;
}

void udsInit() {
  memset(&g_uds, 0, sizeof(g_uds));
  setStatus("idle");
  g_uds.state = UDS_IDLE;
  g_auto_poll = false;
  g_last_poll_ms = millis();
  g_uds.next_poll_ms = g_last_poll_ms + UDS_POLL_MS;
}

void udsSetAutoPoll(bool enable) { g_auto_poll = enable; }

bool udsAutoPollEnabled() { return g_auto_poll; }

void udsRequestScan() {
  g_uds.oneshot_pending = true;
  if (!g_we_own_txn && millis() >= g_uds.foreign_until_ms) {
    g_last_poll_ms = 0;
  }
}

bool udsBusy() { return g_we_own_txn; }

const UdsCells &udsGet() { return g_uds; }

void udsTick(uint32_t now_ms) {
  if (g_we_own_txn && (now_ms - g_txn_start_ms) > UDS_TXN_TIMEOUT_MS) {
    abortTxn("timeout");
  }

  if (g_uds.state == UDS_PAUSE_FOREIGN) {
    if (now_ms >= g_uds.foreign_until_ms) {
      g_uds.state = UDS_IDLE;
      setStatus("idle");
    } else {
      g_uds.next_poll_ms = g_uds.foreign_until_ms;
      return;
    }
  }

  g_uds.next_poll_ms = g_last_poll_ms + UDS_POLL_MS;

  if (g_we_own_txn) {
    return;
  }

  const bool due =
      g_uds.oneshot_pending || (g_auto_poll && (now_ms - g_last_poll_ms) >= UDS_POLL_MS);
  if (due) {
    g_uds.oneshot_pending = false;
    if (!startTxn()) {
      g_last_poll_ms = now_ms;
    }
  }
}

void udsOnFrame(const twai_message_t &msg) {
  const uint32_t id = msg.identifier;
  const uint8_t *d = msg.data;
  const uint8_t n = msg.data_length_code;
  if (n < 1) {
    return;
  }

  // Foreign tester on 0x79B → pause (Battery-Emulator LeafSpy coexistence)
  if (id == UDS_TX_ID) {
    if (!g_we_own_txn) {
      g_uds.foreign_until_ms = millis() + UDS_FOREIGN_PAUSE_MS;
      g_uds.state = UDS_PAUSE_FOREIGN;
      setStatus("foreign");
      Serial.println("UDS: foreign 0x79B — pause 100s");
    }
    return;
  }

  if (id != UDS_RX_ID || !g_we_own_txn) {
    return;
  }

  const uint8_t pci = d[0] >> 4;

  if (g_uds.state == UDS_WAIT_FF && pci == 0x1) {
    // First Frame: 1L LL + up to 6 data bytes
    g_need = (uint16_t)(((d[0] & 0x0F) << 8) | d[1]);
    if (g_need < 4 || g_need > sizeof(g_payload)) {
      abortTxn("bad_len");
      return;
    }
    g_got = 0;
    for (uint8_t i = 2; i < n && g_got < g_need; i++) {
      g_payload[g_got++] = d[i];
    }
    // LeafSpy-style FC
    const uint8_t fc[8] = {0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    if (!twaiSend(UDS_TX_ID, fc)) {
      abortTxn("fc_fail");
      return;
    }
    g_expect_sn = 1;
    g_uds.state = UDS_WAIT_CF;
    g_txn_start_ms = millis();  // refresh timeout for CF burst
    return;
  }

  if (g_uds.state == UDS_WAIT_CF && pci == 0x2) {
    const uint8_t sn = d[0] & 0x0F;
    if (sn != g_expect_sn) {
      // tolerate wrap mismatch once then abort
      abortTxn("sn");
      return;
    }
    g_expect_sn = (uint8_t)((g_expect_sn + 1) & 0x0F);
    for (uint8_t i = 1; i < n && g_got < g_need; i++) {
      g_payload[g_got++] = d[i];
    }
    if (g_got >= g_need) {
      // Expect 61 02 then 96×u16 (+ optional trailing)
      if (g_payload[0] != 0x61 || g_payload[1] != 0x02) {
        abortTxn("bad_sid");
        return;
      }
      finishOk();
    }
    return;
  }

  // Unexpected PCI while in txn
  if (pci == 0x0 && g_uds.state == UDS_WAIT_FF) {
    // Single frame? group 02 is always multi-frame; ignore/abort
    abortTxn("sf");
  }
}
