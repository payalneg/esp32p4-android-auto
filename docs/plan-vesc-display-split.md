# План: VESC Display Lite + VESC Display Navigator

Составлен по фактическому коду, а не по общим представлениям:

| Что смотрел | Ревизия / факт |
|---|---|
| `flutter-application/` (этот репозиторий, ветка `perf/flutter-power-optimization`) | 127 dart-файлов; навигатор — стартовый экран (`app.dart` → `NavigatorScreen`) |
| Прошивка P4 | `main/ble_nav.h` — полная спека NAV-протокола; `main/nav_route.h`, `main/notif_bridge.c` — UUID и лимиты |
| `payalneg/cycleway` | `master` = `db6d0bf` (форк Organic Maps, Android app + `android/sdk` + C++ core) |
| `payalneg/cycleway` ветка `feat/send-map-to-device` | там **другой**, несовместимый протокол (сервис `0xB13E`, «map bundle» с JPEG-тайлами). За основу не берём, см. §3.1 |

Два важных уточнения к постановке:

1. **Это не protobuf.** Протокол ESP32-P4 — свой бинарный: 8-байтовый chunk-заголовок + TLV внутри (`lib/ble/protocol.dart`, `lib/ble/messages.dart`); навигация — отдельный бинарный поток `NAV-CTRL`/`NAV-DATA` (`lib/ble/nav_stream.dart` + `main/ble_nav.h`). В Navigator его надо реализовать руками на Kotlin/Java, зависимость `protobuf` не нужна.
2. **Яркость/поворот дисплея по BLE не управляются.** В прошивке нет характеристики настроек — яркость/ориентация живут в LVGL Settings на самом устройстве (`Super_VESC_Display/custom/custom.c`, `settings_get_screen_brightness`). В Этапе 3 Navigator честно делаем сопряжение/статус/ссылку на настройки устройства, а не «крутилку яркости». Полноценное управление = новая характеристика в прошивке (вне этого плана, отдельная задача).

---

## 1. Решения, которые предлагаю по умолчанию

| Вопрос | Решение | Почему |
|---|---|---|
| `applicationId` Lite | `com.vescdisplay.lite` | не конфликтует ни с Navigator, ни со старым `com.aabridge.aa_bridge`; можно ставить рядом |
| Kotlin namespace/package Lite | оставить `com.aabridge.aa_bridge` | `namespace` ≠ `applicationId`; не надо перекладывать 7 Kotlin-файлов и править `.MainActivity` |
| Стартовый экран Lite | `SettingsScreen` (хаб) | навигатор был только точкой входа в него |
| NAV-канал в Lite | удалить полностью (`nav_stream`, `IpcCmd.nav*`, `_FbpNavChannel`) | прошивка умеет NAV, но в Lite некому его кормить; код остаётся в истории git и в Navigator |
| База Navigator | `cycleway@master` | дефолтная ветка; `feat/send-map-to-device` — эксперимент с другим протоколом |
| `applicationId` Navigator | `com.vescdisplay.navigator` | рядом с `app.organicmaps` и Lite |
| Namespace Navigator | оставить `app.organicmaps` | иначе переезд ~250 Java-файлов, R-классов, JNI-имён (`Java_app_organicmaps_sdk_*`) и манифестов |
| Карта на дисплее | вектор (NVT1 на microSD), т.е. `VIEW`+`ROUTE`+`GUIDE`, без PNG-тайлов | в OM нет источника slippy-тайлов для `TILE_BEGIN`; тайловый путь в прошивке требует растр, которого у нас не будет |
| Чип батареи/телеметрии в Lite | перенести на `DisplaySettingsScreen` (AppBar) | `BikeBatteryChip` сейчас живёт в навигаторе, но фича нужна Lite |
| Тяжёлые сервисные фичи | остаются только в Lite | как в постановке |

Если по любому пункту хочешь иначе — скажи до старта, дальше я исхожу из этой таблицы.

---

## 2. Задача 1 — VESC Display Lite (этот репозиторий)

### 2.1 Удаляемые файлы

**Навигатор (Dart), 28 файлов `lib/nav/`:**


```
announcer.dart            geo.dart                geofabrik.dart
graph_builder.dart        head_unit_feed.dart     krakow_tiles.dart
krakow_tile_painter.dart  link_resolver.dart      location_service.dart
maneuvers.dart            map_data.dart           nav_camera.dart
nav_controller.dart       nav_link.dart           osm_ways.dart
pbf.dart                  pbf_graph.dart          pbf_krakow.dart
region_suggester.dart     rgf2.dart               ride_simulator.dart
router.dart               route_guide.dart        search_index.dart
tile_cache.dart           tile_math.dart          voice.dart
way_classes.dart
```
(28 файлов; при удалении каталога целиком — просто `lib/nav/`)

**Экраны и виджеты:**

```
lib/ui/navigator_screen.dart        (84 KB, 2017 строк — основной экран)
lib/ui/nav/cached_tile_provider.dart
lib/ui/nav/maneuver_banner.dart
lib/ui/nav/route_info_bar.dart
lib/ui/map_data_screen.dart
lib/ui/map_settings_screen.dart
lib/ui/region_picker_screen.dart
lib/settings/nav_settings.dart
lib/bridge/screen_bridge.dart       (только navigator_screen его использует)
```

