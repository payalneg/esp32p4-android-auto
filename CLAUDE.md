# Android Auto Wireless — ESP32-P4 Project

## Цель

Реализовать беспроводной Android Auto head unit на базе ESP32-P4 с дисплеем 800×480.

Проект поддерживает **два режима подключения** — выбирается через `#define CONNECTION_MODE` в `main/config.h`:

---

## Режимы подключения

### MODE A — С ESP32-WROOM (рекомендуется)
**Работает как настоящая магнитола. Без доп. приложений. Без настроек на телефоне.**

Телефон видит head unit по Classic Bluetooth → автоматически запускает AA Wireless → переходит на WiFi.
Внешний ESP32-WROOM-32 (~$3) подключается по UART и занимается только BT handshake.

```c
#define CONNECTION_MODE MODE_BT_CLASSIC
```

### MODE B — Без ESP32-WROOM (только C6 на плате)
**Требует Wireless Helper APK на телефоне (одноразовая установка).**

Телефон находит head unit по mDNS через Wireless Helper → запускает AA Wireless.
Никакого дополнительного железа. Wireless Helper — open source, бесплатный:
https://github.com/andreknieriem/wireless-helper

```c
#define CONNECTION_MODE MODE_WIRELESS_HELPER
```

| | Mode A (BT Classic) | Mode B (Wireless Helper) |
|---|---|---|
| Доп. железо | ESP32-WROOM ~$3 | Нет |
| Доп. приложение | Нет | Wireless Helper APK |
| Опыт пользователя | Как настоящая магнитола | Поставить APK один раз |
| Сложность реализации | Выше | Ниже |

---

## Железо

Целевая плата: **Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3**.

- Магазин: https://www.waveshare.com/esp32-p4-wifi6-touch-lcd-4.3.htm
- Wiki + примеры: https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-4.3
- Локальная копия примеров (для оффлайн-сравнения): `research/_sources/waveshare_p4_4_3/`
  - BSP, который мы взяли в `components/esp32_p4_wifi6_touch_lcd_4_3/`,
    скопирован из `examples/esp-idf/07_Displaycolorbar/components/`
  - Полезные демо: `08_lvgl_demo_v9` (LVGL UI), `09_video_lcd_display`,
    `10_mp4_player`, `11_esp_brookesia_phone`

| Компонент | Чип | Роль | Mode A | Mode B |
|---|---|---|---|---|
| Основная плата | ESP32-P4 | Главный процессор | ✅ | ✅ |
| На плате | ESP32-C6 | WiFi транспорт | ✅ | ✅ |
| Дисплей | 800×480 ST7701 MIPI-DSI + GT911 touch | Вывод видео | ✅ | ✅ |
| Внешний модуль | ESP32-WROOM-32 | Classic BT handshake | ✅ | ❌ |

### Подключение ESP32-WROOM (только Mode A)

```
ESP32-WROOM TX  →  ESP32-P4 GPIO (UART RX)
ESP32-WROOM RX  →  ESP32-P4 GPIO (UART TX)
ESP32-WROOM GND →  GND
ESP32-WROOM 3V3 →  3V3
```

---

## Архитектура

### Mode A — Classic BT

```
[Android телефон]
      |
      | 1. Classic BT (HFP handshake + WiFi credentials)
      |
[ESP32-WROOM] ──UART──> [ESP32-P4]
                              |
                    2. [ESP32-C6] (WiFi 6)
                              |
                    3. TCP + TLS (AA Wireless protocol)
                              |
                    4. H.264 decode → дисплей 800×480
```

### Mode B — Wireless Helper

```
[Android телефон]
      |
      | 1. Wireless Helper APK находит head unit по mDNS
      |
      | 2. TCP + TLS (AA Wireless protocol)
      |
                    [ESP32-C6] (WiFi 6)
                              |
                    [ESP32-P4]
                              |
                    H.264 decode → дисплей 800×480
```

---

## Стек технологий

- **Фреймворк:** ESP-IDF (последняя стабильная)
- **H.264 декодер:** компонент `esp_h264` от Espressif
- **TLS:** mbedTLS (встроен в ESP-IDF)
- **Protobuf:** nanopb (встроен в ESP-IDF)
- **mDNS:** компонент `mdns` (встроен в ESP-IDF)
- **BT стек:** Classic BT + HFP на ESP32-WROOM через esp-idf bluetooth classic
- **UI:** LVGL поверх декодированных фреймов

---

## Компоненты для реализации

### config.h — выбор режима

```c
// main/config.h
#define MODE_BT_CLASSIC       1
#define MODE_WIRELESS_HELPER  2

// Выбрать один:
#define CONNECTION_MODE MODE_BT_CLASSIC
// #define CONNECTION_MODE MODE_WIRELESS_HELPER
```

---

### 1. Прошивка ESP32-WROOM — BT агент (только Mode A)

Задача: принять BT соединение от телефона, выполнить AA handshake, передать WiFi параметры по UART на P4.

```
Файлы:
  bt_agent/
    main/
      bt_hfp.c       — HFP профиль, обнаружение телефона
      wifi_bridge.c  — передача WiFi credentials по UART
      main.c
    CMakeLists.txt
    sdkconfig.defaults
```

