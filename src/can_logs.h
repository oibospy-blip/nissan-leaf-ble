#pragma once
#include <Arduino.h>

#define SCAN_SAMPLE_FRAMES 48
#define SCAN_MAX_IDS 24
#define SCAN_DEFAULT_SEC 8
#define SCAN_MAX_SEC 30
#define SCAN_MAX_FILES 24

struct ScanSampleFrame {
  uint32_t id;
  uint8_t dlc;
  uint8_t data[8];
};

struct ScanResult {
  uint32_t uptime_ms;
  uint16_t bitrate_kbps;
  bool listen_only;
  bool swap;
  uint16_t duration_s;
  uint32_t rx_count;
  uint32_t tec;
  uint32_t rec;
  uint32_t bus_errors;
  bool bus_off;
  uint32_t sample_ids[SCAN_MAX_IDS];
  uint8_t sample_id_count;
  ScanSampleFrame frames[SCAN_SAMPLE_FRAMES];
  uint8_t frame_count;
  char filename[32];
  bool ok;
};

enum ScanPhase : uint8_t {
  SCAN_IDLE = 0,
  SCAN_RUNNING,
  SCAN_SAVING,
};

struct ScanStatus {
  ScanPhase phase;
  uint16_t duration_s;
  uint16_t bitrate_kbps;
  bool listen_only;
  bool swap;
  uint32_t started_ms;
  uint32_t ends_ms;
  uint32_t rx_at_start;
  uint32_t rx_now;
  const char *status;  // idle / running / saved / error
  char last_file[32];
};

bool logsBegin();
void scanTick(uint32_t now_ms, uint32_t rx_total, uint32_t tec, uint32_t rec,
              uint32_t bus_errors, bool bus_off);
void scanRememberRestore(uint16_t br, bool listen, bool swap);
bool scanStart(uint16_t bitrate_kbps, bool listen_only, bool swap, uint16_t seconds);
void scanOnFrame(uint32_t id, uint8_t dlc, const uint8_t *data);
bool scanBusy();
const ScanStatus &scanGetStatus();
const ScanResult &scanGetLast();

typedef bool (*TwaiApplyFn)(uint16_t bitrate_kbps, bool listen_only, bool swap);
void scanSetTwaiApply(TwaiApplyFn fn);

String logsListJson();
bool logsReadFile(const String &name, String &out);
bool logsDeleteFile(const String &name);
void logsClearAll();
