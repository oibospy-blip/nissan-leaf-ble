# Nissan Leaf BLE / OBD (ZE1)

**PL:** Telemetria Nissan Leaf ZE1 (2019, 40 kWh) przez ESP32-WROOM + MCP2515 (OBD/UDS) i BLE Nordic UART — aplikacja Flutter na Androida z SOC/SOH/Hx/ogniwami, temperaturami, prędkością oraz timerami 0–100 / 80–120.

**EN:** Nissan Leaf ZE1 (2019 40 kWh) OBD/UDS telemetry over ESP32-WROOM + MCP2515 BLE Nordic UART — Flutter Android dash with SOC/SOH/Hx/cells, temps, speed, 0–100 / 80–120 timers.

**Download APK:** [LEAF-BLE-1.1.1.apk (GitHub Release v1.1.1)](https://github.com/oibospy-blip/nissan-leaf-ble/releases/tag/v1.1.1)

---

## Użytkowanie (PL)

### 1. Instalacja APK (Android)

1. Pobierz **[LEAF-BLE-1.1.1.apk](https://github.com/oibospy-blip/nissan-leaf-ble/releases/download/v1.1.1/LEAF-BLE-1.1.1.apk)** z [Release v1.1.1](https://github.com/oibospy-blip/nissan-leaf-ble/releases/tag/v1.1.1).
2. Na telefonie włącz instalację z nieznanych źródeł (Unknown sources / Install unknown apps) dla przeglądarki lub menedżera plików.
3. Zainstaluj APK. W razie potrzeby odinstaluj starą aplikację **LEAF**.
4. Włącz **Bluetooth**. Przy pierwszym połączeniu zezwól na **Urządzenia w pobliżu** (Nearby devices) / lokalizację, jeśli system o to prosi.

### 2. Flash firmware WROOM (PlatformIO)

```powershell
cd wroom_mcp
pio run -e esp32dev_ble -t upload --upload-port COMx
```

Użyj środowiska `esp32dev_ble` (BLE Nordic UART, SoftAP wyłączony). Podstaw `COMx` portem USB (często CH340, np. COM13).

### 3. Piny OBD

| OBD pin | Sygnał |
|---------|--------|
| **6** | CAN-H |
| **14** | CAN-L |
| **4** | GND (wspólny z GND ESP) |

MCP2515: **3.3 V**, kwarc 8 MHz, SPI CS=5 / SCK=18 / MISO=19 / MOSI=23 / INT=4. Na żywej magistrali samochodu **jumper 120 Ω MCP zostaw OFF**.

### 4. READY + OBD poll

1. Włącz samochód w tryb **READY** (zapłon / Ready ON) — na ZE1 bramka OBD często blokuje szynę bez Ready.
2. W aplikacji uruchom **OBD poll** (tryb NORMAL @ 500 kbps do UDS).
3. Surowy nasłuch LISTEN @ 500 kbps jest bezpieczny; NORMAL tylko gdy aktywnie odpytujesz (ogniwa / SOH / Hx).

### 5. Połączenie BLE — LEAF

1. WROOM reklamuje się jako **LEAF** (Nordic UART / NUS).
2. W aplikacji: **Connect LEAF**.
3. Po sukcesie: telemetria SOC/SOH/Hx, ogniwa, temperatury, prędkość.

### 6. Timery wyścigowe 0–100 / 80–120

- **0–100:** uzbrój → start po SPD > 2 km/h (po postoju ≤ 2) → stop przy SPD ≥ 100.
- **80–120:** uzbrój → start przy SPD ≥ 80 (po SPD < 80) → stop przy SPD ≥ 120.
- Czas z dokładnością do 0,1 s; timeout ~90 s anuluje pomiar.

---

## Usage (EN)

### 1. Install the APK (Android)

1. Download **[LEAF-BLE-1.1.1.apk](https://github.com/oibospy-blip/nissan-leaf-ble/releases/download/v1.1.1/LEAF-BLE-1.1.1.apk)** from [Release v1.1.1](https://github.com/oibospy-blip/nissan-leaf-ble/releases/tag/v1.1.1).
2. Allow install from **unknown sources** / Install unknown apps for your browser or file manager.
3. Install the APK. Uninstall the old **LEAF** app first if needed.
4. Turn **Bluetooth** on. On first connect, allow **Nearby devices** (and Location if prompted).

### 2. Flash WROOM firmware (PlatformIO)

```powershell
cd wroom_mcp
pio run -e esp32dev_ble -t upload --upload-port COMx
```

Use the `esp32dev_ble` env (BLE Nordic UART, SoftAP off). Replace `COMx` with your USB serial port (often CH340, e.g. COM13).

### 3. OBD pins

| OBD pin | Signal |
|---------|--------|
| **6** | CAN-H |
| **14** | CAN-L |
| **4** | GND (common with ESP GND) |

MCP2515: **3.3 V**, 8 MHz crystal, SPI CS=5 / SCK=18 / MISO=19 / MOSI=23 / INT=4. On a live vehicle bus keep the MCP **120 Ω jumper OFF**.

### 4. READY + OBD poll

1. Put the car in **READY** (ignition / Ready ON) — on ZE1 the OBD gateway often gates the bus otherwise.
2. In the app, start **OBD poll** (NORMAL @ 500 kbps for UDS).
3. Raw LISTEN @ 500 kbps is car-safe; use NORMAL only while actively polling (cells / SOH / Hx).

### 5. BLE connect — LEAF

1. The WROOM advertises as **LEAF** (Nordic UART / NUS).
2. In the app: **Connect LEAF**.
3. On success you get SOC/SOH/Hx, cells, temps, and speed.

### 6. Race timers 0–100 / 80–120

- **0–100:** arm → start when SPD > 2 km/h (after SPD ≤ 2) → stop at SPD ≥ 100.
- **80–120:** arm → start at SPD ≥ 80 (after SPD < 80) → stop at SPD ≥ 120.
- Timing to 0.1 s; ~90 s timeout aborts the run.

---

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
| `dist/` | Local APK drops (gitignored — download from [Releases](https://github.com/oibospy-blip/nissan-leaf-ble/releases)) |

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
Prebuilt: [Release v1.1.1 — LEAF-BLE-1.1.1.apk](https://github.com/oibospy-blip/nissan-leaf-ble/releases/download/v1.1.1/LEAF-BLE-1.1.1.apk).

## Safety / secrets

- No Wi‑Fi home passwords, API tokens, or keystores are committed.
- SoftAP demo credentials live only in firmware source for the device’s own AP — change them if you expose that AP beyond a bench.
- Do not commit `dist/*.apk`, `.pio/`, `build/`, or `.dart_tool/`.
