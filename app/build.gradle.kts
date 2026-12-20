plugins {
    id("com.android.application")
}

android {
    namespace = "net.dvrlive"
    compileSdk = 36

    defaultConfig {
        applicationId = "net.dvrlive"
        minSdk = 26
        targetSdk = 36
        versionCode = 1
        versionName = "0.1"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            // Signed with the debug key so the APK installs directly (personal use).
            signingConfig = signingConfigs.getByName("debug")
        }
    }
}
