import java.util.Properties

plugins {
    id("com.android.application")
    id("kotlin-android")
    // The Flutter Gradle Plugin must be applied after the Android and Kotlin Gradle plugins.
    id("dev.flutter.flutter-gradle-plugin")
}

val playStoreBuild = providers.environmentVariable("VESC_PLAY_STORE_BUILD").orNull == "true" || providers.gradleProperty("playStoreBuild").orNull == "true"

val testAds = playStoreBuild && (providers.environmentVariable("VESC_PLAY_ADMOB_TEST").orNull == "true" || providers.gradleProperty("playAdmobTest").orNull == "true")
val adsAppId = providers.environmentVariable("VESC_ADMOB_APP_ID").orNull
val adsUnitId = providers.environmentVariable("VESC_ADMOB_BANNER_ID").orNull
val productionAds = playStoreBuild && !testAds && adsAppId != null && adsUnitId != null
val adsEnabled = testAds || productionAds
if (playStoreBuild && !testAds) {
    require((adsAppId == null) == (adsUnitId == null)) { "Set both AdMob IDs or neither." }
}
if (productionAds) {
    require(adsAppId!!.matches(Regex("ca-app-pub-[0-9]{16}~[0-9]{10}")) &&
        adsUnitId!!.matches(Regex("ca-app-pub-[0-9]{16}/[0-9]{10}")) &&
        !adsAppId.startsWith("ca-app-pub-3940256099942544") &&
        !adsUnitId.startsWith("ca-app-pub-3940256099942544")) {
        "Production requires valid, non-test AdMob IDs."
    }
}

// Play Store upload key. Create android/key.properties (gitignored):
//   storeFile=/absolute/path/to/upload-keystore.jks
//   storePassword=...
//   keyAlias=upload
//   keyPassword=...
// The sideload build keeps the debug key so it installs over an existing
// com.vescdisplay.lite copy; the Play build uses the new applicationId
// com.vescdisplay.bridge and must be signed with the upload key.
val keystorePropertiesFile = rootProject.file("key.properties")
val keystoreProperties = Properties().apply {
    if (keystorePropertiesFile.exists()) {
        keystorePropertiesFile.inputStream().use { load(it) }
    }
}
val hasReleaseKey = keystorePropertiesFile.exists()
// Only Play *release* builds need the upload key; a debug Play build signs
// with the debug key and is just for testing UI/flows (see build_play.bat --debug).
val buildingRelease = gradle.startParameter.taskNames.any {
    it.contains("release", ignoreCase = true)
}
if (playStoreBuild && buildingRelease) {
    require(hasReleaseKey) {
        "Play Store build needs android/key.properties (upload key). See docs/PLAY_STORE.md."
    }
}

android {
    sourceSets.getByName("main").java.srcDir(
        if (adsEnabled) "src/adsEnabled/kotlin" else "src/adsDisabled/kotlin"
    )
    if (playStoreBuild) {
        // Both release and debug use the Play manifest overlay: release so the
        // store build strips QUERY_ALL_PACKAGES / battery-optimisation, debug so
        // `--debug --real-ads` has the AdMob APPLICATION_ID meta-data too.
        val playManifest = if (adsEnabled) "src/playAds/AndroidManifest.xml" else "src/playStore/AndroidManifest.xml"
        sourceSets.getByName("release").manifest.srcFile(playManifest)
        sourceSets.getByName("debug").manifest.srcFile(playManifest)
    }
    namespace = "com.aabridge.aa_bridge"
    // flutter_tts 4.2.5 requires API 36 even when using Flutter 3.29's SDK 35 default.
    compileSdk = 36
    // flutter_local_notifications drags in a desugar dep that requires NDK 27.
    ndkVersion = "27.0.12077973"

    packaging {
        jniLibs {
            // Keep native libs compressed. From minSdk 23 up AGP stores them
            // uncompressed so the system can map them straight from the APK,
            // which doubled the file (31 → 60 MB) — and release APKs are
            // committed to this repo. Extraction at install is the old, fine
            // behaviour.
            useLegacyPackaging = true
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_11
        targetCompatibility = JavaVersion.VERSION_11
        // Required by flutter_local_notifications on minSdk < 26 — pulls
        // ZoneId/LocalDateTime back into the older Android runtime.
        isCoreLibraryDesugaringEnabled = true
    }

    kotlinOptions {
        jvmTarget = JavaVersion.VERSION_11.toString()
    }

    defaultConfig {
        // Ships alongside VESC Display Navigator (com.vescdisplay.navigator),
        // so the two can be installed on the same phone.
        applicationId = if (playStoreBuild) "com.vescdisplay.bridge" else "com.vescdisplay.lite"
        manifestPlaceholders["appLabel"] = "VESC Display Bridge"
        if (adsEnabled) {
            manifestPlaceholders["admobAppId"] =
                if (testAds) "ca-app-pub-3940256099942544~3347511713" else requireNotNull(adsAppId)
            resValue("string", "vesc_admob_banner_id",
                if (testAds) "ca-app-pub-3940256099942544/9214589741" else requireNotNull(adsUnitId))
        }
        // You can update the following values to match your application needs.
        // For more information, see: https://flutter.dev/to/review-gradle-config.
        // 24, not Flutter's default 21: the vendored usb_serial plugin (USB
        // flashing from the phone) declares minSdk 24. Android 7.0 is from 2016.
        minSdk = 24
        targetSdk = if (playStoreBuild) 36 else flutter.targetSdkVersion
        versionCode = flutter.versionCode
        versionName = flutter.versionName
    }

    signingConfigs {
        if (hasReleaseKey) {
            create("release") {
                keyAlias = keystoreProperties.getProperty("keyAlias")
                keyPassword = keystoreProperties.getProperty("keyPassword")
                storeFile = file(keystoreProperties.getProperty("storeFile"))
                storePassword = keystoreProperties.getProperty("storePassword")
            }
        }
    }

    buildTypes {
        release {
            // Play: upload key (required, see above). Sideload: debug key so
            // updates install over an already-installed com.vescdisplay.lite.
            signingConfig = if (hasReleaseKey) {
                signingConfigs.getByName("release")
            } else {
                signingConfigs.getByName("debug")
            }
        }
    }
}

dependencies {
    if (adsEnabled) {
        implementation("com.google.android.gms:play-services-ads:25.5.0")
        implementation("com.google.android.ump:user-messaging-platform:4.0.0")
    }
    implementation("androidx.core:core-ktx:1.13.1")
    coreLibraryDesugaring("com.android.tools:desugar_jdk_libs:2.1.4")
}

flutter {
    source = "../.."
}