**NAV-транспорт (остаётся только в истории git / уезжает в Navigator):**

```
lib/ble/nav_stream.dart             — протокол NAV-CTRL/NAV-DATA
lib/ble/nav_background.dart         — фоновое ведение с погашенным экраном
lib/ble/nav_background_owner.dart
lib/ble/nav_write_queue.dart
lib/bridge/nav_intent_bridge.dart   — geo:/google.navigation:/share
```

**Тесты (уходят вместе с кодом):**

```
test/nav/**                         (28 файлов)
test/ble/nav_stream_test.dart
test/ble/nav_write_queue_test.dart
test/ble/nav_background_owner_test.dart
```

**Инструменты:**

```
tool/nav_phone_drive.dart           — физический replay-стенд навигатора
tool/nav_phone_fixture.dart
tool/PHONE_DRIVE.md
```
`tool/nav_phone_drive.dart` использует `launchAaBridgeApp(appOverride:)` и `NavigatorScreen`, поэтому `appOverride` из `main.dart` тоже уходит.

**Документация:** `docs/navigation-phone-test-report.md`, `docs/navigation-stop-go-test-report.md` — помечаются «историческое, относится к удалённому навигатору» (не удаляю: это протокольные отчёты, полезны Navigator). `docs/navigation-display.md`, `docs/nav-vector-tiles.md` — остаются, это документация прошивки.

`docs/deepseek_task_vesc_display_split.md` — постановка, остаётся.

### 2.2 Правки существующих файлов (по файлам)

#### `pubspec.yaml`
- убрать `flutter_map`, `latlong2`, `geolocator`, `flutter_tts`;
- `name: aa_bridge` → `name: vesc_display_lite` (импортов `package:aa_bridge/...` в остающемся коде нет, кроме двух тестов — см. ниже);
- `description` → «VESC Display Lite — setup and service app for the ESP32-P4 head unit»;
- убрать комментарии про навигатор (строки 31–38);
- `version` не трогаем (её бампает `scripts/release.sh`).

Проверка после: `image` (JPEG/PNG для сплэша и иконок), `crypto`, `protobuf` (да, `protobuf` остаётся — он используется AI-агентом? проверить `lib/agent/`; если нет — убрать отдельным коммитом), `permission_handler` — остаётся (BLE/уведомления).

#### `lib/main.dart`
- удалить импорты `nav/map_data.dart`, `settings/nav_settings.dart`;
- удалить `NavSettings.instance.load()` и `MapData.instance.init()`;
- удалить блок `Permission.locationWhenInUse` (строки 44–51): в Lite геолокация не нужна (BLE-скан идёт с `neverForLocation`, а на Android ≤ 11 — `maxSdkVersion=30`, см. манифест);
- убрать параметр `appOverride` и `AaBridgeApp` переименовать в `VescDisplayLiteApp` (имя `AaBridgeApp` встречается только в `main.dart`/`app.dart`);
- остальное (foreground service, AgentSettings, LocaleNotifier, RepaintBoundary) — без изменений.

#### `lib/app.dart`
- `home: const NavigatorScreen()` → `home: const SettingsScreen()`;
- импорт `ui/settings_screen.dart`;
- `title: 'VESC Display Tool'` → `'VESC Display Lite'`;
- класс `AaBridgeApp` → `VescDisplayLiteApp` (StatefulWidget + State).

#### `lib/coordinator.dart`
Правок по коду нет — навигации он не импортирует. Обновить только комментарий про «nav arrows» (строки 34–36, 94–97), чтобы не искать несуществующий навигатор.

#### `lib/ble/ipc.dart`
- удалить `IpcCmd.navFrame/navHello/navStop/navTile/navView/navRoute/navGuide/navFound/navUiActive/navHandoff/navStreamEnabled` (строки 24–45);
- удалить `IpcEvt.navState/navDest/navDropped/navZoom/navLook/navSearch/navEmptied` (строки 113–134);
- `IpcEvt.bikeBattery` остаётся.

#### `lib/ble/ble_service.dart` (класс `BleService`)
- импорт `nav_stream.dart` (строка 25) — убрать;
- поля `_navCtrl/_navData/_nav` (63–68) — убрать;
- сброс в `_onDisconnected` (327–328) и в `discoverServices` (340–341, 351–352) — убрать;
- `_startNavStream()` в `_completeHandshake` (375) и `_stopNavStream()` в `disconnect` (918) — убрать;
- геттеры `supportsNavStream` / `navStream` (928–933), методы `_startNavStream` / `_stopNavStream` (938–1006) — убрать;
- класс `_FbpNavChannel` (с 1132) — убрать.
- **оставить**: MTU 512, NotifBridge chars, MTU/часы/батарея/OTA/файлы/NUS/VESC — это ядро Lite.