Используемые API ESP-IDF:
- `esp_bt_controller_init()`
- `esp_bluedroid_init()`
- `esp_hf_client_register_callback()`
- UART: `uart_driver_install()`, `uart_write_bytes()`

---

### 2. Прошивка ESP32-P4 — главный процессор

#### 2a. WiFi менеджер (через ESP32-C6, оба режима)

```c
// ESP-Hosted SDIO транспорт к C6
// Mode A: получить WiFi credentials от WROOM по UART, подключиться к сети телефона
// Mode B: подключиться к известной WiFi сети (или поднять AP)
// Поднять TCP сервер на порту 5277 (стандарт AA Wireless)
```

#### 2b. mDNS анонс (оба режима)

```c
mdns_init();
mdns_hostname_set("android-auto");
mdns_service_add(NULL, "_androidauto", "_tcp", 5277, NULL, 0);
// Mode A: телефон находит сам после BT handshake
// Mode B: Wireless Helper находит по этому анонсу
```

#### 2c. Инициализация подключения (зависит от режима)

```c
#if CONNECTION_MODE == MODE_BT_CLASSIC
    // Ждать UART сообщение от ESP32-WROOM с WiFi credentials
    // Подключиться к сети телефона
    // Запустить mDNS + TCP сервер
#elif CONNECTION_MODE == MODE_WIRELESS_HELPER
    // Подключиться к WiFi (сохранённые credentials или WiFiManager)
    // Запустить mDNS + TCP сервер
    // Wireless Helper APK на телефоне найдёт по mDNS и запустит AA
#endif
```

#### 2d. AA Protocol stack (порт aasdk на ESP-IDF, оба режима)

Заменить Linux-зависимости:

| Оригинал (aasdk) | ESP-IDF замена |
|---|---|
| Boost.Asio | FreeRTOS tasks + lwIP sockets |
| Boost.Log | ESP_LOG |
| libusb | не нужен (WiFi) |
| OpenSSL | mbedTLS |
| protobuf | nanopb |

Структура протокола:
```
aa_protocol/
  transport/    — TCP соединение, frame parsing
  ssl/          — TLS handshake через mbedTLS
  channel/      — Video, Audio, Input, Sensor каналы
  messenger/    — protobuf encode/decode через nanopb
```

#### 2d. H.264 декодер

```c
// Использовать esp_h264 компонент
// Входной буфер: H.264 NAL units из AA Video канала
// Выходной буфер: RGB565 фреймы для дисплея
// Целевое разрешение: 640×480 @ 31fps (задокументировано Espressif)
// Апскейл до 800×480 через Pixel Processing Accelerator ESP32-P4
```

#### 2e. Вывод на дисплей

```c
// RGB/SPI интерфейс к дисплею 800×480
// Double buffering через DMA
// LVGL как UI слой поверх AA видео
// Touch события → AA InputChannel → телефон
```

---

## Порядок реализации

### Mode A (с ESP32-WROOM)

```
Этап 1  ESP32-WROOM BT агент
        └── HFP подключение к телефону
        └── Передача WiFi credentials по UART
        └── Тест: телефон видит head unit по BT

Этап 2  ESP32-P4 WiFi + TCP сервер
        └── Получение credentials от WROOM по UART
        └── Подключение к сети телефона
        └── TCP сервер на порту 5277
        └── mDNS анонс

Этап 3–7  (общие с Mode B, см. ниже)
```

### Mode B (Wireless Helper, без доп. железа)

```
Этап 1  ESP32-P4 WiFi + TCP сервер
        └── Подключение к WiFi (сохранённые credentials)
        └── TCP сервер на порту 5277
        └── mDNS анонс _androidauto._tcp
        └── Тест: Wireless Helper на телефоне находит устройство

Этап 2–6  (общие, см. ниже)
```

### Общие этапы (оба режима)

```
Этап TLS  TLS handshake
          └── mbedTLS сервер
          └── AA SSL сертификаты (самоподписанные)
          └── Тест: телефон завершает TLS

Этап AA   AA протокол — базовые каналы
          └── nanopb .proto файлы из aasdk
          └── Version negotiation
          └── Service Discovery
          └── Тест: AA запускается на телефоне

Этап VID  Video канал
          └── H.264 через esp_h264
          └── Вывод на дисплей
          └── Тест: видео идёт на экран

Этап IN   Input канал
          └── Touch → AA TouchEvent protobuf
          └── Тест: тач работает в AA интерфейсе

Этап AUD  Audio канал
          └── AAC декодинг
          └── I2S вывод на динамик
```

---

## Ключевые репозитории для изучения

- https://github.com/f1xpl/aasdk — оригинальный AA протокол стек (Linux)
- https://github.com/f1xpl/openauto — AA head unit на RPi (Linux)
- https://github.com/andreknieriem/headunit-revived — WiFi/wireless режимы
- https://github.com/espressif/esp-idf/tree/master/examples/bluetooth/classic_bt — BT Classic примеры
- https://github.com/espressif/esp-h264 — H.264 декодер для P4

---

## Важные нюансы

