#include "ble_nus.h"
#include <NimBLEDevice.h>
#include <string.h>

// Nordic UART Service (NUS) - nRF Connect Nordic UART
static const char *NUS_SERVICE_UUID = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
static const char *NUS_CHAR_RX_UUID = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";
static const char *NUS_CHAR_TX_UUID = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";

static NimBLEServer *g_server = nullptr;
static NimBLECharacteristic *g_tx = nullptr;
static NimBLECharacteristic *g_rx = nullptr;
static volatile bool g_connected = false;
static char g_name[16] = "LEAF";
static BleCommandHandler g_cmd = nullptr;

class NusRxCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c) override {
    if (!c || !g_cmd) return;
    std::string v = c->getValue();
    if (v.empty()) return;
    char buf[96];
    size_t n = v.size();
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, v.data(), n);
    buf[n] = 0;
    g_cmd(buf);
  }
};

class NusServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *) override {
    g_connected = true;
    Serial.println("BLE NUS connected");
  }
  void onDisconnect(NimBLEServer *) override {
    g_connected = false;
    Serial.println("BLE NUS disconnected - advertising");
    NimBLEDevice::startAdvertising();
  }
};

void bleBegin(const char *name) {
  if (name && name[0]) {
    strncpy(g_name, name, sizeof(g_name) - 1);
    g_name[sizeof(g_name) - 1] = 0;
  }
  NimBLEDevice::init(g_name);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  // Prefer larger ATT MTU for SOC/…/IDS line
  NimBLEDevice::setMTU(185);

  g_server = NimBLEDevice::createServer();
  g_server->setCallbacks(new NusServerCallbacks());

  NimBLEService *svc = g_server->createService(NUS_SERVICE_UUID);
  g_tx = svc->createCharacteristic(NUS_CHAR_TX_UUID, NIMBLE_PROPERTY::NOTIFY);
  g_rx = svc->createCharacteristic(NUS_CHAR_RX_UUID,
                                   NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  g_rx->setCallbacks(new NusRxCallbacks());
  svc->start();

  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  adv->addServiceUUID(NUS_SERVICE_UUID);
  adv->setName(g_name);
  adv->setScanResponse(true);
  // ~100–150 ms interval — easier for phones to find while SoftAP was fighting BT
  adv->setMinPreferred(0x06);
  adv->setMaxPreferred(0x10);
  adv->start();
  Serial.printf("BLE NUS advertising as \"%s\"\n", g_name);
}

void bleSetCommandHandler(BleCommandHandler fn) { g_cmd = fn; }

void bleEnsureAdvertising() {
  if (g_connected) return;
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  if (!adv) return;
  if (!adv->isAdvertising()) {
    adv->start();
    Serial.println("BLE NUS re-start advertising");
  }
}

void bleNotifyLine(const char *line) {
  if (!g_connected || !g_tx || !line) return;
  g_tx->setValue((uint8_t *)line, strlen(line));
  g_tx->notify();
}

bool bleConnected() { return g_connected; }