#### `lib/ble/ble_proxy.dart` (класс `BleProxy`)
- импорт `../nav/geo.dart` (17) и `nav_stream.dart` (25) — убрать;
- контроллеры `_navStateCtrl`, `_navDestCtrl`, `_navDroppedCtrl`, `_navZoomCtrl`, `_navLookCtrl`, `_navSearchCtrl`, `_navEmptyCtrl` (91–98), поле `_supportsNav`, `_navState` (104–105) — убрать;
- геттеры `supportsNavStream`/`navState`/`navStates`/`navDestinations`/`navDropped`/`navZoom`/`navLook`/`navSearches`/`navEmptied` (139–164) — убрать;
- ветки `IpcEvt.nav*` в `_onEvent` (284–310), `_applyNavState` (332–339) и обработку `supportsNav` в `_applyState` (380–395) — убрать;
- секцию методов `sendNavFrame/sendNavTile/sendNavRoute/sendNavFound/sendNavGuide/sendNavView/navHello/navStop/setNavUiActive/setNavStreamEnabled/sendNavHandoff` (513–645) — убрать;
- **оставить** `sendRaw`, `syncStatus`, `forget`, `scan`, `connect`, OTA/файлы/LISP/helper/VESC; `_request`/`_fireAndForget` остаются (ими пользуются другие).

#### `lib/ble/ble_host.dart` (класс `BleTaskHandler`)
- импорты `../nav/geo.dart`, `nav_background.dart`, `nav_background_owner.dart`, `nav_stream.dart` (31, 39–41) — убрать;
- поля `_navSub`, `_navDestSub`, `_navDroppedSub`, `_navZoomSub`, `_navLookSub`, `_navSearchSub`, `_navEmptySub`, `_navIdleTimer`, `_navFast`, `_navOwner` (65–78) — убрать;
- `onDestroy` (136–144) — соответствующие `cancel()` убрать;
- `_pushState` (166–169): убрать `supportsNav`, `navMode`, `navVisible`, `localVector` из payload (это читает только навигатор);
- `_rewireNav` (178–…), `_navFrameSent` (299–307) — удалить, вызов `_rewireNav(s)` в слушателе состояния (321) — убрать;
- `_dispatch` кейсы `IpcCmd.navFrame/navTile/navView/navRoute/navFound/navGuide/navHello/navUiActive/navStreamEnabled/navHandoff/navStop` (577–691) — удалить целиком;
- **оставить**: файлы, LISP, NUS, helper, OTA (Wi-Fi/USB/BLE), батарея, `bleRestart`, статус-нотификация.

#### `lib/ble/uuids.dart`
- `charNavCtrl`/`charNavData` (48–52) — оставить с комментарием «канал навигатора: использует только VESC Display Navigator; в Lite отсутствует». Константы никому не мешают и документируют прошивку. (Альтернатива — удалить; я оставляю.)

#### `lib/bridge/foreground_bridge.dart`
- убрать гейт по `Permission.locationWhenInUse` (77–87): FGS больше не объявляет `location`, поэтому Android 14 не требует геопермишн для старта;
- гейт по `Permission.bluetoothConnect` уже есть в `main.dart` — этого достаточно;
- тексты нотификации: `'VESC Display Tool — connected/disconnected'` → `'VESC Display Lite — …'`, канал `aabridge.link` → `vesc.display.lite.link` (старый канал останется в системе у пользователей, это нормально);
- `serviceId: 7242` не менять (иначе после обновления может остаться два сервиса).

#### `lib/ui/settings_screen.dart`
- убрать импорты `nav/map_data.dart`, `map_data_screen.dart`, `map_settings_screen.dart`;
- убрать карточку `nav.settings.title` (101–112), карточку `settings.mapdata.*` (113–127) и метод `_mapDataSubtitle` (170–187);
- обновить doc-comment (строки 1–14: «The navigator was the first screen…»);
- добавить `BikeBatteryChip` в `AppBar.actions` (сохранение фичи батареи на видном месте);
- остальное (Display / Helper / LISP / язык / лог / About) без изменений.

#### `lib/ui/about_screen.dart`
- `t(context,'app.title')` уже даст новое имя после правки i18n; `_sourceUrl` оставить;
- добавить строку «VESC Display Navigator — отдельное приложение» с ссылкой на `payalneg/cycleway` (одна `ListTile`), чтобы было понятно, куда уехала навигация.

#### `lib/ui/display_settings_screen.dart`
- по желанию: `BikeBatteryChip` в AppBar (если не ставим в `settings_screen`);
- больше правок нет — навигацию он не использует.

#### `lib/i18n/strings.dart`
- `'app.title'` → `VESC Display Lite` (в `_en` и `_ru`);
- удалить ключи `nav.*` (222 ключа) и `settings.mapdata.*`, которые больше не используются. Делаю скриптом по списку ключей, **после** удаления кода: собрать `grep -o "'nav\.[a-z0-9_.]*'" lib` по оставшимся файлам, удалить только неиспользуемые. Оставшиеся (например `nav.settings.title`, если где-то ещё жив) не ломают сборку.

#### Android: `android/app/src/main/AndroidManifest.xml`
- `ACCESS_FINE_LOCATION` и `ACCESS_COARSE_LOCATION` → `android:maxSdkVersion="30"` (BLE-скан на Android ≤ 11 без геопермишна невозможен; на 12+ работает `neverForLocation`);
- удалить `FOREGROUND_SERVICE_LOCATION`;
- `android:foregroundServiceType="connectedDevice|location"` → `connectedDevice`;
- `android:label` у `.NotifListener` → `VESC Display Lite notifications`;
- удалить оба nav-`intent-filter` на `MainActivity`: `VIEW` (`geo`, `google.navigation`) и `SEND text/plain` (строки 61–79) вместе с комментариями;
- остальное (USB host, POST_NOTIFICATIONS, battery, MEDIA_CONTENT_CONTROL, QUERY_ALL_PACKAGES) — без изменений.