1. **BT Classic только на ESP32-WROOM** — ESP32-C6 и ESP32-P4 Classic BT не имеют
2. **H.264 декодинг SW** — esp_h264 работает программно на P4, аппаратного декодера нет, но 640×480@31fps достаточно для AA
3. **AA Wireless версия 16.4+** — есть баги с некоторыми режимами подключения, тестировать на актуальном телефоне
4. **nanopb .proto файлы** — брать из aasdk репозитория, регенерировать под nanopb
5. **ESP-Hosted** — ESP32-P4 общается с ESP32-C6 по SDIO, не по UART

---

## Команды для старта

```bash
# Установить ESP-IDF
git clone --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32,esp32p4
. ./export.sh

# Сборка и прошивка
idf.py build
idf.py -p <PORT> flash monitor
```

## Связь с контроллером: CAN или Bluetooth

Прошивка говорит с VESC по одному из двух транспортов; выбор — на экране
Settings → **VESC link**, применяется сразу (без перезагрузки) и хранится в NVS
(`vesc_cfg/link_ble`).

- **CAN** (по умолчанию) — как раньше, TWAI-шина, `comm_can.c`.
- **BLE** — головное устройство работает GATT-централом и подключается к
  **VESC Express** по Nordic UART Service, ровно как VESC Tool. Провода CAN не
  нужны. Адаптер выбирается сканированием на экране VESC link, адрес лежит в
  отдельном NVS-неймспейсе `vescble` (переживает Reset настроек).

Граница «протокол / транспорт» — `components/vesc_can/vesc_link.{c,h}`:
все потребители (RT-данные, LISP-панель, PAS, загрузчик LISP, конфигуратор,
NUS-мост для телефона) зовут `vesc_link_send[_sync]()`, а приём с обоих
транспортов сходится в единственный `vesc_packet_dispatch()` в `main.c`.

Что стоит знать про BLE-ветку:

- **`COMM_FORWARD_CAN`.** VESC Express сам сидит на CAN рядом с контроллером,
  поэтому payload заворачивается в `[34][Target VESC ID]` — это и есть «scan
  CAN bus» из VESC Tool. Выключается свитчем «Controller is behind the
  adapter», если адаптер сам является целью.
- **Два таска** (`main/vesc_ble_link.c`): `vesc_ble_tx` держит «один запрос в
  полёте» и ждёт ответ, `vesc_ble_rx` разбирает пакеты. Ждать ответа на
  NimBLE host task нельзя — ответ приходит на него же, будет дедлок; поэтому
  `vesc_link_send()` только кладёт в очередь.
- **Корреляция ответов** — только по порядку прихода, поэтому асинхронный
  `COMM_LISP_PRINT` / `COMM_PRINT` намеренно не засчитывается как ответ.
- **Тайминги** (`components/vesc_can/Kconfig`): `VESC_BLE_SYNC_TIMEOUT_MS`
  (300), `VESC_BLE_INTERVAL_PCT` (200 — все периодические опросы вдвое реже),
  `VESC_BLE_CONN_ITVL_MS` (15). Один round-trip = два интервала соединения.
- **LISP-скрипт.** В запросах панели поле `reply_can_id` при BLE равно **255**
  (широковещательный CAN-адрес, занять его некому), и скрипт отвечает
  `(send-data pbuf)` — на тот интерфейс, откуда пришёл запрос. Правка есть в
  `lisp/main.lisp` и `lisp/main.ru.lisp`; со старым скриптом на контроллере по
  BLE не будет выдвижной панели и cruise/profile на дашборде.
- **Чего нет по BLE:** головное устройство не видно в CAN-скане VESC Tool (нас
  нет на шине), а температуры второй головы вместо широковещательных `STATUS_4`
  опрашиваются раз в секунду (`vesc_head2_poll_loop`).
- **Бюджет BLE — два потолка, и они должны совпадать.** Хост
  (`CONFIG_BT_NIMBLE_MAX_CONNECTIONS=6`) — это 2 периферийных (телефон и VESC
  Tool) + 4 центральных (каденс, скорость, адаптер, JK-BMS); `ARB_MAX_SLOTS 4`
  в `main/ble_central_arb.c` (пятый клиент не зарегистрируется). Но контроллер
  живёт **на C6**, и у него свой потолок — `CONFIG_BT_LE_MAX_CONNECTIONS` в
  `tools/c6_slave_fw/sdkconfig.defaults.esp32c6`; дефолт контроллер-онли
  сборки — **3**, и тогда четвёртое соединение отбивает радио, а не хост.
  Симптом ровно такой: «то аккумулятор не подключился, то навигатора нет
  связи» — кто первый занял три слота, тот и живёт. Оба числа держать
  равными. Арбитр при этом всегда оставляет один объект телефону
  (`ARB_PERIPH_RESERVE`), потому что сенсор он переспросит, а телефон — нет.
  VESC Express держит только одно соединение: если к нему подключён VESC Tool
  с телефона, дисплей к контроллеру не подключится.
- **Пересборка C6 меняет конфигурацию, но не версию** esp_hosted, поэтому
  `main/c6_ota.c` сравнивает ещё и **тег конфигурации** (`C6_CFG_TAG`, NVS
  `c6ota/cfg`): при изменении конфигурации блоба тег надо поднять — каждая
  плата перепрошьёт C6 один раз и дальше пропустит. `CONFIG_C6_OTA_FORCE`
  для этого не годится: он шьёт при каждой загрузке.

