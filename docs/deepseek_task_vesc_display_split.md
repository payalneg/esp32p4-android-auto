# Задача для DeepSeek: разделение на VESC Display Lite и VESC Display Navigator

Мы разделяем проект на два отдельных Android-приложения для дисплея **ESP32-P4 (VESC Display)**:

1. **VESC Display Lite** — на базе существующего Flutter-приложения (`flutter-application/`), без встроенной навигации, только настройки и обслуживание устройства.
2. **VESC Display Navigator** — на базе форка Organic Maps (`https://github.com/payalneg/cycleway`), куда переносим ключевые фишки из старого Flutter-приложения.

---

## Задача 1: VESC Display Lite (очистка `flutter-application/`)

**Цель:** выпилить из `flutter-application/` весь встроенный навигатор, оставив лёгкое приложение для настройки, прошивки и управления дисплеем.

### Что сделать:
1. **Ребрендинг:**
   - Переименовать приложение в **VESC Display Lite** (display name в `AndroidManifest.xml` / `Info.plist`, настройки, экран About).
   - Убедиться, что `applicationId` не конфликтует с `VESC Display Navigator`, чтобы оба приложения могли быть установлены одновременно.
2. **Удалить навигацию:**
   - Удалить директорию `lib/nav/`.
   - Удалить навигационные экраны и виджеты:
     - `lib/ui/navigator_screen.dart`
     - `lib/ui/nav/`
     - `lib/ui/map_data_screen.dart`
     - `lib/ui/map_settings_screen.dart`
     - `lib/ui/region_picker_screen.dart`
   - Удалить `lib/settings/nav_settings.dart`.
   - Убрать все ссылки на навигацию из `coordinator.dart`, `app.dart`, `main.dart`, `lib/ble/` (оставить только чистый BLE-протокол и сервисные функции).
   - Почистить `pubspec.yaml` от лишних зависимостей (`flutter_map`, `latlong2`, `geolocator`, `flutter_tts`).
   - Почистить `AndroidManifest.xml`: убрать `intent-filter` для `geo:`, `google.navigation:` и ссылок карт; геолокацию оставить только если она нужна для BLE-скана на Android ≤ 11 (`android:maxSdkVersion="30"`).
3. **Что обязательно сохранить в Lite:**
   - BLE-подключение к ESP32-P4, уведомления и управление медиа (`lib/ble/`, `lib/bridge/`).
   - VESC-телеметрия и батарея (`lib/ble/vesc/`, `bike_battery`).
   - Настройки дисплея, сплэш-экран, файловый менеджер, логи, диагностика.
   - OTA-прошивка по Wi-Fi и USB-serial прошивка (CH343P) для ESP32-P4 и ESP32-C3.
   - Lisp-редактор и AI-агент (`lib/agent/`).
   - Android Auto Wireless Helper (`lib/helper/`).
4. **Проверка:**
   - Прогнать `flutter analyze` и `flutter build apk`, убедиться что нет ошибок и мёртвых ссылок.

---

## Задача 2: VESC Display Navigator (на базе `https://github.com/payalneg/cycleway`)

**Цель:** на основе форка Organic Maps (`payalneg/cycleway`) сделать основное приложение **VESC Display Navigator**, которое работает с выключенным экраном телефона и передаёт данные на ESP32-P4 по BLE.

### Ребрендинг:
- Название приложения: **VESC Display Navigator**.
- Свой `applicationId` (не конфликтующий с оригинальным Organic Maps и с `VESC Display Lite`).

### Что перенести из старого приложения (по этапам):

#### Этап 1 — BLE-мост и навигация на ESP32-P4 (MVP)
- Реализовать фоновый BLE-сервис (`ForegroundService`) с тем же протоколом обмена с ESP32-P4, что используется в `flutter-application/lib/ble/` (включая protobuf/пакеты сообщений из `messages.dart`).
- Подписаться на события ведения маршрута в Organic Maps (`RoutingInfo`: тип манёвра, расстояние до манёвра, название улицы, остаток пути/времени, текущая скорость, ограничение скорости) и отправлять их по BLE на ESP32-P4 в фоне (при заблокированном экране телефона).
- Если протокол ESP32-P4 поддерживает передачу упрощённой полилинии маршрута — вытаскивать активный маршрут из Organic Maps и отправлять его на дисплей.

#### Этап 2 — Уведомления, медиа и VESC
- Перенести `NotificationListenerService` (пересылка уведомлений и метаданных/управления музыкой на ESP32 по BLE) + фильтр приложений.
- Перенести отображение батареи / телеметрии VESC (чип/виджет поверх карты или в панели).

#### Этап 3 — Настройки устройства
- Добавить экран подключения/сопряжения с ESP32-P4 и базовые настройки дисплея (яркость, поворот и т.д.).
- Тяжёлые сервисные функции (Lisp-редактор, AI-агент, USB-прошивка, файловый менеджер) оставить в **VESC Display Lite**, не перегружая навигатор.

---

## Формат работы

Сначала составь детальный план изменений по файлам для **Задачи 1** и **Задачи 2** (с указанием конкретных классов и точек интеграции в `cycleway` и `flutter-application`), и только после подтверждения начинай править код.
