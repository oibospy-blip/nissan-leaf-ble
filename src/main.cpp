/**
 * LEAF — Nissan Leaf 2019 (ZE1) EV-CAN sniffer for battery SOC / SOH
 * Board: ESP32-C3 Zero (PlatformIO: esp32-c3-devkitm-1)
 * Bus: TWAI (built-in CAN), 500 kbps listen/report
 *
 * Target bus: EV-CAN (LBC / battery). AV-CAN / CAR-CAN use different IDs.
 */

#include <Arduino.h>
#include "driver/twai.h"

// -----------------------------------------------------------------------------
// Pinout — change these to match your C3 Zero + CAN transceiver wiring
// Common default for ESP32-C3 Zero / SuperMini + SN65HVD230-style modules:
//   ESP TX  -> transceiver TXD
//   ESP RX  -> transceiver RXD
//   3V3/GND -> transceiver VCC/GND (check module voltage!)
// -----------------------------------------------------------------------------
#define CAN_TX_PIN GPIO_NUM_4
#define CAN_RX_PIN GPIO_NUM_5

#define SERIAL_BAUD 115200
#define CAN_BITRATE_KBPS 500

// Leaf EV-CAN IDs (ZE1 / 2018+). Sources: dalathegreat EV-can_ZE1.dbc, OVMS vehicle_nissanleaf.
#define CAN_ID_SOC 0x55B  // LB_SOC, 100 ms
#define CAN_ID_SOH 0x5BC  // LB_Capacity_Deterioration_Rate (+ GIDS), 100 ms
// Alternatives (not decoded as primary):
//   0x59E byte7 * 0.5  — ZE1 dashboard SOC (OVMS / community captures)
//   CAR-CAN 0x5B3: SOH = data[1] >> 1  (LeafSpy-era CAR-CAN path)

static float g_soc_pct = NAN;
static float g_soh_pct = NAN;
static bool g_soc_valid = false;
static bool g_soh_valid = false;
static uint32_t g_last_print_ms = 0;
static uint32_t g_rx_count = 0;
static uint32_t g_rx_interesting = 0;

static void printStatusLine() {
  Serial.print("SOC=");
  if (g_soc_valid) {
    Serial.printf("%.1f%%", g_soc_pct);
  } else {
    Serial.print("--.-%");
  }
  Serial.print(" SOH=");
  if (g_soh_valid) {
    Serial.printf("%.0f%%", g_soh_pct);
  } else {
    Serial.print("--%");
  }
  Serial.printf("  (rx=%lu interesting=%lu)\n",
                (unsigned long)g_rx_count,
                (unsigned long)g_rx_interesting);
}

static void decodeSoc55B(const uint8_t *d) {
  // LB_SOC: 10-bit Motorola from bit 7 — (d0<<2)|(d1>>6), scale 0.1 %
  // Ignore all-ones (0x3FF) = invalid / not ready (OVMS).
  const uint16_t raw = (uint16_t)((d[0] << 2) | (d[1] >> 6));
  if (raw == 0x3FFu) {
    return;
  }
  const float soc = raw / 10.0f;
  if (soc > 100.0f) {
    return;
  }
  g_soc_pct = soc;
  g_soc_valid = true;
}

static void decodeSoh5BC(const uint8_t *d) {
  // LB_Capacity_Deterioration_Rate / SOH: bits 33..39 → (d[4] >> 1) & 0x7F
  // OVMS uses (d[4] >> 1) & 0xF7 for AZE0; & 0x7F matches DBC 7-bit field.
  // Note: OVMS prefers BMS poll SOH on ZE1; this is the best passive EV-CAN SOH.
  const uint8_t soh = (uint8_t)((d[4] >> 1) & 0x7F);
  if (soh == 0 || soh > 100) {
    return;
  }
  g_soh_pct = (float)soh;
  g_soh_valid = true;

  // Also log GIDS (remaining capacity units) for diagnostics — first 10 bits.
  const uint16_t gids = (uint16_t)((d[0] << 2) | (d[1] >> 6));
  Serial.printf("  [0x5BC] GIDS=%u SOH_raw=%u mux_lo4=0x%X\n",
                (unsigned)gids, (unsigned)soh, (unsigned)(d[4] & 0x0F));
}

static void logFrame(const twai_message_t &msg) {
  Serial.printf("CAN id=0x%03lX dlc=%u data=",
                (unsigned long)msg.identifier, (unsigned)msg.data_length_code);
  const uint8_t n = msg.data_length_code > 8 ? 8 : msg.data_length_code;
  for (uint8_t i = 0; i < n; i++) {
    Serial.printf("%02X%s", msg.data[i], (i + 1 < n) ? " " : "");
  }
  Serial.println();
}

static bool initTwai() {
  twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT(
      CAN_TX_PIN, CAN_RX_PIN, TWAI_MODE_LISTEN_ONLY);
  // Listen-only: safe for sniffing (no ACK). Switch to TWAI_MODE_NORMAL if you
  // need to be the sole node on a bench harness that requires ACKs.
  g_config.rx_queue_len = 32;

  twai_timing_config_t t_config = TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();

  if (twai_driver_install(&g_config, &t_config, &f_config) != ESP_OK) {
    Serial.println("TWAI: driver_install failed");
    return false;
  }
  if (twai_start() != ESP_OK) {
    Serial.println("TWAI: start failed");
    return false;
  }
  Serial.printf("TWAI OK: %d kbps listen-only  TX=GPIO%d RX=GPIO%d\n",
                CAN_BITRATE_KBPS, (int)CAN_TX_PIN, (int)CAN_RX_PIN);
  return true;
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(800);
  Serial.println();
  Serial.println("LEAF ZE1 EV-CAN sniffer (SOC/SOH)");
  Serial.println("Expect EV-CAN @ 500 kbps. AV-CAN/CAR-CAN will not match these IDs.");
  Serial.printf("Watching 0x%03X (SOC) and 0x%03X (SOH/GIDS)\n", CAN_ID_SOC, CAN_ID_SOH);

  if (!initTwai()) {
    Serial.println("CAN init failed — check wiring / pins.");
  }
}

void loop() {
  twai_message_t msg;
  while (twai_receive(&msg, 0) == ESP_OK) {
    if (msg.rtr || msg.extd) {
      continue;
    }
    g_rx_count++;

    const uint32_t id = msg.identifier;
    const bool interesting = (id == CAN_ID_SOC || id == CAN_ID_SOH);
    if (interesting) {
      g_rx_interesting++;
      logFrame(msg);
      if (id == CAN_ID_SOC && msg.data_length_code >= 2) {
        decodeSoc55B(msg.data);
      } else if (id == CAN_ID_SOH && msg.data_length_code >= 5) {
        decodeSoh5BC(msg.data);
      }
      printStatusLine();
      g_last_print_ms = millis();
    }
  }

  // Heartbeat / last-known values every 2 s even if no new SOC/SOH frames
  const uint32_t now = millis();
  if (now - g_last_print_ms >= 2000) {
    printStatusLine();
    g_last_print_ms = now;
  }
}