## Поддержка нескольких девайсов (мульти-борд)

Прошивка собирается под несколько плат, и **не все на одном чипе**: две
головные ESP32-P4 (с Android Auto) и одна ESP32-S3 (только VESC-дашборд).
Обычный `idf.py build` собирает под **Waveshare 4.3"** (дефолт, обратная
совместимость). Для выбора платы есть `scripts/build_board.sh <board>
<аргументы idf.py>`:

```bash
scripts/build_board.sh                                   # собрать ВСЕ платы (или `all`)
scripts/build_board.sh waveshare flash monitor
scripts/build_board.sh jc4880 -p <PORT> flash monitor   # Guition JC4880P443C, 16 МБ флеш
scripts/build_board.sh jc4880-rev3 -p <PORT> flash monitor # то же на P4 v3.x / v3.2
scripts/build_board.sh s3touch4 -p <PORT> flash monitor # Waveshare ESP32-S3-Touch-LCD-4, 480x480
```

Механизм:
- **Kconfig `choice BOARD_MODEL`** (`main/Kconfig.projbuild`):
  `CONFIG_BOARD_WAVESHARE_43` (дефолт) / `CONFIG_BOARD_JC4880P443C` /
  `CONFIG_BOARD_S3_TOUCH_LCD_4`. Каждый вариант привязан к своему чипу
  (`depends on IDF_TARGET_*`). Глобален → читается в BSP, `main/bt_link.h`,
  `main/touch_input.c`, `main/display_init.c`.
- **`build_board.sh`** собирает в отдельную `build_<board>/` и накладывает
  оверлей: `SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.<board>"`
  (поздний файл переопределяет ранний). Базовый `sdkconfig.defaults` = Waveshare.
- **Пины/тайминги, не выражаемые через готовый Kconfig** (подсветка/reset LCD,
  I2S DSIN/PA, DPI-тайминги панели, vendor-init ST7701, пины BT-агента) — через
  `#if CONFIG_BOARD_JC4880P443C` в BSP (`components/esp32_p4_wifi6_touch_lcd_4_3/`)
  и `main/bt_link.h`.
- **sdkconfig-оверлеи** задают флеш, имя партишен-файла, CAN-пины, выбор борда:
  `sdkconfig.defaults.waveshare` (32 МБ, `partitions.csv`, CAN 48/47) и
  `sdkconfig.defaults.jc4880` (16 МБ, `partitions_16mb.csv`, CAN 51/52) и
  `sdkconfig.defaults.s3touch4` (`CONFIG_IDF_TARGET="esp32s3"`, 16 МБ,
  `partitions_s3_16mb.csv`, CAN 6/0, PSRAM octal + XIP, консоль USB-JTAG, -O2).
- **Ревизия кремния — отдельный образ.** P4 v1.x и v3.x (включая v3.2) не
  запускают один и тот же бинарь, поэтому у каждой P4-платы два профиля:
  `waveshare`/`waveshare-rev3` и `jc4880`/`jc4880-rev3`. Оверлеи `*-rev3`
  (`sdkconfig.defaults.waveshare-rev3`, `sdkconfig.defaults.jc4880-rev3`)
  включают `CONFIG_ESP32P4_REV_MIN_300`, выключают
  `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` и ROM-реализацию WDT (AR2026-004).
  Не переименовывать v1.x-образ в `*-rev3`.
- **Переезд репозитория.** `build_<board>/CMakeCache.txt` помнит абсолютный путь,
  с которым его конфигурировали. Если путь сменился (или репозиторий открывают
  через junction, как `C:\Users\payal\work` → `D:\work`), то `reconfigure`
  дописывает старую ссылку `@"…/toolchain/cflags"` внутрь самого файла флагов:
  gcc падает с `too many @-files`, а ccache на такой self-reference зависает
  (сборка «идёт» часами, не создавая ни одного `.obj`). Лечится заменой старого
  пути в `CMakeCache.txt` (`CMAKE_{C,CXX,ASM}_FLAGS`) на актуальный, удалением
  строк `@"` из `build_*/toolchain/{cflags,cxxflags,asmflags,ldflags}` — и в
  подпроекте `build_*/bootloader/` тоже — и повторным `reconfigure`; как
  быстрый обход — `idf.py --no-ccache`.
- **JC = 16 МБ** → отдельная `partitions_16mb.csv`: OTA 5 МБ ×2 + storage 1 МБ +
  triplog ~4.9 МБ. Образ ~3.8 МБ → запас в слоте ~1.2 МБ (24%), следить за ростом.
- **JC пины** (свободный хедер): BT-агент `TX=33 RX=31 RST=30 IO0=29`,
  CAN `RX=52 TX=51`, подсветка LCD `23`, reset LCD `5`. Дисплей ST7701S,
  DPI 34 МГц, vendor-init по умолчанию драйвера; WiFi (SDIO→C6), I2C тача,
  SD — совпадают с Waveshare.
