# CGB ESP-LINK Device SDK (`esp_device_sdk`)

Лёгкий header-only SDK для подключения самодельных устройств на **ESP32**, **ESP32-S3**, **ESP32-C3** (Arduino-ESP32 2.x и 3.x) и **ESP8266** к приложению **`ESP`** на часах **LilyGO T-Watch Ultra** по протоколу **ESP-NOW** (канал 1).

## Состав

- `CgbEspProto.h` — описание структур и констант бинарного протокола CGB ESP-LINK v1 (без внешних зависимостей).
- `CgbEspDevice.h` — класс `CgbEspDevice` для регистрации виджетов, приёма событий с часов и отправки команд обратно на часы.
- `example_universal_device.ino` — готовый пример скетча.

## Быстрый старт

1. Скопируйте `CgbEspProto.h` и `CgbEspDevice.h` в папку со своим скетчем (Arduino IDE) или в `include/` / `src/` (PlatformIO).
2. Подключите `#include "CgbEspDevice.h"`, опишите нужные виджеты (до 16 штук) и вызовите `dev.begin("NAME", "DESC", true)`.
3. В `loop()` регулярно вызывайте `dev.loop()`.
4. Откройте приложение **`ESP`** на часах LilyGO T-Watch Ultra — устройство автоматически появится в списке доступных.

## Доступные виджеты и возможности

- **Виджеты на экране часов:** кнопки (`addButton`, `addCircleButton`), переключатели (`addToggle`, `addCircleToggle`), слайдеры (`addSlider`), карточки телеметрии (`addValue`), крестовина (`addDpad`), текстовый ввод с экранной клавиатуры (`addInput`).
- **Флаги оформления:** половинная ширина (`WFLAG_HALF_WIDTH`), акцент темы (`WFLAG_ACCENT`), круглая форма (`WFLAG_CIRCLE`), произвольный цвет RGB565 (`WFLAG_COLOR`), блокировка (`WFLAG_DISABLED`).
- **Обратные команды на часы:** уведомление-тост (`sendToast`), виброотклик DRV2605 (`vibrateWatch`), фонарик (`setWatchTorch`), яркость, смена темы и запрос телеметрии часов (`requestWatchInfo`: заряд батареи, яркость, тема и время RTC).
