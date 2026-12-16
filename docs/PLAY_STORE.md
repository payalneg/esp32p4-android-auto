# VESC Display Bridge — Google Play release

Sideload and Play are **two builds of the same Flutter app** with different
application IDs, manifests and dart-defines:

| | Sideload (`scripts\build_app.bat`) | Google Play (`scripts\build_play.bat`) |
|---|---|---|
| applicationId | `com.vescdisplay.lite` | `com.vescdisplay.bridge` |
| App label | VESC Display Bridge | VESC Display Bridge |
| Signing | debug key (installs over old Lite builds) | upload key (`android\key.properties`) |
| Output | `app-release.apk` | `app-release.aab` (or `--apk`) |
| `PLAY_STORE` dart-define | off (battery-optimisation tile shown, prompt asked) | on (tile hidden, prompt skipped) |
| `PLAY_ADS` dart-define | off (no ads SDK in the APK) | on (AdMob banner + UMP consent) |
| Manifest | full (`QUERY_ALL_PACKAGES`, `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`) | both permissions removed (`src/playStore`, `src/playAds`) |

## One-time setup

1. **Upload key** (keep it safe; Play App Signing holds the real signing key):

   ```powershell
   & "$env:JAVA_HOME\bin\keytool" -genkeypair -v -keystore build\upload-keystore.jks `
       -alias upload -keyalg RSA -keysize 2048 -validity 10000
   ```

   Then create `flutter-application\android\key.properties` (gitignored):

   ```properties
   storeFile=D:/work/esp32p4-android-auto/build/upload-keystore.jks
   storePassword=...
   keyAlias=upload
   keyPassword=...
   ```

   Use **forward slashes** (or doubled backslashes) in `storeFile`: the file is
   read as a Java `.properties` file, where `\` is an escape character.

2. **AdMob IDs** in the repo root `.env`:

   ```dotenv
   VESC_ADMOB_APP_ID=ca-app-pub-XXXXXXXXXXXXXXXX~XXXXXXXXXX
   VESC_ADMOB_BANNER_ID=ca-app-pub-XXXXXXXXXXXXXXXX/XXXXXXXXXX
   ```

   The Gradle build refuses test IDs (`ca-app-pub-3940256099942544…`) in a
   production build and requires both IDs to be set (or neither, with `--no-ads`).

## Build

```bat
scripts\build_play.bat                  :: signed AAB -> flutter-application\build\app\outputs\bundle\release\app-release.aab
scripts\build_play.bat --apk            :: same build as an APK, for testing on a phone
scripts\build_play.bat --test-ads       :: Google sample AdMob IDs (no .env needed)
scripts\build_play.bat --no-ads         :: Play build without the ads SDK
scripts\build_play.bat --debug --test-ads            :: debug APK, ads are a stub placeholder, no upload key needed
scripts\build_play.bat --debug --test-ads --real-ads :: debug APK with real AdMob test ads + UMP flow
```

`--test-ads` sets `VESC_PLAY_ADMOB_TEST=true`; the Gradle script substitutes
the official test app/banner unit IDs and the UMP test flow is used.

`--debug` builds the Play flavor as a debug APK (`applicationId`
`com.vescdisplay.bridge`, `PLAY_STORE=true`) without requiring the upload
key — release signing is skipped for debug builds. On a debug build the
Settings banner renders a dashed "Ad placeholder (debug build)" box and never
initialises the AdMob SDK or UMP; pass `--real-ads` to load real (test) ads
and exercise the consent flow.

## What the Play build changes

* `android\app\src\adsDisabled\kotlin\...\BridgeAds.kt` vs
  `src\adsEnabled\kotlin\...\BridgeAds.kt` — source-set switch, so no ads SDK
  code exists in the sideload APK at all.
* `android\app\src\playStore\AndroidManifest.xml` (no ads) or
  `src\playAds\AndroidManifest.xml` (ads: adds the AdMob `APPLICATION_ID`
  meta-data and delayed measurement) are merged for the release variant.
* `lib\ui\settings_screen.dart` puts `PlayAdBanner` in `bottomNavigationBar`
  only when `PLAY_ADS=true`; the banner hides itself when UMP says ads cannot
  be requested, and offers "Ad privacy options" when the CMP requires it.
* `lib\ui\display_settings_screen.dart` shows the Notification access
  disclosure dialog before opening the system listener settings, and hides
  the battery-optimization tile; `lib\main.dart` skips the battery prompt.

## Play Console checklist

* App name: **VESC Display Bridge**; package `com.vescdisplay.bridge`.
* Ads: "Contains ads" — yes (banner on the Settings screen, AdMob).
* Data safety: no data collected or shared by the developer; notifications
  stay between the phone, Bluetooth and the user's head unit. The AdMob SDK
  collects device/usage data for advertising — declare it accordingly.
* Permissions: Bluetooth (connect/scan, neverForLocation), notifications,
  foreground service (connectedDevice), internet. `QUERY_ALL_PACKAGES` and
  `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS` are stripped from the Play manifest.
* Notification access (NotificationListenerService) is the core feature — the
  prominent disclosure dialog is shown before opening the system settings.
* Privacy policy URL: `https://…` (host the text in `docs/` or the repo wiki).