- **Идентификатор модели** `BOARD_MODEL_ID` (`main/board.h`, `"waveshare"`/
  `"waveshare-rev3"`/`"jc4880"`/`"jc4880-rev3"`/`"s3touch4"`) прошивка сообщает
  приложению (BLE OTA-info `…0006` 6-м полем + `GET /info`), чтобы APK выбрал
  правильный из вшитых бинарей.
- **Релиз** (`scripts/release.sh`) собирает все борды, кладёт per-device бинари
  `release/esp32p4_android_auto-<board>-<ver>.bin` и один APK с обеими прошивками.
  Блобы C6 / BT-агента общие для всех плат.
- **USB-прошивка из APK** (третий путь рядом с WiFi/BLE OTA): телефон как
  USB-host говорит с ROM-загрузчиком P4 — через родной USB-Serial/JTAG или
  UART-мост CH343. APK везёт «head» merged-образа
  (`assets/firmware/esp32p4_android_auto-<board>-head.bin`, первые `0x20000`
  байт: 0xFF-паддинг, загрузчик на `0x2000`, таблица разделов на `0x8000`) и
  application `.bin`; при прошивке они склеиваются в полный образ с `0x0`
  (`FirmwareUpdater.usbImageFor`), поэтому второй 4.8 МБ копии в APK нет.
  `stage_firmware_asset.sh` собирает head из `build_<board>/flasher_args.json`.
  Сторонний `.bin` тоже принимается: merged пишется с `0x0`, app-only — по
  указанному адресу (`0x20000` для P4-раскладки этого проекта). До первого
  стирания проверяются chip id и диапазон ревизий кремния (v1.x/v3.x из
  заголовка загрузчика), после записи сверяется MD5 от ROM. Вендорный
  `usb_serial` пропатчен под CH343/CH343P
  (`flutter-application/packages/usb_serial`); утилита
  `flutter-application/tool/check_usb_image.dart` показывает, что именно будет
  записано.

### ESP32-S3-Touch-LCD-4 (`s3touch4`) — дашборд без Android Auto

Waveshare ESP32-S3-Touch-LCD-4: ESP32-S3-WROOM-1-N16R8 (16 МБ флеш, 8 МБ octal
PSRAM), экран **480×480** ST7701 по RGB565 (16 бит параллельно), тач GT911.
Wi-Fi и BLE — на самом чипе, без ESP32-C6. Плата собирается из этого же
дерева и получает всё, кроме Android Auto: дашборд, CAN/VESC, BLE
(NUS/OTA/файлы/уведомления), PAS, статистика поездок, web-UI и OTA.

- **Что выключено и почему.** `CONFIG_AA_ENABLE` (`depends on
  IDF_TARGET_ESP32P4`) убирает AA-стек: видеотракт держится на PPA-блиттере P4,
  рукопожатие с телефоном — на внешнем BT-агенте. Исходники выпадают из сборки
  в `main/CMakeLists.txt`, вызовы в `main.c` — по `#if`, `ui_mode`
  сворачивается в «единственный режим — дашборд».
- **Два чипа в одном дереве.** `scripts/build_board.sh` экспортирует
  `IDF_TARGET` под плату и даёт каждому чипу свой lock-файл
  (`dependencies.lock.esp32p4` / `.esp32s3`); корневой `CMakeLists.txt` по
  `IDF_TARGET` исключает компоненты чужого чипа (`EXCLUDE_COMPONENTS`), иначе
  менеджер компонентов упрётся в `targets: [esp32p4]` у P4-BSP.
  `managed_components/` общий — при переключении платы часть компонентов
  докачивается из кэша, это нормально.
- **BSP** `components/esp32_s3_touch_lcd_4/` — вендорский компонент из реестра,
  переложенный на `esp_lvgl_adapter` (как у P4), поэтому
  `main/display_init.c` один на все платы: `ROTATE_0` вместо `ROTATE_90`,
  `DOUBLE_DIRECT` в два PSRAM-фреймбуфера, DMA читает их через bounce-буферы
  во внутренней RAM. **Ревизия платы выбирается в Kconfig**
  (`BSP_S3T4_HW_V4` — помощник CH32V003 на 0x24 с PWM-подсветкой, дефолт;
  `BSP_S3T4_HW_V3` — экспандер TCA9554 на 0x20, подсветка только вкл/выкл):
  сначала определи ревизию (маркировка / кто отвечает на I2C), потом прошивай.
  **Ловушка V3:** схема нумерует линии экспандера `EXIO1..EXIO8` (с единицы),
  а сидят они на `P0..P7` → `TP_RST=P0`, `BL_EN=P1`, `LCD_RST=P2`, `SD_CS=P3`.
  Сдвиг на один даёт «подсветка горит, экран чёрный»: «выключить подсветку»
  при инициализации держит ST7701 в ресете, пока в него льётся init-таблица.
