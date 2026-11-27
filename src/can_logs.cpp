#include "can_logs.h"
#include <LittleFS.h>
#include <FS.h>

static ScanStatus g_st = {};
static ScanResult g_cur = {};
static ScanResult g_last = {};
static TwaiApplyFn g_apply = nullptr;
static uint16_t g_saved_br = 500;
static bool g_saved_listen = true;
static bool g_saved_swap = false;
static uint16_t g_seq = 0;
static bool g_fs_ok = false;

static bool idSeen(uint32_t id) {
  for (uint8_t i = 0; i < g_cur.sample_id_count; i++) {
    if (g_cur.sample_ids[i] == id) {
      return true;
    }
  }
  return false;
}

void scanSetTwaiApply(TwaiApplyFn fn) { g_apply = fn; }

bool logsBegin() {
  g_st.phase = SCAN_IDLE;
  g_st.status = "idle";
  g_st.last_file[0] = 0;
  g_fs_ok = LittleFS.begin(true);
  Serial.printf("LittleFS %s\n", g_fs_ok ? "OK" : "FAIL");
  if (g_fs_ok && !LittleFS.exists("/logs")) {
    LittleFS.mkdir("/logs");
  }
  return g_fs_ok;
}

bool scanBusy() { return g_st.phase != SCAN_IDLE; }

const ScanStatus &scanGetStatus() { return g_st; }
const ScanResult &scanGetLast() { return g_last; }

bool scanStart(uint16_t bitrate_kbps, bool listen_only, bool swap, uint16_t seconds) {
  if (g_st.phase != SCAN_IDLE) {
    return false;
  }
  if (seconds < 1) {
    seconds = SCAN_DEFAULT_SEC;
  }
  if (seconds > SCAN_MAX_SEC) {
    seconds = SCAN_MAX_SEC;
  }
  if (bitrate_kbps != 250 && bitrate_kbps != 500) {
    bitrate_kbps = 500;
  }

  memset(&g_cur, 0, sizeof(g_cur));
  g_cur.bitrate_kbps = bitrate_kbps;
  g_cur.listen_only = listen_only;
  g_cur.swap = swap;
  g_cur.duration_s = seconds;
  g_cur.uptime_ms = millis();

  if (g_apply && !g_apply(bitrate_kbps, listen_only, swap)) {
    g_st.status = "twai_fail";
    return false;
  }

  g_st.phase = SCAN_RUNNING;
  g_st.duration_s = seconds;
  g_st.bitrate_kbps = bitrate_kbps;
  g_st.listen_only = listen_only;
  g_st.swap = swap;
  g_st.started_ms = millis();
  g_st.ends_ms = g_st.started_ms + (uint32_t)seconds * 1000UL;
  g_st.rx_at_start = 0xFFFFFFFFu;  // filled on first tick
  g_st.rx_now = 0;
  g_st.status = "running";
  Serial.printf("SCAN start %us %uk %s swap=%d\n", seconds, bitrate_kbps,
                listen_only ? "LISTEN" : "NORMAL", (int)swap);
  return true;
}

// Main sets restore snapshot before calling scanStart
void scanRememberRestore(uint16_t br, bool listen, bool swap) {
  g_saved_br = br;
  g_saved_listen = listen;
  g_saved_swap = swap;
}

void scanOnFrame(uint32_t id, uint8_t dlc, const uint8_t *data) {
  if (g_st.phase != SCAN_RUNNING) {
    return;
  }
  if (g_cur.sample_id_count < SCAN_MAX_IDS && !idSeen(id)) {
    g_cur.sample_ids[g_cur.sample_id_count++] = id;
  }
  if (g_cur.frame_count < SCAN_SAMPLE_FRAMES) {
    ScanSampleFrame &f = g_cur.frames[g_cur.frame_count++];
    f.id = id;
    f.dlc = dlc > 8 ? 8 : dlc;
    memset(f.data, 0, 8);
    if (data) {
      memcpy(f.data, data, f.dlc);
    }
  }
}

static void pruneOldLogs() {
  if (!g_fs_ok) {
    return;
  }
  File root = LittleFS.open("/logs");
  if (!root || !root.isDirectory()) {
    return;
  }
  // Count + find oldest by name (our names are scan_NNNNNN.json monotonic-ish)
  String names[SCAN_MAX_FILES + 8];
  int n = 0;
  File f = root.openNextFile();
  while (f && n < (int)(sizeof(names) / sizeof(names[0]))) {
    if (!f.isDirectory()) {
      names[n++] = String(f.name());
    }
    f = root.openNextFile();
  }
  root.close();
  // Simple: if too many, delete first alphabetically (scan_000001 before scan_000099)
  while (n > SCAN_MAX_FILES) {
    int oldest = 0;
    for (int i = 1; i < n; i++) {
      if (names[i] < names[oldest]) {
        oldest = i;
      }
    }
    String path = names[oldest];
    if (!path.startsWith("/")) {
      path = String("/logs/") + path;
    } else if (!path.startsWith("/logs/")) {
      // LittleFS may return "/logs/foo"
    }
    if (!path.startsWith("/logs/")) {
      path = String("/logs/") + names[oldest].substring(names[oldest].lastIndexOf('/') + 1);
    }
    LittleFS.remove(path);
    names[oldest] = names[n - 1];
    n--;
  }
}

