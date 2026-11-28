#pragma once
#include <Arduino.h>

#define UDS_TX_ID 0x79B
#define UDS_RX_ID 0x7BB
#define UDS_CELL_COUNT 96
#define UDS_POLL_MS 60000UL
#define UDS_FOREIGN_PAUSE_MS 100000UL
#define UDS_TXN_TIMEOUT_MS 2000UL

struct CanFrame {
  uint32_t id;
  uint8_t len;
  uint8_t data[8];
  bool ext;
  bool rtr;
};

enum UdsState : uint8_t {
  UDS_IDLE = 0,
  UDS_WAIT_FF,
  UDS_WAIT_CF,
  UDS_PAUSE_FOREIGN,
};

struct UdsCells {
  uint16_t mv[UDS_CELL_COUNT];
  uint16_t min_mv;
  uint16_t max_mv;
  uint16_t delta_mv;
  bool valid;
  uint32_t updated_ms;
  UdsState state;
  const char *status;
  uint32_t next_poll_ms;
  uint32_t foreign_until_ms;
  bool oneshot_pending;
};

typedef bool (*CanSendFn)(uint32_t id, const uint8_t data[8]);

void udsInit();
void udsSetSend(CanSendFn fn);
void udsSetAutoPoll(bool enable);
void udsRequestScan();
void udsTick(uint32_t now_ms);
void udsOnFrame(const CanFrame &msg);
const UdsCells &udsGet();
bool udsBusy();
bool udsAutoPollEnabled();
