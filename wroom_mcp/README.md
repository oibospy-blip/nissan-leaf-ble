# LEAF SoftAP — WROOM + MCP2515 (8 MHz)

Same SoftAP dashboard as C3 TWAI build: **SSID LEAF / pass 12345678 → http://192.168.4.1/**

## Hardware

| | |
|--|--|
| MCU | ESP32-WROOM-32 (CH340) |
| CAN | MCP2515 **8 MHz** crystal |
| SPI | CS=5 SCK=18 MISO=19 MOSI=23 INT=4 |
| Default | **LISTEN** @ 500 kbps (car-safe) |

### Car OBD plug order

1. MCP **120 Ω jumper OFF** (vehicle bus is terminated).
2. OBD **6 = CAN-H**, **14 = CAN-L**, **4 = GND** (common with ESP GND).
3. Power WROOM (USB or 5V). SoftAP up without PC.
4. Phone → WiFi **LEAF** / **12345678** → http://192.168.4.1/
5. Ignition/Ready ON. Raw RX should climb. Use **NORMAL** only for UDS cell scan.

## Flash

```powershell
cd C:\Users\radek\Documents\leaf\wroom_mcp
pio run -t upload --upload-port COM13
```

Serial: `SoftAP SSID=LEAF` · `HTTP ready http://192.168.4.1/` · `MCP OK 500k LISTEN`
