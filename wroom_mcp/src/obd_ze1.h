#pragma once
#include <Arduino.h>
#include "uds_cells.h"  // CanFrame / CanSendFn

// ZE1 stock-OBD diagnostic poller (gateway answers UDS while READY).
// Meter 743/763 22 0E2D → dash SOC
// LBC  79B/7BB 21 01   → pack SOC / Hx / Ah(CAC) / current
// LBC  79B/7BB 21 04   → pack temperatures
// LBC  79B/7BB 21 61   → SOH (once per enable, LeafSpy-like)
// VCM  797/79A 22 121A → vehicle speed km/h (LeafSpy/Torque ZE-VCM)

#define OBD_METER_TX 0x743
#define OBD_METER_RX 0x763
#define OBD_LBC_TX 0x79B
#define OBD_LBC_RX 0x7BB
#define OBD_VCM_TX 0x797
#define OBD_VCM_RX 0x79A

#define OBD_CYCLE_MS 5000UL      // calm LeafSpy-like full cycle
#define OBD_SPD_FAST_MS 200UL    // VCM speed-only poll while race timer armed
#define OBD_SILENT_ARM_MS 3000UL // auto-start after RX stays 0
#define OBD_TXN_TIMEOUT_MS 2500UL
#define OBD_PAYLOAD_MAX 360

struct ObdZe1Metrics {
  float dash_soc;   // 22 0E2D
  float pack_soc;   // 21 01
  float soh;        // 21 61
  float hx;         // 21 01 / 102.4
  float ah;         // 21 01 CAC (degraded full capacity Ah)
  float ah_rem;     // remaining Ah ≈ pack_soc/100 * ah
  float current_a;  // +charge / -discharge (LeafSpy/OVMS convention from 21 01)
  float speed_kmh;  // VCM 22 121A
  float temp_min;   // 21 04
  float temp_max;
  float temp_avg;
  float pack_v;     // optional: filled by host from cell sum / 21 02 trailer
  bool dash_ok;
  bool pack_ok;
  bool soh_ok;
  bool speed_ok;
  bool temp_ok;
  uint32_t updated_ms;
  const char *status;
};

void obdInit();
void obdSetSend(CanSendFn fn);
void obdSetEnabled(bool on);
bool obdEnabled();
void obdSetSpeedFast(bool on);  // VCM 22 121A only @ OBD_SPD_FAST_MS
bool obdSpeedFast();
void obdRequestNow();  // one cycle ASAP
void obdTick(uint32_t now_ms, uint32_t rx_total, bool listen_only);
void obdOnFrame(const CanFrame &msg);
bool obdBusy();
bool obdWantsNormal();  // one-shot hint: switch MCP to NORMAL for TX
const ObdZe1Metrics &obdGet();
