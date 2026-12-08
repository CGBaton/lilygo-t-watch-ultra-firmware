# CGB Firmware для LilyGO T-Watch Ultra

Минималистичная кастомная прошивка в стиле **CGB** для умных часов **LilyGO T-Watch Ultra** на базе ESP32-S3.

## Поддерживаемое железо

- **MCU:** ESP32-S3 (16 MB Flash, 8 MB QSPI PSRAM, 240 MHz)
- **Дисплей:** 2.06" AMOLED CO5300, разрешение 410×502, интерфейс QSPI (80 MHz)
- **Сенсор:** CST9220 / CST92xx (I2C)
- **Питание (PMU):** AXP2101 (мониторинг батареи и управление линиями питания периферии по требованию)
- **Часы реального времени (RTC):** PCF85063A
- **Суб-ГГц радио (LoRa / FSK):** SX1262 (SPI + антенный переключатель через XL9555)
- **Виброотклик:** DRV2605 (с переходом в энергосберегающий режим standby)
- **Расширитель GPIO / хранилище:** XL9555, поддержка microSD и внутренней файловой системы LittleFS/SPIFFS

## Основные возможности

- **Циферблат CGB и анимация загрузки:** фирменная стартовая анимация, минималистичный циферблат с отображением времени, даты и заряда батареи, автоматическое засыпание экрана.
- **7 цветовых тем** (сохраняются в NVS): `MONOCHROME B&W`, `CYBER CYAN`, `MATRIX GREEN`, `CRIMSON RED`, `SOLAR AMBER`, `ULTRA VIOLET`, `ICE BLUE`.
- **Поддержка UTF-8 (русский + английский):** встроенный векторный/растровый рендер текста с кириллицей и 4-страничная экранная клавиатура (`RU`, `abc`, `ABC`, `123/символы`).
- **Меню приложений 3×3:**
  - `SETTINGS` — выбор темы, яркость, таймаут сна, виброотклик, часовой пояс, дата/время и системная информация;
  - `CALC` — калькулятор с режимами `STD`, `SCI` (тригонометрия, степени, корни, логарифмы, точные дроби) и `NUM` (НОД, делители, разложение на простые);
  - `WI-FI` — сканирование сетей, подключение с экранной клавиатуры, сохранение учётных данных в NVS и синхронизация времени по NTP;
  - `CHAT` — оффлайн-чат между часами по протоколу ESP-NOW (канал 1) с обнаружением устройств рядом, подтверждением доставки (ACK) и сохранённой историей;
  - `LORA` — приём и передача пакетов через SX1262 LoRa;
  - `RADIO` — радиоинструменты и сканер спектра на базе SX1262;
  - `NOTES` — текстовые заметки и просмотр изображений на microSD или Flash + встроенный локальный Wi-Fi веб-портал (`CGB-WATCH`, `192.168.4.1`) для загрузки заметок с телефона/ПК;
  - `ESP` — универсальный пульт управления самодельными устройствами на ESP32/ESP8266 по ESP-NOW (протокол CGB ESP-LINK v1);
  - `AI` — вопрос к нейросети через **Bluetooth LE** (телефон держит интернет; companion в [`android/cgb_ai_bt_bridge/`](android/cgb_ai_bt_bridge/), без Wi‑Fi hotspot). См. [AI_BT.md](AI_BT.md).
- **Диагностические команды по USB Serial (115200 baud):** `SETTIME YYYY MM DD HH MM SS`, `GETTIME`, `WIFISCAN`, `LORATEST`, `NOTESTEST`, `CHATTEST`, `ESPTEST`, `AITEST`.

## Android companion (BLE AI)

Исходники приложения для телефона: **[`android/cgb_ai_bt_bridge/`](android/cgb_ai_bt_bridge/README.md)**.

```bat
cd android\cgb_ai_bt_bridge
gradlew.bat assembleDebug
```

APK после сборки: `android/cgb_ai_bt_bridge/app/build/outputs/apk/debug/app-debug.apk` (артефакты и `*.apk` в git не входят).

## SDK для DIY-устройств (`esp_device_sdk/`)

Папка `esp_device_sdk/` содержит готовый header-only SDK для подключения собственных устройств на **ESP32 / ESP32-S3 / ESP32-C3 / ESP8266** (Arduino IDE и PlatformIO) к приложению **`ESP`** на часах по протоколу **ESP-NOW** (канал 1, без роутера и Wi-Fi паролей):

- `esp_device_sdk/CgbEspProto.h` — описание бинарного протокола CGB ESP-LINK v1 (пакеты ≤ 76 байт, до 16 виджетов).
- `esp_device_sdk/CgbEspDevice.h` — единый заголовочный класс `CgbEspDevice` с поддержкой виджетов (`Button`, `CircleButton`, `Toggle`, `Slider`, `Value`, `D-Pad`, `Input`) и обратных команд к часам (уведомления-тосты, виброотклик DRV2605, яркость, фонарик, смена темы, запрос заряда и времени RTC).
- `esp_device_sdk/example_universal_device.ino` — готовый пример универсального устройства для быстрого старта.

Подробности см. в [esp_device_sdk/README.md](esp_device_sdk/README.md).

## Структура проекта

```text
.
├── android/cgb_ai_bt_bridge/  # Android companion: BLE AI bridge (Gradle)
├── boards/                 # Описание платы lilygo-t-watch-ultra для PlatformIO
├── variants/               # Распиновка pins_arduino.h для LilyGO T-Watch Ultra
├── esp_device_sdk/         # SDK для подключения DIY-устройств ESP32/ESP8266
├── src/
│   ├── main.cpp            # Точка входа и Serial-диагностика
│   ├── hw/                 # Драйверы дисплея CO5300 и HardwareManager
│   ├── gfx/                # Канвас, UTF-8 шрифты и графика CGB
│   └── app/                # WatchUI, ThemeManager, BootAnimation и приложения (apps/)
├── partitions.csv          # Таблица разделов Flash (16 MB)
└── platformio.ini          # Конфигурация сборки PlatformIO
```

## Сборка и прошивка (PlatformIO)

1. Установите [PlatformIO](https://platformio.org/) (CLI или расширение для VS Code).
2. Клонируйте репозиторий:

```bash
git clone https://github.com/CGBaton/lilygo-t-watch-ultra-firmware.git
cd lilygo-t-watch-ultra-firmware
```

3. Подключите **LilyGO T-Watch Ultra** по USB-C и выполните сборку и прошивку:

```bash
pio run -t upload
```

4. (Опционально) Откройте монитор последовательного порта (115200 baud):

```bash
pio device monitor
```

> **Примечание по `build_dir`:** в `platformio.ini` указан путь `build_dir = C:\.platformio\builds\lilygo_twatch_ultra_cgb` (удобно на Windows при наличии кириллицы/пробелов в пути профиля). На Linux/macOS эту строку можно удалить или закомментировать.
