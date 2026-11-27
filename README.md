# LEAF

ESP32-C3 Zero SoftAP + TWAI sniffer for **Nissan Leaf 2019 (ZE1) EV-CAN** @ **500 kbps**.

## WiFi SoftAP

| | |
|--|--|
| SSID | **LEAF** |
| Password | **12345678** |
| URL | **http://192.168.4.1/** |
| Status | `GET /api/status` (poll **1.5 s**) |
| History | `GET /api/history` (poll **5 s**, ~60 min @ 5 s samples) |

Works with **no CAN** connected: values show **—** / “waiting for CAN”, empty charts.

**Phone tip:** After joining **LEAF**, choose *Use without internet* / keep Wi‑Fi (don’t stay on cellular only). Open **http://192.168.4.1/** — captive DNS should also pop the portal.

## Hardware

| Item | Notes |
|------|--------|
| MCU | ESP32-C3 Zero — this PC **COM15** |
| CAN TX / RX | Board **D4** → transceiver TXD · Board **D5** → transceiver RXD |
| | (`GPIO4` / `GPIO5` — on this Zero, silkscreen D0–D10 = GPIO0–10) |
| Mode | Default TWAI **LISTEN_ONLY** @ **500 kbps** (raw sniffer). Toggle NORMAL for UDS. |
| Bus | Prefer **EV-CAN**. OBD **6/14** on ZE1 is often gated CAR-CAN — need Ready/ignition ON. |

### Silkscreen map (C3 Zero)

Pads labeled **D0…D10** then **18 / 19 / 20 / 21** are those GPIO numbers (not XIAO remapping).

| Wire | Board pad | GPIO in firmware |
|------|-----------|------------------|
| CAN TX (ESP → transceiver TXD) | **D4** | `GPIO_NUM_4` |
| CAN RX (transceiver RXD → ESP) | **D5** | `GPIO_NUM_5` |
| 3V3 / GND | 3V3 / GND | — |
| Leaf OBD (if used) | Pin **6** CAN-H, **14** CAN-L, **4** GND | — |

**Termination:** car bus is usually already terminated — do **not** add a second 120 Ω on the OBD tap unless the transceiver module requires it for a stub. If RX stays 0, try dashboard **Swap TX/RX** and/or **250 kbps**.

Raw API: `GET /api/can` · `?bitrate=250|500` · `?mode=listen|normal` · `?swap=1`

### Timed scans + flash logs

| | |
|--|--|
| UI | **Timed bus scans** + **Saved scan logs** on http://192.168.4.1/ |
| Start | `GET /api/scan?bitrate=500&mode=listen&swap=0&seconds=8` |
| Status | `GET /api/scan` |
| List | `GET /api/logs` |
| Download | `GET /api/log?name=scan_000001.json` (attachment) |
| Delete | `GET /api/log/delete?name=…` |

Logs live in LittleFS `/logs/` and survive reboot (up to 24 files).

## EV-CAN IDs & formulas (ZE1)

Sources: [dalathegreat EV-can_ZE1.dbc](https://github.com/dalathegreat/leaf_can_bus_messages), [OVMS vehicle_nissanleaf](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3), LeafSpy / community.

| Metric | ID | Formula |
|--------|-----|---------|
| SOC % | `0x55B` | `raw=(d0<<2)\|(d1>>6)`; `/10`; ignore `0x3FF` |
| Dash SOC % | `0x59E` | `d7 / 2` (ZE1) |
| GIDS | `0x5BC` | `(d0<<2)\|(d1>>6)` |
| SOH % | `0x5BC` | `(d4>>1)&0x7F` (1–100) |
| Dash temp segment % | `0x5BC` | `d3 * 5/12` |
| Power limit reason | `0x5BC` | `(d5>>5)&7` |
| Pack current A | `0x1DB` | 11-bit signed motorola; OVMS: `-(raw)/2` (**+ = discharge**) |
| Pack voltage V | `0x1DB` | `((d2<<2)\|(d3>>6))/2` |
| Pack power kW | derived | `V * A / 1000` |
| Main relay | `0x1DB` | `(d3>>5)&1` |
| Interlock | `0x1DB` | `(d3>>3)&1` |
| Failsafe / relay cut | `0x1DB` | `d1&7` / `(d1>>3)&3` |
| Discharge limit kW | `0x1DC` | `((d0<<2)\|(d1>>6))/4` |
| Charge limit kW | `0x1DC` | `(((d1&0x3F)<<2)\|(d2>>4))/4` |
| Charger max kW | `0x1DC` | `(((d2&0x0F)<<6)\|(d3>>2))/10` |
| Pack temp °C | `0x5C0` | AZE0/OVMS: mux `d0>>6` ∈{1,2,3}; `d2/2-40` |
| Temp min/max/avg | `0x5C0` | DBC mux `d0&7` m1/m2/m3; `((d2>>1)&0x7F)-40` |
| Cell mV min/max/avg | `0x5C0` | mux m3/m1/m2; `((d5>>2)&0x3F)*40+1900` |
| Cell Δ mV | derived | `max - min` when both seen |
| Motor / inverter °C | `0x55A` | DBC: `d5/2`, `d1/2` |

### UDS cell pairs (LeafSpy-style, gentle)

| | |
|--|--|
| TX / RX | `0x79B` / `0x7BB` |
| Request | `02 21 02` then FC `30 00 00…` |
| Result | **96** big-endian mV (40 kWh = 96s2p pairs) |
| Rate | every **60 s** (one outstanding txn); pause **100 s** if foreign `0x79B` |
| One-shot | `GET/POST /api/cells/scan` or **Scan now** on dashboard |
| API | `GET /api/cells` → `cells[]`, min/max/Δ |

TWAI runs **NORMAL** so UDS can TX; broadcast metrics stay passive (no other active polls). Per-module temps (`21 04`) not requested.

### ZE1 `0x5C0` note

AZE0 mux (`d0>>6`) is well attested for pack temp. ZE1 hist mux (`d0&7`) per DBC may differ; UI shows values when plausible. Prefer UDS for authoritative ZE1 temps/cells.

## Build / flash

```powershell
cd C:\Users\radek\Documents\leaf
pio run -t upload --upload-port COM15
pio device monitor -p COM15 -b 115200
```

Platform: `espressif32@6.8.1`, board `esp32-c3-devkitm-1`.
