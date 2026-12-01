# Nissan Leaf BLE / OBD (ZE1)

**PL:** Telemetria Nissan Leaf ZE1 (2019, 40 kWh) przez ESP32-WROOM + MCP2515 (OBD/UDS) i BLE Nordic UART — aplikacja Flutter na Androida z SOC/SOH/Hx/ogniwami, temperaturami, prędkością oraz timerami 0–100 / 80–120.

**EN:** Nissan Leaf ZE1 (2019 40 kWh) OBD/UDS telemetry over ESP32-WROOM + MCP2515 BLE Nordic UART — Flutter Android dash with SOC/SOH/Hx/cells, temps, speed, 0–100 / 80–120 timers.

## Hardware

| Item | Notes |
|------|--------|
| MCU | ESP32-WROOM-32 |
| CAN | MCP2515 **3.3 V**, 8 MHz crystal (SPI: CS=5, SCK=18, MISO=19, MOSI=23, INT=4) |
| OBD | Pin **6** = CAN-H, **14** = CAN-L, **4** = GND (common with ESP GND) |
| Termination | Keep MCP **120 Ω jumper OFF** on a live vehicle bus |

### ZE1 gateway note

On ZE1, OBD pins 6/14 are often gated. Prefer **Ready / ignition ON**. Raw listen @ **500 kbps** is car-safe; switch to **NORMAL** only when running UDS (cell / SOH / Hx scans).

## Layout

| Path | Role |
|------|------|
| `wroom_mcp/` | Field firmware: MCP2515 + SoftAP dashboard and/or **BLE NUS** (`esp32dev_ble`) |
| `leaf_ble/` | Flutter Android app (charts, timers) |
| `bench_c3_twai_tx/` | ESP32-C3 TWAI bench simulator (Leaf-like frames + UDS replies) |
| `bench_mcp2515_tx/` | MCP2515 TX bench |
| `src/` | Older ESP32-C3 SoftAP + TWAI sniffer build (root `platformio.ini`) |
| `dist/` | Local APK drops (gitignored — build from source) |

## Flash firmware (PlatformIO)

```powershell
cd wroom_mcp
pio run -e esp32dev_ble -t upload --upload-port COMx
```

Use `esp32dev` for SoftAP+HTTP dashboard, `esp32dev_ble` for phone BLE (SoftAP off so classic BT stays on NimBLE).

## Build Android APK

```powershell
cd leaf_ble
flutter build apk --release
```

APK output: `leaf_ble/build/app/outputs/flutter-apk/app-release.apk`.

## Safety / secrets

- No Wi‑Fi home passwords, API tokens, or keystores are committed.
- SoftAP demo credentials live only in firmware source for the device’s own AP — change them if you expose that AP beyond a bench.
- Do not commit `dist/*.apk`, `.pio/`, `build/`, or `.dart_tool/`.