- **Железо, которого нет на S3**, спрятано за по одному шиму на каждое:
  `main/img_jpeg.{c,h}` (обложка трека и скриншоты debug-моста — аппаратный
  движок против `esp_new_jpeg`), анимированный splash из JPEG-кадров
  недоступен → играет `/vescfs/splash.gif` через LVGL, debug-мост говорит по
  USB-Serial-JTAG, `flash_shade` (гашение подсветки на запись флеша) — только
  P4: на S3 панель переживает запись за счёт
  `CONFIG_SPIRAM_FETCH_INSTRUCTIONS/RODATA` (код и константы в PSRAM, кэш не
  выключается под LCD DMA). Цена — ~2.5 МБ PSRAM под копию `.text/.rodata`,
  поэтому Wi-Fi-OTA умеет писать поток мимо стейджинга, а BLE-OTA при нехватке
  PSRAM честно отказывается и просит идти через Wi-Fi.
- **Дашборд 480×480** — второй GUI-Guider проект `Super_VESC_Display_480/`,
  сгенерированный из 800×480 скриптом
  `Super_VESC_Display/tools/make_480_project.py` (x и ширины ×0.6, круглые
  виджеты сохраняют размер и едут центром, у подписей ширина не меньше нужной
  тексту; в конце печатается список пар, которые стали пересекаться — их
  доводить глазами в GUI Guider). Проект владеет только `generated/` —
  `custom/`, шрифты, картинки и `import/` общие, имена виджетов совпадают,
  поэтому `custom/` и `theme_generic` собираются под обе геометрии.
  Экраны, собранные кодом, спрашивают ширину у дисплея через
  `Super_VESC_Display/custom/ui_geom.h` (`UI_W`/`UI_H`/`UI_SX()`).
  Проект 480 ссылается симлинками на общие `import/`, `custom/`, `lvgl/` —
  GUI Guider ищет TTF по путям из `ImportFonts` внутри `import/` и при
  ненайденном файле молча подставляет серифный фолбэк, из-за чего канва
  перестаёт быть похожа на устройство (в прошивке шрифты вкомпилированы).
  Симулятор: `cd Super_VESC_Display/lvgl-simulator && make dash480`.
  Скриншоты без окна и без железа (SDL dummy): `make shots480` (или
  `make shots` для 800×480) — по BMP на каждую тему дашборда и на Settings в
  `buildshot480/shots/`. Отчёт скрипта оценивает ширину текста, а снимки
  показывают, что реально отрисовалось: в первый раз они разошлись, и правы
  были снимки.

  **Обход менюшек с настоящими экранами** — `make menus480` (и `make menus`
  для 800×480, `make sim480` — то же в окне). Собирает симулятор с
  `SIM_SHIM=1`: пять device-only экранов (VESC Config, PAS, Speed, LISP-панель
  и редактор, Realtime) на хосте раньше были табличкой «available on the
  device build», а теперь компилируется их настоящий код против заголовков
  прошивки, одностраничных шимов (`lvgl-simulator/sim_backend/shim/` —
  esp_log/esp_err/esp_timer/FreeRTOS) и фейкового железа
  (`sim_backend/sim_backend.c`). Граница с CAN — семь функций `vct_*`,
  поэтому конфигуратор крутится на своём настоящем рантайме и своих
  таблицах параметров; `vesc_config_runtime.c`, `serdes`, `buffer.c` и `crc.c`
  берутся из прошивки.

  Движок обхода — `lvgl-simulator/sim_drive.c`: синтетический pointer-indev
  (тап/свайп — настоящий ввод LVGL, поэтому дропдауны открываются и списки
  скроллятся), снимок кадра и аудит раскладки. Сценарий задаётся `RUN=`:

  ```bash
  make menus480                                        # tour: все экраны + аудит
  make menus480 RUN='menu vesc; tap "Read"; shot mc; audit mc'
  make menus480 RUN='menu trips; tap 60 112; tap "Temp"; shot t; tree'
  ```

  Команды: `screen <тема|settings>`, `menu <trips|vesc|pas|speed|lisp|lispedit|rt>`,
  `tap <x> <y>` / `tap "<текст>"`, `swipe x1 y1 x2 y2 [шагов]`, `wait <мс>`,
  `shot <имя>`, `audit [имя]`, `tree`, `tour`.

  Аудит печатает вылеты за панель (с поправкой на скроллящегося предка),
  обрезанный и переносящийся текст, наложения текстов и текст под
  светодиодом/картинкой. Считает по фактической области глифов, а не по рамке
  лейбла: рамка Antonio-220 шире цифр, и сравнение рамок давало 18 ложных
  замечаний на одном Cockpit.

  Две грабли, на которые я наступил: снимок через `lv_snapshot_take(lv_scr_act())`
  **не видит** `lv_layer_top()`, поэтому LISP-панель (drawer) в кадр не попадала
  и снимался дашборд под ней — теперь читается кадровый буфер дисплея с
  `full_refresh`; а `show_lisp_panel()` молча отказывается открываться, если
  активный экран не дашборд.

## Отладка по Wi-Fi (без провода)

Кроме UART-моста (`CONFIG_DEBUG_UART_BRIDGE`, `main/debug_uart_bridge.c`,
`scripts/uart_debug.py`) есть второй транспорт — TCP:

```
CONFIG_DEBUG_WIFI_BRIDGE=y          # menuconfig: "Wi-Fi debug bridge"
CONFIG_DEBUG_WIFI_BRIDGE_PORT=3333
CONFIG_DEBUG_WIFI_BRIDGE_BACKLOG_KB=32
```