#### Android: `android/app/build.gradle.kts`
- `applicationId`: убрать `navTestApplicationId` / `NAV_TEST_APPLICATION_ID` (это был стенд навигатора) → `"com.vescdisplay.lite"`;
- `manifestPlaceholders["appLabel"]` → `"VESC Display Lite"`;
- `minSdk`: комментарий про `flutter_tts` убрать; само значение 24 можно понизить до 21 (desugaring уже включён) — **предлагаю не трогать в этом PR**, чтобы не расширять матрицу тестов;
- `compileSdk`/`ndkVersion` — не трогать.

#### Android: `MainActivity.kt`
- убрать `pendingNavUri`, `navChannel`, `navUriOf()`, `onNewIntent()` и блок `MethodChannel("aabridge/nav.intent")`;
- `configureFlutterEngine` оставляет только `AaBridgeChannels.register(..., includeEventChannels = false)`.

#### Android: `AaBridgeChannels.kt`
- убрать `MethodChannel("aabridge/screen.cmd")` (`keepOn`), строки 78–99: канал использовал только удалённый `ScreenBridge`.

#### iOS: `ios/Runner/Info.plist`
- `CFBundleDisplayName` → `VESC Display Lite`;
- `CFBundleName` → `VESC Display Lite`;
- проверить `NSLocationWhenInUseUsageDescription` — если есть, удалить (навигации нет).

#### Скрипты
- `scripts/install_app.sh`: `PKG="com.aabridge.aa_bridge"` → `com.vescdisplay.lite`; имена `release/aa_bridge-*.apk` → `release/vesc-display-lite-*.apk`;
- `scripts/release.sh`: 4 упоминания `aa_bridge-` → `vesc-display-lite-`; `flutter build apk` оставить (Lite продолжает возить прошивки в APK).

#### Тесты
- `test/log/app_log_test.dart`, `test/ble/reconnect_backoff_test.dart`: `package:aa_bridge/...` → `package:vesc_display_lite/...` (после переименования в pubspec);
- остальные тесты (`agent_*`, `protocol_test`, `usb_flash_test`, `helper_*`, `bike_battery_test`, `firmware_profile_test`, `esptool_mock_test`, `recovery_test`, `lisp_*`, `verify_test`, `fw_prompt_test`) не трогаются.

#### README
- `flutter-application/README.md`: заголовок → `VESC Display Lite`, из «What it does» убрать пункты про навигатор/карты, оставить bridge/battery/firmware/OTA/LISP/helper;
- корневой `README.md` и `docs/*` — обновить ссылки на имя APK.

### 2.3 Порядок работ (Lite)

1. Ветка `feat/lite-split` от текущей.
2. Удаление файлов и правки (`git rm`), затем `flutter pub get`.
3. `flutter analyze` — должно быть 0 ошибок, 0 warning (info допустимы).
4. `flutter test` — прогнать оставшиеся тесты.
5. `flutter build apk --debug` (release собирает только `release.sh`, он же льёт прошивки).
6. Смоук на телефоне: установка рядом со старым `com.aabridge.aa_bridge`, запуск без геопермишна, BLE-скан/подключение, уведомление/медиа на дисплее, батарея в шапке настроек, OTA по Wi-Fi и USB, LISP-редактор, helper.
7. Обновить `docs/plan-vesc-display-split.md` (отметить сделанное) и README.

Оценка: 1 рабочий день + один заход на железо.

---

## 3. Задача 2 — VESC Display Navigator (`payalneg/cycleway`)

### 3.1 Протокол ESP32-P4, который надо реализовать (по `main/ble_nav.h`)

**GATT (NotifBridge, `7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0001`):**

| Char | UUID | Свойства | Назначение |
|---|---|---|---|
| INBOUND | `…0002` | WRITE | chunked PDU (уведомления/медиа/иконки/альбом-арт) |
| OUTBOUND | `…0003` | NOTIFY | команды с дисплея (play/pause/next/prev/request icon/…) |
| STATUS | `…0004` | READ/NOTIFY | статус линка |
| TIME | `…0005` | WRITE_NO_RSP | `[hour, minute]` каждые 15 с |
| BATTERY | `…000d` | READ | SOC/напряжение/остаток Ah |
| NAV-CTRL | `…000b` | WRITE+NOTIFY | команды навигации + STATE/ACK |
| NAV-DATA | `…000c` | WRITE_NO_RSP | тело ROUTE (точки) |

Отдельный сервис NUS `6e400001-b5a3-f393-e0a9-e50e24dcca9e` — VESC-Tool мост (в Navigator нужен только если хотим живую телеметрию VESC; Этап 2b).

**Как найти устройство:** в advertising лежит NUS UUID (`main/ble_host.c`, `adv.uuids128 = NUS_SVC_UUID_ADV`), имя `SuperVESCDisplay` — в scan response. Значит `ScanFilter` по сервису NUS, сохранённый MAC — приоритетнее.

