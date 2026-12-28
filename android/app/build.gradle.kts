plugins {
    id("com.android.application")
}

// One version for the whole project (Android and Windows): ../VERSION, e.g. 0.2.0.
// Test builds can override it (-PversionOverride=…) and the update source (-PupdateApi=…).
val appVersion = providers.gradleProperty("versionOverride").orNull
    ?: rootDir.resolve("../VERSION").readText().trim()
val updateApi = providers.gradleProperty("updateApi").orNull
    ?: "https://api.github.com/repos/AliasGprime/HibouDeNuitDVR/releases/latest"
val appVersionCode = appVersion.split('.').map { it.toInt() }.let { (a, b, c) -> a * 10000 + b * 100 + c }

android {
    namespace = "net.dvrlive"
    compileSdk = 36

    // The page that plays YouTube, shared by the three versions.
    sourceSets["main"].assets.srcDir("../../player")

    buildFeatures {
        resValues = true
    }

    defaultConfig {
        applicationId = "net.dvrlive"
        minSdk = 26
        targetSdk = 36
        versionCode = appVersionCode
        versionName = appVersion
        resValue("string", "update_api_url", updateApi)
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            // Signed with the debug key so the APK installs directly (personal use).
            signingConfig = signingConfigs.getByName("debug")
        }
    }
}