- **Зачем.** Пока телефон держит USB-порт (прошивка по USB из APK) или когда
  голова уже за панелью, последовательного консоли нет. По Wi-Fi видно лог и
  можно дёргать те же команды.
- **Что отдаёт:** живой `ESP_LOG` (из PSRAM-кольца `components/log_capture`,
  оно ведётся с самого старта, так что при подключении клиент получает ещё и
  хвост boot-лога — `log_capture_read()`), плюс `screenshot`/`tap`/`swipe`/
  `uimode`/`tasks`/`lvtimers`/`navstat`/`blelinks` — те же самые команды, один
  код на оба транспорта (`main/debug_cmds.c`, синк `debug_out_t`). `blelinks`
  — это бюджет BLE-связей: кто держит какие слоты, роль, MTU и сколько объектов
  свободно; первое, что стоит спросить, когда «то аккумулятор не подключился, то
  навигатора нет связи».
- **Адрес:** SoftAP → `192.168.4.1:3333`; прошивка пишет строку
  `dbg_wifi: debug bridge on <ip>:3333`.
- **Хост:** `python scripts/wifi_debug.py logs` (ещё `--grep`, `--save`,
  `screenshot FILE`, `tap X Y`, `cmd navstat`).
- **Протокол:** баннер + хвост лога, дальше сырые байты лога; строка от клиента =
  команда, после неё `# done` / `# err N`. Скриншот — `SCR-BEGIN … len=<N>` и
  ровно N сырых байт (без base64, на UART он и остался), логи на время кадра
  глушатся.
- **Опасность:** кто попал в AP, получает инъекцию тача, переключение режимов и
  лог, в котором бывает psk точки доступа. Только для отладочных сборок —
  в релиз не включать.

## Воспроизведение игнорируемых артефактов

Каталоги `tools/` и `research/_sources/` намеренно не закоммичены
(см. `.gitignore`). Восстановить их можно так:

```bash
# Reference-исходники AA / dongle / Waveshare BSP
mkdir -p research/_sources && cd research/_sources
git clone --depth 1 https://github.com/f1xpl/aasdk
git clone --depth 1 https://github.com/f1xpl/openauto
git clone --depth 1 https://github.com/andreknieriem/headunit-revived headunit
git clone --depth 1 https://github.com/Nicba1010/WirelessAndroidAutoDongle
git clone --depth 1 https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-4.3 waveshare_p4_4_3
# Вендорские примеры и схема ESP32-S3-Touch-LCD-4 (ревизия платы, пины, тайминги)
git clone --depth 1 https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4 waveshare_s3_4

# tools/c6_slave_fw — slave firmware build (нужно при апдейте network_adapter.bin)
# Лучше скриптом: он берёт esp_hosted ровно той же версии, что у хоста, и сам
# проставляет потолок BLE-соединений контроллера (CONFIG_BT_LE_MAX_CONNECTIONS,
# держать равным CONFIG_BT_NIMBLE_MAX_CONNECTIONS в sdkconfig.defaults) и
# упаковывает блоб. После сборки поднять C6_CFG_TAG в main/c6_ota.c, иначе
# версия esp_hosted та же и OTA пропустится:
scripts/build_c6_slave_fw.sh

# Вручную это то же самое:
cd <repo_root> && cp -R managed_components/espressif__esp_hosted/slave tools/c6_slave_fw
cd tools/c6_slave_fw && idf.py set-target esp32c6 && idf.py build
gzip -9 -c build/network_adapter.bin > ../../components/c6_ota_partition/slave_fw_bin/network_adapter.bin.gz

# tools/c6_ota_flasher — standalone OTA-flasher (на случай если основная прошивка
# поломается и нужно прошить C6 отдельным проектом)
cd <repo_root>/tools && idf.py create-project-from-example "espressif/esp_hosted^2.12.13:host_performs_slave_ota"
mv host_performs_slave_ota c6_ota_flasher
```

## Прошивка C6 (ESP-Hosted slave) встраивается в основной бинарь

`network_adapter.bin` под ESP32-C6 лежит в
`components/c6_ota_partition/slave_fw_bin/` (gzip) и через `EMBED_FILES`
встраивается в `esp32p4_android_auto.bin` как блоб в `.rodata`.
При старте `main/c6_ota.c` сравнивает версию C6 с версией хоста
(через `esp_hosted_get_coprocessor_fwversion`) и при несовпадении
шлёт встроенный блоб через SDIO как OTA-апдейт. После апдейта
P4 ребутится; на следующем заходе версии совпадают, OTA пропускается.
Второе условие — **тег конфигурации** (`C6_CFG_TAG` в том же файле, NVS
`c6ota/cfg`): конфигурацию контроллера можно поменять, не меняя версию
esp_hosted, и версия такой апдейт не увидит. Меняешь sdkconfig славера —
поднимай тег, каждая плата перепрошьёт C6 один раз.

## Один канонический путь (`D:\work`) и junction

Репозиторий доступен по двум именам: `D:\work\...` — канонический, и
`C:\Users\<user>\work\...` — **junction** на `D:\work`. Junction оставлен
только для совместимости (старые ярлыки, IDE, конфиги); всё, что пишет
абсолютный путь в кэш, должно видеть `D:\work`.