**Фрейминг PDU:** 8-байтовый заголовок LE `[type][flags][seq:u16][total_len:u32]`, `flags` bit0 START, bit1 END; payload ≤ 236 Б/чанк по умолчанию (после MTU 512 можно поднять до `max(236, mtu-3-8)`), сборка по `seq`. Внутри — TLV `[tag][len:u32][bytes]` (`NotifTag`, `MediaTag`, `IconTag` из `messages.dart`).

**NAV команды (phone → P4), CTRL write:**

| Op | Имя | Layout |
|---|---|---|
| 0x01 | FRAME_BEGIN | `[op][w:u16][h:u16][len:u32][seq:u16]` (JPEG-путь, в Navigator не нужен) |
| 0x04 | HELLO | `[op]` — попросить STATE |
| 0x07 | VIEW | `[op][lat:i32 e7][lon:i32 e7][zoom:u8][heading:u16][speed:u16 см/с]` |
| 0x08 | ROUTE_BEGIN | `[op][points:u16][seq:u16]` (+ `[typed:u8=1]` если STATE bit2) → в DATA точки `[lat:i32][lon:i32][u8 тип]` (0 дорога, 1 велодорожка, 2 тротуар, 3 прочее); `points=0` очищает линию |
| 0x09 | ROUTE_END | `[op][seq:u16]` |
| 0x0A | GUIDE | `[op][turn:u8][dist_m:u16][remaining_m:u32][remaining_s:u16][flags:u8]` (bit0 off-route) |
| 0x03 | STOP | `[op]` |

`turn`: 0 прямо, 1 плавно влево, 2 плавно вправо, 3 влево, 4 вправо, 5 резко влево, 6 резко вправо, 7 разворот, 8 прибытие (`nav_route.h`).

**NAV notify (P4 → phone), 6 байт `[status][a][b:u16][c:u16]`, кроме отмеченных:**

| St | Имя | Смысл |
|---|---|---|
| 0x10 | STATE | `a` bit0 nav-экран активен, bit1 вектор на SD, bit2 typed routes; `b`=1 «смотрят на него»; `c` = максимальный DATA-write |
| 0x11/0x12 | FRAME/TILE_ACK | не нужны в MVP |
| 0x13 | DEST | 9 байт: `[st][lat:i32][lon:i32]` — тап по карте дисплея, надо строить маршрут |
| 0x15 | ZOOM | `a` = выбранный на панели зум |
| 0x18 | LOOK | 10 байт: `[st][away:u8][lat][lon]` — карту сдвинули |
| 0x19 | SOURCE | наличие NVT1, min/max zoom |

**Пейсинг:** одна ROUTE/GUIDE-операция в полёте, ждать `ROUTE_END`→ACK (или таймаут 3 с), VIEW — без ожидания, максимум 2 Гц (в покое 1/5 с). ROUTE — один раз на маршрут (или при rebuild), GUIDE — при изменении turn/dist/remaining.

### 3.2 Архитектура в cycleway

```
MwmActivity / NavigationService (уже есть, FGS location+mediaPlayback)
        │  RoutingInfo (каждое обновление локации), старт/стоп навигации
        ▼
app.organicmaps.vesc.VescNavFeed  ──►  VescLink  ──►  GATT (NAV-CTRL/DATA, INBOUND/OUTBOUND)
        ▲                                   ▲
        │ polyline (JNI)                    │
Framework.nativeGetRoutePolyline()          │
                                            │
VescNotificationListener (NotificationListenerService) ─┘
VescMediaRelay (MediaSessionManager, 1 Гц)  ─────────────┘
VescLinkService (FGS connectedDevice) ─────┘ owns VescLink + NavFeed + relays + battery poll
```

Почему так: в OM **уже есть** `NavigationService` (FGS `location|mediaPlayback`), который на каждом фиксе зовёт `Framework.nativeGetRouteFollowingInfo()` и работает с погашенным экраном (`MwmApplication.onBackground()` специально не гасит локацию при навигации). Значит для навигации не нужно ничего изобретать — нужно подписаться на тот же поток. А для уведомлений/медиа нужен свой FGS с типом `connectedDevice` (иначе Android 14 убьёт GATT при уходе в фон).

### 3.3 Новые файлы (Этап 1)

`android/app/src/main/java/app/organicmaps/vesc/`:

| Файл | Содержимое |
|---|---|
| `VescUuids.java` | UUID NotifBridge + NAV + NUS (зеркало `flutter-application/lib/ble/uuids.dart`) |
| `VescChunkCodec.java` | chunk-заголовок 8 Б, сборка/разбор, `maxPayload(mtu)`; TLV writer/reader |
| `VescMessages.java` | `notif(...)`, `media(...)`, `icon(...)`, разбор `OutboundOp` |
| `VescLink.java` | `BluetoothLeScanner` (фильтр NUS), `connectGatt`, `requestMtu(512)`, discover, notify subscribe, очередь записи (одна операция в полёте), backoff-реконнект, `LinkState` listener |
| `VescLinkService.java` | FGS `connectedDevice`, START_STICKY, нотификация-пилюля, владеет `VescLink`; стартует при первом `connect()`/из `SplashActivity`, если адрес сохранён |
| `VescNavFeed.java` | `onRoutingInfo(RoutingInfo, Location)`, `onRouteBuilt()`, `onNavigationStopped()`, обработка `STATE/DEST/ZOOM/LOOK` |
| `VescSettings.java` | SharedPreferences: `deviceAddress`, `deviceName`, `sendNav`, `forwardNotifications`, `appFilter` (Set<String>) |
| `VescNotificationListener.java` | порт `NotifListener.kt` (без Flutter EventChannel: сразу `VescLinkService.sendNotification`) |
| `VescMediaRelay.java` | порт `MediaListener.kt` (плейлист/альбом-арт/1 Гц тикер + `transportControls`) |
| `VescStatusChip.java` | маленький View (SOC/иконка линка) для `layout_nav_bottom.xml` |

