import java.util.Properties

plugins {
    id("com.android.application")
}

val generatedAssetsDir = layout.buildDirectory.dir("generated/ga_assets")
val repoRootDir = rootProject.projectDir.parentFile

val localProperties = Properties()
val localPropertiesFile = rootProject.file("local.properties")
if (localPropertiesFile.isFile) {
    localPropertiesFile.inputStream().use { localProperties.load(it) }
}

val localSdkDir = localProperties.getProperty("sdk.dir")?.trim()?.takeIf { it.isNotEmpty() }
    ?: System.getenv("ANDROID_SDK_ROOT")?.trim()?.takeIf { it.isNotEmpty() }
    ?: System.getenv("ANDROID_HOME")?.trim()?.takeIf { it.isNotEmpty() }

val resolvedCompileSdk = run {
    if (localSdkDir != null) {
        val platformsDir = File(localSdkDir, "platforms")
        for (candidate in listOf(34, 35, 36)) {
            if (File(platformsDir, "android-$candidate").isDirectory) {
                return@run candidate
            }
        }
    }
    34
}

val localNdkDir = localProperties.getProperty("ndk.dir")?.trim()?.takeIf { it.isNotEmpty() }
val localCmakeDir = localProperties.getProperty("cmake.dir")?.trim()?.takeIf { it.isNotEmpty() }
val resolvedNdkVersion = run {
    if (localNdkDir != null) {
        val propsFile = File(localNdkDir, "source.properties")
        if (propsFile.isFile) {
            val ndkProps = Properties()
            propsFile.inputStream().use { ndkProps.load(it) }
            val rev = ndkProps.getProperty("Pkg.Revision")?.trim()
            if (!rev.isNullOrEmpty()) {
                return@run rev
            }
        }
    }
    "25.2.9519653"
}

val gaAbi = (project.findProperty("gaAbi") as? String)?.trim()?.takeIf { it.isNotEmpty() }

// 工具链与已装 SDK 对齐。ndkVersion 必须与「实际使用的 NDK 根目录」版本一致：
// - 推荐：local.properties 只写 sdk.dir，不要写 ndk.dir，在 SDK Manager 安装与下面版本号一致的 NDK（如 25.2.9519653）。
// - 若必须沿用 Unity 自带 NDK：在 local.properties 配置 ndk.dir，本脚本会自动读取 source.properties 的 Pkg.Revision。
android {
    namespace = "com.gaengine.app"
    compileSdk = resolvedCompileSdk

    ndkVersion = resolvedNdkVersion

    defaultConfig {
        applicationId = "com.gaengine.app"
        minSdk = 24
        targetSdk = 34
        versionCode = 1
        versionName = "0.1"

        ndk {
            if (gaAbi != null) {
                abiFilters += listOf(gaAbi)
            } else {
                abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
            }
        }

        externalNativeBuild {
            cmake {
                cppFlags += "-std=c++17"
                val cmakeArgs = mutableListOf("-DANDROID_STL=c++_shared")
                val vulkanSdk = System.getenv("VULKAN_SDK")
                if (!vulkanSdk.isNullOrBlank()) {
                    cmakeArgs += "-DGA_VULKAN_SDK=$vulkanSdk"
                }
                arguments += cmakeArgs
            }
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    sourceSets["main"].assets.srcDirs(
        "src/main/assets",
        generatedAssetsDir.get().asFile
    )

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            if (localCmakeDir == null) {
                version = "3.22.1"
            }
        }
    }
}

val prepareVulkanAssets by tasks.registering(Exec::class) {
    val script = File(repoRootDir, "tools/compile_android_vulkan_shaders.ps1")
    val outDir = generatedAssetsDir.get().asFile
    inputs.dir(File(repoRootDir, "dev/data/shader/dx11"))
    inputs.file(script)
    outputs.dir(outDir)
    commandLine(
        "powershell",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        script.absolutePath,
        "-OutputAssetsDir",
        outDir.absolutePath
    )
}

tasks.named("preBuild") {
    dependsOn(prepareVulkanAssets)
}

dependencies {
    implementation("androidx.appcompat:appcompat:1.6.1")
}
