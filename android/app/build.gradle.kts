import java.util.Properties

plugins {
    id("com.android.application")
}

val repoRootDir = rootProject.projectDir.parentFile
val gaSample = providers.gradleProperty("gaSample").getOrElse("FBXViewer")
require(gaSample == "CharacterSample" || gaSample == "FBXViewer")
val isCharacter = gaSample == "CharacterSample"
val mobileShaderDebug = providers.gradleProperty("gaMobileShaderDebug").getOrElse("false").toBooleanStrict()
require(!mobileShaderDebug || isCharacter) { "gaMobileShaderDebug requires CharacterSample" }
val shaderAssets = layout.buildDirectory.dir(if (isCharacter) "generated/ga_character_shaders" else "generated/ga_assets")
val characterAssets = File(repoRootDir, "intermediate/android/character-assets")
val characterIndex = layout.buildDirectory.dir("generated/ga_character_index")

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
        applicationId = if (isCharacter) "com.gaengine.character" else "com.gaengine.app"
        manifestPlaceholders["gaAppLabel"] = if (isCharacter) "CharacterSample" else "@string/app_name"
        minSdk = 24
        targetSdk = 34
        versionCode = 1
        versionName = "0.1"

        ndk {
            if (gaAbi != null) {
                abiFilters += listOf(gaAbi)
            } else {
                abiFilters += if (isCharacter) listOf("arm64-v8a") else listOf("arm64-v8a", "armeabi-v7a", "x86_64")
            }
        }

        externalNativeBuild {
            cmake {
                cppFlags += "-std=c++17"
                val cmakeArgs = mutableListOf("-DANDROID_STL=c++_shared", "-DGA_ANDROID_SAMPLE=$gaSample")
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
        create("profile") {
            initWith(getByName("release"))
            matchingFallbacks += listOf("release")
            isDebuggable = true
            signingConfig = signingConfigs.getByName("debug")
            externalNativeBuild {
                cmake {
                    arguments += "-DGA_ANDROID_PROFILE=ON"
                }
            }
        }
    }

    sourceSets["main"].assets.setSrcDirs(
        if (isCharacter) listOf(shaderAssets.get().asFile, characterAssets, characterIndex.get().asFile)
        else listOf(file("src/main/assets"), shaderAssets.get().asFile)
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
    val outDir = shaderAssets.get().asFile
    inputs.property("sample", gaSample)
    inputs.property("mobileShaderDebug", mobileShaderDebug)
    if (!isCharacter) inputs.dir(File(repoRootDir, "tests/assets/fbx"))
    System.getenv("VULKAN_SDK")?.let {
        inputs.file(File(it, "Bin/dxc.exe"))
        inputs.files(fileTree(File(it, "Bin")) { include("dxcompiler.dll", "dxil.dll") })
        inputs.file(File(it, "Bin/spirv-val.exe"))
    }
    inputs.dir(File(repoRootDir, "dev/data/shader/dx11"))
    inputs.file(script)
    outputs.dir(outDir)
    // Gradle checks content hashes. Avoid packaging stale shaders after manifest changes.
    doFirst { outDir.deleteRecursively() }
    commandLine(
        "powershell",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        script.absolutePath,
        "-OutputAssetsDir",
        outDir.absolutePath,
        "-ForceRecompile"
    )
    if (isCharacter) args("-SkipFbx", "-MobileRender")
    if (mobileShaderDebug) args("-MobileShaderDebug")
}

// The native loaders enumerate real directories. Ship an index so extraction on
// the Android worker is versioned by content, including offline surface archives.
val prepareCharacterIndex by tasks.registering(Exec::class) {
    val index = characterIndex.get().file("character-index.json").asFile
    // Check the staged bytes against the publication on every Character APK build.
    // The helper only rewrites changed files and invokes the desktop baker if needed.
    commandLine("python", "-B", File(repoRootDir, "tools/prepare_android_character.py").absolutePath,
        "--if-needed", "--apk-index", index.absolutePath)
}

tasks.named("preBuild") {
    dependsOn(prepareVulkanAssets)
    if (isCharacter) dependsOn(prepareCharacterIndex)
}

dependencies {
    implementation("androidx.appcompat:appcompat:1.6.1")
}
