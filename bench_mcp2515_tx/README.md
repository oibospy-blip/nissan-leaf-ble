# Bench MCP2515 car simulator (TX)

ESP32-WROOM-32 + MCP2515 **8 MHz** @ **500 kbps** (`mcp_can`, `MCP_ANY` + `MCP_8MHZ` + `CAN_500KBPS`).

## Why mcp_can + One-Shot Mode

ACAN2515 needs a working **INT** to free TX buffers (without INT, `ok` stuck ≈17).

`mcp_can` polls TXREQ. We also set MCP2515 **OSM** (CANCTRL bit3) so TX completes **once without ACK** — `TX ok=` rises even if C3 is unplugged/LISTEN. For C3 to decode, it must be **NORMAL** (and preferably ACK).

## Pins

| MCP2515 | ESP32 |
|---------|-------|
| CS | GPIO5 |
| SCK | GPIO18 |
| MISO | GPIO19 |
| MOSI | GPIO23 |
| INT | optional (GPIO4) |
| Crystal | **8 MHz** (if 16 MHz module → change to `MCP_16MHZ`) |

## Flash

```powershell
cd C:\Users\radek\Documents\leaf\bench_mcp2515_tx
pio run -t upload --upload-port COM13
```

Serial 115200: `MCP2515 OK` then `TX ok=` should keep rising (even if `fail` also rises without ACK).

## Peer (C3)

C3 firmware bench default: **NORMAL 500k + swap=1 (TX=D5 RX=D4)** so it ACKs.