Ресурсы: `res/layout/vesc_status_chip.xml`, `res/xml/vesc_prefs.xml`, `res/values/strings.xml` (+ru) — только новые ключи (`vesc_*`).

### 3.4 Точки интеграции (конкретные)

#### 3.4.1 Полилиния: `android/sdk/src/main/java/app/organicmaps/sdk/Framework.java`

Новый native-метод рядом с `nativeGetRouteFollowingInfo()` (строка 187):

```java
public static native double[] nativeGetRoutePolyline(); // [lat,lon,lat,lon,…] или null
```

#### 3.4.2 Полилиния: `android/sdk/src/main/cpp/app/organicmaps/sdk/Framework.cpp`

Реализация рядом с `nativeGetRouteFollowingInfo()` (строка 1224) + запись в таблицу `JNINativeMethod` (строка ~1845):

```cpp
JNIEXPORT jdoubleArray Java_app_organicmaps_sdk_Framework_nativeGetRoutePolyline(JNIEnv * env, jclass)
{
  auto const & rm = frm()->GetRoutingManager();
  if (!rm.IsRoutingFollowing())
    return nullptr;
  auto const & pts = rm.GetRoutePolyline().GetPolyline().GetPoints();
  // mercator::ToLatLon(pt) -> ms::LatLon; децимация до <= 2000 точек (NAV_ROUTE_MAX_POINTS)
}
```

`RoutingManager::GetRoutePolyline()` уже есть (`libs/map/routing_manager.hpp:188`), `FollowedPolyline::GetPolyline()` — `libs/routing/base/followed_polyline.hpp`.

#### 3.4.3 Фоновый поток: `android/libs/routing/.../NavigationService.java`

В `onLocationUpdated()` сразу после `RoutingInfo routingInfo = Framework.nativeGetRouteFollowingInfo();`:

```java
VescNavFeed.get().onLocation(location, routingInfo);
```

Это единственная точка, которая гарантированно работает при погашенном экране (сервис живёт с `START_NOT_STICKY` + `location` FGS, пока идёт навигация).

#### 3.4.4 Старт/стоп: `android/app/src/main/java/app/organicmaps/MwmActivity.java`

- `onNavigationStarted()` (строка 1587): `VescNavFeed.get().onNavigationStarted();` и `VescLinkService.start(this)` (идемпотентно);
- `onNavigationCancelled()` (1570): `VescNavFeed.get().onNavigationStopped();`
- `onCreate`/`onStart`: `VescStatusChip.bind(findViewById(R.id.vesc_chip))`.
- `onLocationUpdated()` (1818) не трогаем — сервис уже кормит, а UI обновляется своим путём.

#### 3.4.5 Application: `android/app/src/main/java/app/organicmaps/MwmApplication.java`

В `onCreate()`: `VescSettings.get().load()` и (если адрес сохранён) `VescLinkService.start(this)`; `initNavigationService()` не трогаем.

#### 3.4.6 Манифесты

`android/app/src/main/AndroidManifest.xml`:

- `BLUETOOTH_SCAN` с `android:usesPermissionFlags="neverForLocation"`, `BLUETOOTH_CONNECT`, `FOREGROUND_SERVICE_CONNECTED_DEVICE` (`ACCESS_FINE_LOCATION` уже есть);
- `<service android:name=".vesc.VescLinkService" android:foregroundServiceType="connectedDevice" android:exported="false" android:stopWithTask="false"/>`;
- `VescNotificationListener` с `android:permission="android.permission.BIND_NOTIFICATION_LISTENER_SERVICE"`.

`android/libs/routing/src/main/AndroidManifest.xml`: `foregroundServiceType="location|mediaPlayback|connectedDevice"` — только если BLE решено держать в `NavigationService` (альтернатива из §5).

#### 3.4.7 Настройки: `SettingsPrefsFragment.java` + `res/xml/prefs_main.xml`

Пункт «VESC Display» → `VescSettingsFragment` (адрес, статус, сопряжение, фильтр приложений, тумблеры «навигация»/«уведомления»).

#### 3.4.8 Чип: `res/layout/layout_nav_bottom.xml` и `layout_nav_top.xml`

`VescStatusChip` (SOC + точка линка) рядом со `speed_view_container`; в `layout_nav_top.xml` — маленькая иконка «нет связи» в углу.

#### 3.4.9 Ребрендинг cycleway

