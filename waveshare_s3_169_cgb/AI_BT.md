# AI via Bluetooth (Waveshare 1.69" compact)

Same phone companion protocol as LilyGO AiApp — **APK unchanged**.

## Quick start

1. Flash this firmware (COM9 / MAC `28:84:85:55:43:58` for the known Waveshare board).
2. Install companion APK **CGB AI BT** (same as LilyGO).
3. Watch → **AI** → status **BT WAIT** (advertise `CGB-AI`).
4. Phone → Connect → **BT OK**.
5. Type question → **SEND** → answer on watch.

## BLE (Nordic UART)

| Field | Value |
|-------|-------|
| Advertise name | `CGB-AI` |
| Service | `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` |
| RX (phone→watch write) | `6E400002-B5A3-F393-E0A9-E50E24DCCA9E` |
| TX (watch→phone notify) | `6E400003-B5A3-F393-E0A9-E50E24DCCA9E` |

Lines: `Q:…\n` / `A:…\n` / `E:…\n`.

Exit AI uses **soft BLE stop** (advertise off, peers disconnect; NimBLE stack kept).

UI: 240×280 CGB style, wide 8-col keyboard, full-width answer. TORCH removed; AI on launcher grid; TIMER under Settings.
