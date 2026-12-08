# CGB ESP-LINK Device SDK (`esp_device_sdk`)

Лёгкий header-only SDK для подключения самодельных устройств на **ESP32**, **ESP32-S3**, **ESP32-C3** (Arduino-ESP32 2.x и 3.x) и **ESP8266** к часам **LilyGO T-Watch Ultra**.

Два независимых пути:

1. **ESP-NOW** → приложение **`ESP`** на часах (бинарный протокол виджетов).
2. **Wi‑Fi SoftAP + HTML** → приложение **`WI-FI`** на часах (устройство раздаёт AP `CGB-*` и отдаёт крошечную HTML-страницу управления; **без ESP-NOW и без прошивки часов под устройство**).

## Состав

- `CgbEspProto.h` — бинарный протокол CGB ESP-LINK v1.
- `CgbEspDevice.h` — класс `CgbEspDevice` (ESP-NOW виджеты).
- `example_universal_device.ino` — пример ESP-NOW.
- `CgbHtmlUi.h` — лёгкий SoftAP + WebServer helper для HTML-пути.
- `example_html_device.ino` — SoftAP `CGB-LEDTEST` + HTML toggle для GPIO LED.
- `CGB_ESP_AI_PROMPT.txt` — промпт для ИИ (ESP-NOW **и** HTML SoftAP).

## Быстрый старт (ESP-NOW)

1. Скопируйте `CgbEspProto.h` и `CgbEspDevice.h` в папку скетча.
2. `#include "CgbEspDevice.h"`, опишите виджеты, `dev.begin("NAME", "DESC", true)`, в `loop()` вызывайте `dev.loop()`.
3. На часах откройте **`ESP`** — устройство появится в списке.

## Быстрый старт (HTML SoftAP — рекомендуется для простых DIY)

1. Скопируйте `example_html_device.ino` (опционально `CgbHtmlUi.h`) и прошейте ESP.
2. Устройство поднимает SoftAP с SSID **`CGB-...`** (или `CGB_...`), IP **`192.168.4.1`**, страница `/` или `/index.html`.
3. На часах: **`WI-FI` → WIFI:ON → SCAN → tap CGB-*** — часы сами GET HTML и рисуют кнопки/тогглы/слайдеры.
4. Тап на часах → HTTP GET/POST на `data-action` / form action; устройство отвечает JSON `{id,value,text}` или новым HTML.

### Компактный CGB HTML dialect (не браузер!)

Поддерживается часами:

- `<title>` / `<h1>` — заголовок экрана
- `<button data-id data-action data-color class="circle|half|accent|toggle">`
- `<input type="checkbox|range|text" data-id data-action data-label data-color class="circle|half">`
- `<div class="value" data-id data-label>` / `<span data-id>`
- `<form method="POST" action="/api/...">` — action/method по умолчанию для детей
- маркеры страницы: `<!-- cgb-ui -->` или `<meta name="cgb-control" content="1">`
- игнор script/CSS (кроме крошечных inline-подсказок в class/data-*)
- лимит HTML ~12 KB; до 16 виджетов

Пароль SoftAP: лучше **open AP**; иначе часы пробуют `12345678`, затем экранную клавиатуру.

## Доступные виджеты (ESP-NOW)

- Кнопки / круги / тогглы / слайдеры / value / D-pad / input.
- Флаги: `WFLAG_HALF_WIDTH`, `WFLAG_ACCENT`, `WFLAG_CIRCLE`, `WFLAG_COLOR`, `WFLAG_DISABLED`.
- Обратные команды на часы: toast, haptic, torch, brightness, theme, `requestWatchInfo`.