- `android/build.gradle` (строка 35): `appId = 'app.organicmaps'` → `'com.vescdisplay.navigator'`;
- `android/app/src/main/res/values/strings.xml`: `app_name` → `VESC Display Navigator` (остальные локали наследуют английский, иначе править 60 файлов);
- `android/libs/branding/src/main/res/**/ic_launcher*.png` + `ic_splash*` — новые иконки (можно отдельным PR);
- каналы нотификаций `NAVIGATION` и `vesc.link` — имена с новым брендом;
- `buildConfigField 'String', 'SUPPORT_MAIL'` — на свой.

### 3.5 Этап 2 — уведомления, медиа, батарея

- **`VescNotificationListener`** — 1:1 порт `NotifListener.kt`: только `LinkPower.connected`-гейт (в нашей версии — `VescLink.isConnected()`), фильтр `CATEGORY_TRANSPORT`/`EXTRA_MEDIA_SESSION`, иконка манифеста приложения + навигационная стрелка из `largeIcon` для `CATEGORY_NAVIGATION`, FNV-1a хеш PNG, кэш иконок и повторная отдача по `REQUEST_ICON`.
- **`VescMediaRelay`** — порт `MediaListener.kt`: `MediaSessionManager.getActiveSessions`, метаданные, `PlaybackState`, альбом-арт (сжатие до 256 px JPEG/PNG), 1 Гц тикер, кэш «не отправлять неизменившееся», команды play/pause/next/prev из `OutboundOp`.
- **Фильтр приложений** — `VescSettings.appFilter` + экран (список `PackageManager.queryIntentActivities(MAIN/LAUNCHER)`), по умолчанию пропускаем всё.
- **Батарея/VESC** — читать `…000d` раз в 10 с (как `_startBatteryPolling` в `ble_service.dart`), показывать `VescStatusChip`; опционально 2b: NUS `COMM_GET_VALUES` → скорость/Ah/темп, если нужен живой чип телеметрии, а не только SOC.

### 3.6 Этап 3 — настройки устройства

- `VescSettingsFragment`: «Подключиться к дисплею» (скан по NUS + список, сохранение MAC), статус линка (RSSI, MTU, версия прошивки — читается из `…0006` при наличии), тумблеры «Передавать навигацию» / «Передавать уведомления», фильтр приложений, «Настройки яркости/поворота — на самом дисплее» (текстовая подсказка, кнопки нет).
- LISP/AI/USB/файловый менеджер — **не переносим** (в Lite).

### 3.7 Сборка и проверки (Navigator)

```bash
cd android
./gradlew assembleFdroidDebug -Parm64     # NDK 29+, CMake 3.22.1+
./gradlew testFdroidDebugUnitTest         # JUnit
ktlint --editorconfig=android/.editorconfig --format <file.kt>
```
Проверка на железе: телефон + P4, навигация в OM → на дисплее едут VIEW/GUIDE/ROUTE; экран телефона погашен, экран дисплея показывает манёвр; тап по карте дисплея (`DEST`) строит маршрут; уведомление Telegram появляется на дисплее; play/pause с дисплея управляет музыкой; SOC в чипе.

---

## 4. Порядок работ

1. **Lite** (этот репозиторий, ветка `feat/lite-split`) — §2.3; отдельный коммит на «удаление», отдельный на «ребрендинг/applicationId», чтобы ревью было читаемым.
2. **Navigator Этап 1** (worktree `cycleway`, ветка `vesc-display-navigator`): кодек + GATT + service + nav feed + JNI; проверка на железе.
3. **Navigator Этап 2**: уведомления/медиа/батарея.
4. **Navigator Этап 3**: настройки/сопряжение/чип.
5. Обновить `README.md`, `docs/plan-vesc-display-split.md` (чек-боксы), `scripts/release.sh` (Lite остаётся «прошивочным» приложением).

## 5. Открытые вопросы (у меня есть дефолт по каждому)

1. **BLE в Navigator — отдельный FGS или расширить `NavigationService`?** Дефолт: отдельный `VescLinkService` (уведомления нужны и без навигации; типы FGS не смешиваются).
2. **`DEST` с панели** — сразу стартовать ведение или показать планирование? Дефолт: как в старом приложении — строим и стартуем (`prepare` + `start`), потому что на дисплее нет кнопки «Поехали».
3. **Иконки/брендинг Navigator** — рисовать новые или пока оставить OM-иконку? Дефолт: имя меняем сразу, иконку — отдельным PR (нужен макет).
4. **Тайловый путь (`TILE_*`) в Navigator** — нужен ли как fallback, если на дисплее нет NVT1? Дефолт: нет; вместо пустой карты дисплей покажет линию маршрута/манёвр, а в README — пункт «положите NVT1 на SD».

---

## 6. Статус

**Задача 1 (Lite) — сделана** в ветке `feat/lite-split`:

