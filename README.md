# LEAF

ESP32-C3 Zero (PlatformIO `esp32-c3-devkitm-1`) TWAI/CAN sniffer for **Nissan Leaf 2019 (ZE1)** battery **SOC** and **SOH** on **EV-CAN** @ **500 kbps**.

## Hardware

| Item | Notes |
|------|--------|
| MCU | ESP32-C3 Zero (USB Serial/JTAG — this PC: **COM15**) |
| Transceiver | SN65HVD230 / TJA1050 / similar 3.3 V CAN module |
| Bus | Leaf **EV-CAN** (LBC/battery). Not AV-CAN / CAR-CAN / IT-CAN. |
| Rate | 500 kbit/s (Leaf car CAN family) |

### Default pinout (easy to change)

Defined in `src/main.cpp`:

| Signal | GPIO | Wire to transceiver |
|--------|------|---------------------|
| `CAN_TX_PIN` | **GPIO4** | TXD |
| `CAN_RX_PIN` | **GPIO5** | RXD |
| 3V3 / GND | — | VCC / GND (match module rating) |

Change the `#define CAN_TX_PIN` / `CAN_RX_PIN` values if your module uses other pins.

Firmware runs TWAI in **listen-only** mode (no ACK) so it is safe on a live car bus.

## CAN IDs and formulas (ZE1 EV-CAN)

Sources: [dalathegreat `EV-can_ZE1.dbc`](https://github.com/dalathegreat/leaf_can_bus_messages), [Open Vehicles `vehicle_nissanleaf`](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3), LeafSpy-era community docs.

### SOC — `0x55B` (LB_SOC)

- 10-bit Motorola field from bit 7 (bytes 0–1).
- Formula: `raw = (data[0] << 2) | (data[1] >> 6)`; `SOC% = raw / 10.0`
- Ignore `raw == 0x3FF` (invalid).
- Resolution 0.1%. Used by LeafSpy on startup; LBC “nominal” SOC (may not hit 0%/100% due to buffers).

**Alternative (not primary):** ZE1 dashboard SOC on `0x59E` byte 7 × 0.5 (OVMS / community captures).

### SOH — `0x5BC` (LB_Capacity_Deterioration_Rate)

- Formula: `SOH% = (data[4] >> 1) & 0x7F` (DBC bits 33–39; valid 1–100).
- Same frame also carries **GIDS** (remaining capacity units): `(data[0] << 2) | (data[1] >> 6)`.
- OVMS uses a similar extract for pre-ZE1; for ZE1 it prefers BMS diagnostic poll for SOH. For **passive sniffing**, `0x5BC` is the best-attested EV-CAN SOH.

**Alternative (CAR-CAN, not EV-CAN):** `0x5B3` → `SOH = data[1] >> 1` (older LeafSpy CAR-CAN path). Only if your tap is CAR-CAN.

### Bus note (important)

| Bus | Typical content | This firmware |
|-----|-----------------|---------------|
| **EV-CAN** | LBC / battery (0x55B, 0x5BC, …) | **Required** |
| CAR-CAN / AV-CAN | Charger, locks, some cluster mirrors | Different IDs — SOC/SOH lines stay `--` |
| ZE1 OBD-II | Behind gateway; often silent when off | Prefer gateway/EV-CAN tap, not OBD alone |

If you see traffic but never `0x55B`/`0x5BC`, the module is likely on the wrong Leaf bus.

## Build / flash / monitor

```powershell
cd C:\Users\radek\Documents\leaf
pio run
pio run -t upload --upload-port COM15
pio device monitor -p COM15 -b 115200
```

Serial lines look like:

```text
SOC=72.5% SOH=94%  (rx=1234 interesting=12)
```

## Repo

Local git only (`C:\Users\radek\Documents\leaf`). No remote required for now.