static bool saveScanFile() {
  if (!g_fs_ok) {
    g_st.status = "fs_fail";
    return false;
  }
  g_seq++;
  snprintf(g_cur.filename, sizeof(g_cur.filename), "/logs/scan_%06u.json", (unsigned)g_seq);
  File f = LittleFS.open(g_cur.filename, "w");
  if (!f) {
    g_st.status = "write_fail";
    return false;
  }
  f.print('{');
  f.printf("\"uptime_ms\":%lu,", (unsigned long)g_cur.uptime_ms);
  f.printf("\"bitrate_kbps\":%u,", (unsigned)g_cur.bitrate_kbps);
  f.printf("\"mode\":\"%s\",", g_cur.listen_only ? "listen" : "normal");
  f.printf("\"swap\":%s,", g_cur.swap ? "true" : "false");
  f.printf("\"duration_s\":%u,", (unsigned)g_cur.duration_s);
  f.printf("\"rx_count\":%lu,", (unsigned long)g_cur.rx_count);
  f.printf("\"tec\":%lu,\"rec\":%lu,\"bus_errors\":%lu,\"bus_off\":%s,",
           (unsigned long)g_cur.tec, (unsigned long)g_cur.rec,
           (unsigned long)g_cur.bus_errors, g_cur.bus_off ? "true" : "false");
  f.print("\"sample_ids\":[");
  for (uint8_t i = 0; i < g_cur.sample_id_count; i++) {
    if (i) f.print(',');
    f.printf("\"0x%03X\"", (unsigned)g_cur.sample_ids[i]);
  }
  f.print("],\"frames\":[");
  for (uint8_t i = 0; i < g_cur.frame_count; i++) {
    if (i) f.print(',');
    const ScanSampleFrame &fr = g_cur.frames[i];
    f.printf("{\"id\":\"0x%03X\",\"dlc\":%u,\"data\":\"", (unsigned)fr.id, (unsigned)fr.dlc);
    for (uint8_t b = 0; b < fr.dlc; b++) {
      if (b) f.print(' ');
      f.printf("%02X", fr.data[b]);
    }
    f.print("\"}");
  }
  f.print("]}");
  f.close();
  strncpy(g_st.last_file, g_cur.filename, sizeof(g_st.last_file) - 1);
  g_last = g_cur;
  g_last.ok = true;
  pruneOldLogs();
  g_st.status = "saved";
  Serial.printf("SCAN saved %s rx=%lu ids=%u\n", g_cur.filename, (unsigned long)g_cur.rx_count,
                (unsigned)g_cur.sample_id_count);
  return true;
}

void scanTick(uint32_t now_ms, uint32_t rx_total, uint32_t tec, uint32_t rec,
              uint32_t bus_errors, bool bus_off) {
  if (g_st.phase == SCAN_IDLE) {
    return;
  }
  if (g_st.phase == SCAN_RUNNING) {
    if (g_st.rx_at_start == 0xFFFFFFFFu) {
      g_st.rx_at_start = rx_total;
    }
    g_st.rx_now = (rx_total >= g_st.rx_at_start) ? (rx_total - g_st.rx_at_start) : 0;
    g_cur.rx_count = g_st.rx_now;
    g_cur.tec = tec;
    g_cur.rec = rec;
    g_cur.bus_errors = bus_errors;
    g_cur.bus_off = bus_off;

    if ((int32_t)(now_ms - g_st.ends_ms) >= 0) {
      g_st.phase = SCAN_SAVING;
      g_st.status = "saving";
    }
  }
  if (g_st.phase == SCAN_SAVING) {
    saveScanFile();
    if (g_apply) {
      g_apply(g_saved_br, g_saved_listen, g_saved_swap);
    }
    g_st.phase = SCAN_IDLE;
  }
}

String logsListJson() {
  String j = "{\"fs\":";
  j += g_fs_ok ? "true" : "false";
  j += ",\"files\":[";
  if (!g_fs_ok) {
    j += "]}";
    return j;
  }
  File root = LittleFS.open("/logs");
  if (!root || !root.isDirectory()) {
    j += "]}";
    return j;
  }
  bool first = true;
  File f = root.openNextFile();
  while (f) {
    if (!f.isDirectory()) {
      String name = String(f.name());
      // normalize to basename
      int slash = name.lastIndexOf('/');
      String base = (slash >= 0) ? name.substring(slash + 1) : name;
      if (!first) {
        j += ',';
      }
      first = false;
      j += "{\"name\":\"";
      j += base;
      j += "\",\"path\":\"/logs/";
      j += base;
      j += "\",\"size\":";
      j += (uint32_t)f.size();
      j += '}';
    }
    f = root.openNextFile();
  }
  root.close();
  j += "]}";
  return j;
}

bool logsReadFile(const String &name, String &out) {
  if (!g_fs_ok) {
    return false;
  }
  String base = name;
  int slash = base.lastIndexOf('/');
  if (slash >= 0) {
    base = base.substring(slash + 1);
  }
  if (base.indexOf("..") >= 0 || base.length() == 0) {
    return false;
  }
  String path = String("/logs/") + base;
  File f = LittleFS.open(path, "r");
  if (!f) {
    return false;
  }
  out = f.readString();
  f.close();
  return true;
}

bool logsDeleteFile(const String &name) {
  if (!g_fs_ok) {
    return false;
  }
  String base = name;
  int slash = base.lastIndexOf('/');
  if (slash >= 0) {
    base = base.substring(slash + 1);
  }
  return LittleFS.remove(String("/logs/") + base);
}

void logsClearAll() {
  if (!g_fs_ok) {
    return;
  }
  File root = LittleFS.open("/logs");
  if (!root) {
    return;
  }
  File f = root.openNextFile();
  while (f) {
    String name = String(f.name());
    f = root.openNextFile();
    int slash = name.lastIndexOf('/');
    String base = (slash >= 0) ? name.substring(slash + 1) : name;
    LittleFS.remove(String("/logs/") + base);
  }
  root.close();
}