- удалены `lib/nav/`, `lib/ui/nav/`, `navigator_screen.dart`, `map_data_screen.dart`, `map_settings_screen.dart`, `region_picker_screen.dart`, `settings/nav_settings.dart`, `bridge/screen_bridge.dart`, `bridge/nav_intent_bridge.dart`, NAV-транспорт (`nav_stream`, `nav_background*`, `nav_write_queue`), тесты `test/nav/`, стенд `tool/nav_phone_drive.dart`;
- из `ble_service`/`ble_proxy`/`ble_host`/`ipc` вычищен NAV-канал (STATE/DEST/ROUTE/GUIDE/HELLO, `_FbpNavChannel`, `_helloRetry`), `_statusMap` больше не отдаёт nav-поля;
- ребрендинг: `VESC Display Lite` (заголовок, FGS-пилюля, `app.title`, About, iOS plist), `applicationId = com.vescdisplay.lite`, канал нотификации `vesc.display.lite.link`, APK теперь `release/vesc-display-lite-*.apk`;
- `pubspec` → `name: vesc_display_lite`, убраны `flutter_map`, `latlong2`, `geolocator`, `flutter_tts` (33 пакета ушло из lock-файла); все импорты `package:aa_bridge/...` переписаны;
- манифест: локация только `maxSdkVersion="30"` (BLE-скан), FGS тип `connectedDevice`, удалены `geo:`/`google.navigation:`/`SEND` intent-filter, `FOREGROUND_SERVICE_LOCATION`; из `MainActivity`/`AaBridgeChannels` убраны `aabridge/nav.intent` и `aabridge/screen.cmd`;
- батарея (`BikeBatteryChip`) переехала в шапку `SettingsScreen`, навигатор упомянут в About отдельной строкой.

Проверки:

| Что | Результат |
|---|---|
| `flutter analyze` (3.29.3) | 0 ошибок, 0 warning (10 info — старые, не наши файлы) |
| `flutter test` | 289/289 (последовательно; при параллельном прогоне плавает старый тайминг-тест `lisp_syntax_test`, сам по себе проходит) |
| `flutter build apk --release` | 37.3 МБ, `build/app/outputs/flutter-apk/app-release.apk` |

**Про тулчейн:** локальный Flutter 3.50.1 проект не собирает — его Gradle-плагин требует Gradle 9.3.1 / AGP 9, а проект на AGP 8.7 + Gradle 8.10.2 (и `settings.gradle.kts` c KGP 2.2.20, который Gradle 9 не поддерживает). Сборка проверена на Flutter **3.29.3** (Dart 3.7.2) — ровно та версия, что записана в `flutter-application/README.md`. Для проверки SDK был выложен во временный worktree `C:\Users\payal\AppData\Local\Temp\opencode\flutter329` (из тега 3.29.3 в `C:\dev\flutter`); на сам проект это не влияет.

**Задача 2 (Navigator), Этап 1 — код готов** в ветке `vesc-display-navigator` клона `D:\work\cycleway` (из `master` @ `db6d0bf`):

- новый пакет `android/app/src/main/java/app/organicmaps/vesc/`:
  `VescUuids`, `VescProtocol`, `VescLink` (скан по NUS-UUID + имя `SuperVESCDisplay`, одна GATT-операция в полёте, MTU 512, поток ROUTE с ожиданием ACK, реконнект с backoff), `VescLinkService` (FGS `connectedDevice` + собственный `LocationListener`), `VescNavFeed` (ROUTE/VIEW/GUIDE, DEST → маршрут и автостарт), `VescSettings`, `VescPermissions`;
- JNI `Framework.nativeGetRoutePolyline()` + `Framework.cpp` (децимация до 2000 точек) и запись в `JNINativeMethod`;
- интеграция: `MwmActivity` (старт/стоп ведения, запуск сервиса в `onResume`, запрос BLUETOOTH-разрешений), манифест, whitelist разрешений в `app/build.gradle`;
- ребрендинг: `applicationId = com.vescdisplay.navigator`, `app_name` = `VESC Display Navigator`;
- тест `VescProtocolTest` на байтовый формат + `docs/VESC_DISPLAY.md`.

Проверки (всё на `-Parm64 -Pnjobs=2`, NDK 28.2 — 29-й на машине не стоит, `sdkmanager` его не находит):

| Что | Результат |
|---|---|
| `:app:ktlintCheck` | чисто |
| `:app:testFdroidDebugUnitTest` | 23 теста, включая 8 новых `VescProtocolTest` — зелёные |
| `:app:compileFdroidDebugJavaWithJavac` | ok |
| `:sdk:externalNativeBuildDebug` | ok (C++ ядро + JNI `nativeGetRoutePolyline`) |
| `:app:assembleFdroidDebug` | ok, APK 109.7 МБ |
| `aapt2` по APK | `com.vescdisplay.navigator.debug`, `Debug VESC Display Navigator`, `BLUETOOTH_SCAN(neverForLocation)`/`BLUETOOTH_CONNECT`/`FOREGROUND_SERVICE_CONNECTED_DEVICE`, `VescLinkService` с `foregroundServiceType=connectedDevice` |

Коммит в cycleway: `696abbd feat(vesc): stream navigation to the ESP32-P4 VESC Display` (ветка `vesc-display-navigator`, 19 файлов, +1772 строки).

Две локальные Windows-ловушки, не относящиеся к фиче (описаны в `docs/VESC_DISPLAY.md`): `git clone` без прав симлинков оставляет 151 «симлинк» текстовым файлом (aapt2: *Content is not allowed in prolog*), а boost-заголовки надо собрать в `3party/boost/boost` копиями вместо `b2 headers`.

Этапы 2 (уведомления/медиа/батарея) и 3 (экран сопряжения/настроек) — не начаты.

