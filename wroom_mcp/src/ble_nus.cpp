#include "ble_nus.h"
#include <NimBLEDevice.h>

// Nordic UART Service (NUS) - nRF Connect Nordic UART
static const char *NUS_SERVICE_UUID = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
static const char *NUS_CHAR_RX_UUID = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";
static const char *NUS_CHAR_TX_UUID = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";

static NimBLEServer *g_server = nullptr;
static NimBLECharacteristic *g_tx = nullptr;
static volatile bool g_connected = false;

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
  NimBLEDevice::init(name);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  g_server = NimBLEDevice::createServer();
  g_server->setCallbacks(new NusServerCallbacks());

  NimBLEService *svc = g_server->createService(NUS_SERVICE_UUID);
  g_tx = svc->createCharacteristic(NUS_CHAR_TX_UUID, NIMBLE_PROPERTY::NOTIFY);
  svc->createCharacteristic(NUS_CHAR_RX_UUID,
                            NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  svc->start();

  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  adv->addServiceUUID(NUS_SERVICE_UUID);
  adv->setScanResponse(true);
  adv->start();
  Serial.printf("BLE NUS advertising as \"%s\"\n", name);
}

void bleNotifyLine(const char *line) {
  if (!g_connected || !g_tx || !line) return;
  g_tx->setValue((uint8_t *)line, strlen(line));
  g_tx->notify();
}

bool bleConnected() { return g_connected; }
