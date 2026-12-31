// Built by scripts/test-google.sh. Google's own libraries, as apps have them.
plugins { id("com.android.application") version "9.5.3" }
layout.buildDirectory = file("../../build/test-google/app")
android {
    namespace = "dce.google"
    compileSdk { version = release(37) }
    defaultConfig { applicationId = "dce.google"; minSdk = 24; targetSdk = 35 }
    compileOptions { sourceCompatibility = JavaVersion.VERSION_17; targetCompatibility = JavaVersion.VERSION_17 }
}
dependencies {
    implementation("com.google.android.gms:play-services-base:18.11.1")
    implementation("com.google.android.gms:play-services-location:21.4.0")
    implementation("com.google.android.gms:play-services-maps:20.1.0")
    implementation("com.google.android.gms:play-services-auth:21.4.0")    // the last ones with GoogleSignIn, which most apps use
}
