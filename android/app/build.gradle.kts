plugins {
    id("com.android.application")
}

// 工具链与已装 SDK 对齐。ndkVersion 必须与「实际使用的 NDK 根目录」版本一致：
// - 推荐：local.properties 只写 sdk.dir，不要写 ndk.dir，在 SDK Manager 安装与下面版本号一致的 NDK（如 25.2.9519653）。
// - 若必须沿用 Unity 自带 NDK：保留 ndk.dir 指向 Unity，并把 ndkVersion 改为 Unity 目录名版本，例如 "23.1.7779620"。
android {
    namespace = "com.gaengine.app"
    compileSdk = 34

    ndkVersion = "25.2.9519653"

    defaultConfig {
        applicationId = "com.gaengine.app"
        minSdk = 24
        targetSdk = 34
        versionCode = 1
        versionName = "0.1"

        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }

        externalNativeBuild {
            cmake {
                cppFlags += "-std=c++17"
                arguments += listOf("-DANDROID_STL=c++_shared")
            }
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_11
        targetCompatibility = JavaVersion.VERSION_11
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
}

dependencies {
    implementation("androidx.appcompat:appcompat:1.6.1")
}
