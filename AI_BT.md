# AI через Bluetooth (без Wi‑Fi hotspot)

Часы — тонкий клиент: клавиатура + экран. Интернет и VPN — на телефоне (приложение **CGB AI BT**).

## Быстрый старт

1. Прошивка уже с BLE AI (advertise `CGB-AI`).
2. Установите companion из репозитория:  
   [`android/cgb_ai_bt_bridge/`](android/cgb_ai_bt_bridge/README.md)  
   (`gradlew.bat assembleDebug` или Android Studio).
3. Часы → **AI** → статус **BT WAIT**.
4. Телефон → **Подключить** → **BT OK**.
5. Вопрос на часах → **SEND** → ответ на экране.

## BLE UUID

- Name: `CGB-AI`
- Service: `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`
- RX (write, phone→watch): `6E400002-B5A3-F393-E0A9-E50E24DCCA9E`
- TX (notify, watch→phone): `6E400003-B5A3-F393-E0A9-E50E24DCCA9E`

Строки: `Q:…\n` / `A:…\n` / `E:…\n`.

Приложение **WI-FI** (SoftAP HTML) не менялось.