Почему это не косметика: CMake пишет путь в `build_*/CMakeCache.txt` (и в
`build_*/toolchain/*flags`), Flutter — в `.dart_tool/flutter_build/*/*.d`, git —
в `.git/worktrees/*/gitdir`. Сконфигурировали по одному имени, собрали по
другому — ninja «не видит» изменений, reconfigure дописывает второй
`@"…/toolchain/cflags"` (gcc падает с «too many @-files», ccache висит), а
Flutter собирает **пустой asset bundle** — APK уезжает без вшитых прошивок
(ровно это случилось 10.12.2026: 26 МБ вместо 39 МБ).

Проверка и лечение:

```bash
python scripts/check_build_paths.py          # отчёт: чьи пути в кэшах
python scripts/check_build_paths.py --fix    # снести чужие build_*, .dart_tool,
                                             # flutter-application/build и
                                             # сделать git worktree repair
```

`scripts/release.bat` (и `release.sh`) проверяют это сами: берут ветку из
`release-branch.txt` (по умолчанию `feat/lite-split`), находят worktree, где она
checked out, и **перезапускаются там**; на другой ветке релиз отказывается
запускаться (никакого «релиза по доверенности»). Артефакты носят ветку в имени:
`esp32p4_android_auto-<board>-<fw>_<branch>.bin`,
`…_<branch>-merged.bin`, `vesc-display-bridge-<app>_<branch>.apk`
(`feat/lite-split` → `_feat_lite_split`, `main` → `_main`).

## Окружение сборки (Windows): почему APK падал «сам по себе»

На этой машине процесс может писать **только внутри репозитория**, из которого
запущен. Чужие каталоги (`%USERPROFILE%\.gradle`, `%TEMP%`, `%USERPROFILE%\.android`)
остаются доступны на чтение, но не на запись — и это выглядит как три
несвязанные ошибки:

| Симптом | Где падает | Настоящая причина |
|---|---|---|
| `…gradle-8.10.2-all.zip.lck (Access is denied)` | Gradle wrapper | не может создать lock в `%USERPROFILE%\.gradle\wrapper` |
| `stableIds.txt: error: failed to open: … (13)` | `process<Variant>Resources` | aapt2 не может писать в `app/build/intermediates` чужого проекта |
| `kotlin-daemon-client-….tmp (AccessDenied)` | `compileReleaseKotlin` | Kotlin-демон не может создать сокет в `%TEMP%` |

Лечение — держать все рабочие каталоги тулчейна внутри репозитория. Это делает
`scripts/app_env.bat`, который `call`-ят `build_app.bat`, `release.bat` и
`build_and_send_apk.bat`:

```bat
JAVA_HOME         = C:\dev\jdk-17.0.21.1+2     (JDK ВНЕ репозитория)
GRADLE_USER_HOME  = <repo>\build\gradle-home   (кэши, демоны)
TMP / TEMP        = <repo>\build\tmp           (Kotlin, aapt2)
ANDROID_USER_HOME = <repo>\build\android-home  (debug.keystore + lock)
```

Важно:
- **JDK внутри репозитория (`build\jdk17`) — источник половины проблем.** Если
  `JAVA_HOME` не задан, `app_env.bat` сначала ищет `C:\dev\jdk-17.0.21.1+2`, потом
  Adoptium в `Program Files`, и только в последнюю очередь берёт
  `build\jdk17` — с предупреждением.
- **Первый запуск** в свежем worktree копирует `wrapper` и `modules-2` из
  `%USERPROFILE%\.gradle` в `build\gradle-home` (иначе Gradle качает ~2.5 ГБ
  заново). Это одноразово и занимает секунды.
- **`debug.keystore`** копируется в `build\android-home`, чтобы подпись
  совпадала с ранее установленными сборками (иначе «App not installed»).
- **Проект вне репозитория** (например `D:\work\cycleway` — Navigator на форке
  Organic Maps) этим файлом пользоваться **не должен**: ему нужен дефолтный
  `GRADLE_USER_HOME`, потому что aapt2 из репозиторного кэша не может писать в
  чужой `app/build`. Сборка там: `JAVA_HOME=C:\dev\jdk-17.0.21.1+2`,
  `GRADLE_USER_HOME` — по умолчанию.
- Отладка: `set NO_SANDBOX_ENV=1` перед вызовом скрипта — он не будет
  переопределять каталоги (воспроизвести «как сломалось»).

Быстрые команды:

```bat
scripts\build_app.bat                    :: APK, одна прошивка активной платы
scripts\build_and_send_apk.bat           :: то же + отправка в Telegram
scripts\release.bat                      :: версии + плата из sdkconfig + APK + release\
set RELEASE_BOARDS=all & scripts\release.bat   :: все платы (только для магазина)
scripts\build_play.bat [--apk|--test-ads|--no-ads]  :: Google Play AAB (VESC Display Bridge, см. docs/PLAY_STORE.md)
```

Приложение теперь называется **VESC Display Bridge** (sideload applicationId
остался `com.vescdisplay.lite`, Play — `com.vescdisplay.bridge`); артефакты
релиза — `vesc-display-bridge-<app>_<branch>.apk`.
