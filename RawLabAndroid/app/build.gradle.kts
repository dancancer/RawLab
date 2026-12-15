import com.android.build.api.dsl.AndroidSourceSet
import com.android.build.api.dsl.VariantDimension
import java.security.MessageDigest
import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

val repo = rootDir.parentFile
fun flag(name: String, default: Boolean): Boolean = providers.gradleProperty(name).map { value ->
    value.toBooleanStrictOrNull() ?: throw GradleException("$name must be true or false")
}.orElse(default).get()

// ============================================================================
//  使用统计 SDK 的去留
//  正式包默认携带阿里云 RUM SDK（env=PROD）；离线打包才显式 -PrawlabRumRelease=false。
//  Debug 默认不带 SDK；-PrawlabRumLocal=true 是本地验证路径：Debug 带 SDK、env=LOCAL、
//  独立包名与同意存储、默认不开启（只由探针或手动开关发送）。两个开关互不影响。
// ============================================================================
val rawlabRumLocal = flag("rawlabRumLocal", false)
val rawlabRumRelease = flag("rawlabRumRelease", true)

// 版本与 SHA-256 只写在 scripts/rum-sdk.env（下载脚本同读）；AAR 不进 Git，放主工作区共享缓存，
// 位置由仓库的 scripts/rum/shared-cache.sh 决定（worktree 里也指向主工作区）
val rumSdkPin = Properties().apply { rootDir.resolve("scripts/rum-sdk.env").reader().use(::load) }
val rumSdkVersion: String = rumSdkPin.getProperty("RUM_ANDROID_VERSION")
val rumSdkSha256: String = rumSdkPin.getProperty("RUM_ANDROID_SHA256")
val rumCacheRoot = providers.exec {
    commandLine("bash", "-c", "source \"\$0\" && printf %s \"\$RUM_CACHE_ROOT\"", repo.resolve("scripts/rum/shared-cache.sh").path)
}.standardOutput.asText

fun File.sha256(): String = MessageDigest.getInstance("SHA-256").digest(readBytes())
    .joinToString("") { byte -> "%02x".format(byte) }

// 只在真正需要 SDK 的变体解析依赖时才检查，Debug/CI 不受影响；缺失或不符即失败，不悄悄出没统计的包
val verifiedRumSdk = provider {
    val aar = File(rumCacheRoot.get(), "android/$rumSdkVersion/alibabacloud-android-rum-sdk-$rumSdkVersion.aar")
    val fetch = "Fetch it with `bash scripts/fetch-rum-sdk.sh`, or build an offline release with -PrawlabRumRelease=false."
    if (!aar.isFile) throw GradleException("Aliyun RUM Android SDK $rumSdkVersion is missing at $aar. $fetch")
    if (aar.sha256() != rumSdkSha256) throw GradleException("Unexpected SHA-256 for $aar. Delete it. $fetch")
    aar
}

// 统计的构建差异只有两处：BuildConfig 里的存储/环境/默认值，和 UsageTransportFactory 的来源目录
fun VariantDimension.usageProfile(preferences: String, environment: String, defaultEnabled: Boolean) {
    buildConfigField("String", "USAGE_PREFERENCES", "\"$preferences\"")
    buildConfigField("String", "RUM_ENVIRONMENT", "\"$environment\"")
    buildConfigField("boolean", "USAGE_DEFAULT_ENABLED", "$defaultEnabled")
}
fun AndroidSourceSet.usageTransport(withSdk: Boolean) {
    val root = if (withSdk) "src/rum" else "src/nosdk"
    java.srcDir("$root/java")
    assets.srcDir("$root/assets")
}

val testRaw = providers.gradleProperty("rawlabTestRaw").orElse(providers.environmentVariable("RAWLAB_TEST_RAW"))
val testX3f = providers.gradleProperty("rawlabTestX3f").orElse(providers.environmentVariable("RAWLAB_TEST_X3F"))
val testRaster = providers.gradleProperty("rawlabTestRaster").orElse(providers.environmentVariable("RAWLAB_TEST_RASTER"))
val testSonyArw6 = providers.gradleProperty("rawlabTestSonyArw6").orElse(providers.environmentVariable("RAWLAB_TEST_SONY_ARW6"))
val testHDRJPEG = providers.gradleProperty("rawlabTestHDRJPEG").orElse(providers.environmentVariable("RAWLAB_TEST_HDR_JPEG"))
val testHDRHEIC = providers.gradleProperty("rawlabTestHDRHEIC").orElse(providers.environmentVariable("RAWLAB_TEST_HDR_HEIC"))
val testProRAW = providers.gradleProperty("rawlabTestProRAW").orElse(providers.environmentVariable("RAWLAB_TEST_PRORAW"))
val rawlabAnalogDir = providers.gradleProperty("rawlabAnalogDir").orElse(providers.environmentVariable("RAWLAB_ANALOG_DIR"))
val analogDirPath = rawlabAnalogDir.orNull?.trim().orEmpty()
// 只有 true 才是正式构建：正式标志与根公钥编进引擎。缺公钥时在配置阶段就失败，不进入任何编译
val rawlabAnalogOfficial = providers.gradleProperty("rawlabAnalogOfficial")
    .orElse(providers.environmentVariable("RAWLAB_ANALOG_OFFICIAL_BUILD")).orNull?.trim() == "true"
val rawlabAnalogRootPubkeys = providers.gradleProperty("rawlabAnalogRootPubkeys")
    .orElse(providers.environmentVariable("RAWLAB_ANALOG_ROOT_PUBKEYS")).orNull?.trim().orEmpty()
if (analogDirPath.isNotEmpty() && rawlabAnalogOfficial && rawlabAnalogRootPubkeys.isEmpty()) {
    throw GradleException("rawlabAnalogRootPubkeys (or RAWLAB_ANALOG_ROOT_PUBKEYS) is required when rawlabAnalogOfficial=true")
}
val testAssets = layout.buildDirectory.dir("generated/rawlabTestAssets")
val prepareTestAssets by tasks.registering(Sync::class) {
    into(testAssets)
    filePermissions { unix("rw-r--r--") }
    from(repo.resolve("lutools/tests/fixtures/jpeg-lossy.dng"))
    from(repo.resolve("lutools/tests/fixtures/bayer-demosaic.dng"))
    from(repo.resolve("lutools/tests/fixtures/hdr-look-linear.cube"))
    from(repo.resolve("lutools/tests/fixtures/hdr/apple-legacy-macos26.jpg"))
    from(repo.resolve("Shared/fixtures/adjustment-presets-v1.json"))
    if (testRaw.isPresent) from(testRaw.get()) { rename { "sample.RAW" } }
    if (testX3f.isPresent) from(testX3f.get()) { rename { "sample.X3F" } }
    if (testRaster.isPresent) from(testRaster.get()) { rename { "sample.jpg" } }
    if (testSonyArw6.isPresent) from(testSonyArw6.get()) { rename { "sony-arw6.ARW" } }
    if (testHDRJPEG.isPresent) from(testHDRJPEG.get()) { rename { "hdr-sample.jpg" } }
    if (testHDRHEIC.isPresent) from(testHDRHEIC.get()) { rename { "hdr-sample.heic" } }
    if (testProRAW.isPresent) from(testProRAW.get()) { rename { "proraw-sample.dng" } }
}
val generatedAssets = layout.buildDirectory.dir("generated/rawlabAssets")
val hdrCodecSources = providers.exec {
    commandLine("python3", repo.resolve("lutools/cmake/hdr_sources.py").path, "--portable")
}.standardOutput.asText.map { text -> text.trim().split(';').map(::File) }
val prepareExternalLuts by tasks.registering {
    doLast {
        val check = ProcessBuilder("python3", repo.resolve("scripts/assets/prepare.py").path, "--group", "luts", "--check", "--quiet")
            .directory(repo)
            .start()
        if (check.waitFor() != 0) {
            val fetch = ProcessBuilder("python3", repo.resolve("scripts/assets/prepare.py").path, "--group", "luts")
                .directory(repo)
                .inheritIO()
                .start()
            if (fetch.waitFor() != 0) {
                throw GradleException("Missing externalized LUT assets; run `python3 scripts/assets/prepare.py --group luts`.")
            }
        }
    }
}
apply(from = "library-notices.gradle.kts")
val prepareAssets by tasks.registering(Sync::class) {
    dependsOn(prepareExternalLuts)
    into(generatedAssets)
    from(repo.resolve("lutools/flog-2-new")) {
        into("films")
        include("*.cube")
        exclude("*FLog2-709*", "*WDR*")
    }
    from(repo.resolve("RawLabMac/Resources/FilmIcons")) { into("artwork"); include("*.png") }
    from(repo.resolve("Shared/BundledLooks")) { into("films"); include("*.cube") }
    from(repo.resolve("Shared/BundledLooks/HDR")) { into("BundledLooks/HDR") }
    from(repo.resolve("Shared/BundledLooks/catalog.json")) { rename { "bundled-looks.json" } }
    from(repo.resolve("Shared/BundledLooks/Artwork")) { into("artwork"); include("*.png") }
    from(repo.resolve("Shared/BundledLooks/NOTICE.md")) { into("licenses"); rename { "Bundled-Looks.md" } }
    from(repo.resolve("Shared/master-recipes.json"))
    from(repo.resolve("RawLabMac/Resources/MasterRecipes")) { into("MasterRecipes"); include("*.cube") }
    from(repo.resolve("RawLabMac/Resources/MasterRecipeIcons")) { into("MasterRecipeIcons"); include("*.png") }
    from(repo.resolve("RawLabMac/Resources")) { include("AppIcon.png") }
    from(repo.resolve("lutools/third_party/lensfun/version_1")) { into("Lensfun"); include("*.xml") }
    from(repo.resolve("lutools/third_party/lensfun")) { into("licenses/lensfun"); include("*.txt", "*.md") }
    from(repo.resolve("lutools/third_party/lensfun/dependency-licenses")) { into("licenses/lensfun"); include("*.txt") }
    from(repo.resolve("lutools/third_party")) { into("licenses"); include("*LICENSE*") }
    from(repo.resolve("lutools/third_party/nikon_he")) {
        into("licenses/nikon-he"); include("README.md", "LICENSE.LGPL-2.1")
    }
    from(repo.resolve("lutools/third_party/nlohmann/LICENSE.MIT")) {
        into("licenses"); rename { "nlohmann-JSON-MIT.txt" }
    }
    from(repo.resolve("lutools/third_party/pugixml/LICENSE.md")) {
        into("licenses"); rename { "pugixml-LICENSE.md" }
    }
    from(repo.resolve("lutools/third_party/dng-sdk")) {
        into("licenses")
        include("*.txt")
        rename { if (it == "Adobe-DNG-SDK-LICENSE.txt") "Adobe-DNG-SDK-1.7.1-LICENSE.txt" else it }
    }
    from(repo.resolve("RawLabMac/Resources/Licenses")) {
        into("licenses"); include("LibRaw-COPYRIGHT", "LibRaw-LICENSE.*", "LibRaw-X3F-BSD.txt",
            "libjpeg-turbo-LICENSE.md", "libjpeg-turbo-README.ijg", "libspng-LICENSE.txt")
    }
    from("src/main/notices") { into("licenses") }
    from(hdrCodecSources.map { it[0] }) { into("licenses/libultrahdr"); include("LICENSE", "LICENSE-*") }
    // uhdr 静态链接其 third_party/image_io（含 BSD 许可的 modp_b64）；文件名与 lutools/cmake/hdr-codec.cmake 一致
    for ((source, name) in listOf(
        "third_party/image_io/LICENSE" to "image_io-LICENSE",
        "third_party/image_io/src/modp_b64/LICENSE" to "modp_b64-LICENSE",
        "adobe-hdr-gain-map-license/NOTICE" to "adobe-hdr-gain-map-NOTICE",
    )) {
        from(hdrCodecSources.map { it[0].resolve(source) }) { into("licenses/libultrahdr"); rename { name } }
    }
    from(hdrCodecSources.map { it[2].resolve("COPYING") }) { into("licenses/libheif") }
    from(hdrCodecSources.map { it[3].resolve("COPYING") }) { into("licenses/libde265") }
    from(hdrCodecSources.map { it[4].resolve("LICENSE") }) { into("licenses/lcms2") }
    from(repo.resolve("LICENSE")) { into("licenses"); rename { "RawLab-GPL-3.0.txt" } }
    from(repo.resolve("LICENSE-ALIYUN-RUM-EXCEPTION")) { into("licenses"); rename { "RawLab-Aliyun-RUM-Exception.txt" } }
    from(repo.resolve("LICENSE-RAWLAB-ANALOG-EXCEPTION")) { into("licenses"); rename { "RawLab-Analog-Exception.txt" } }
    from(repo.resolve("docs/reference/licensing.md")) { into("licenses"); rename { "RawLab-Licensing.md" } }
    from(androidComponents.sdkComponents.ndkDirectory) {
        include("toolchains/llvm/prebuilt/*/sysroot/NOTICE")
        eachFile { path = "licenses/NDK-libcxx-NOTICE" }
        includeEmptyDirs = false
    }
    if (analogDirPath.isNotEmpty()) {
        val analogAssets = File(analogDirPath, "assets")
        if (!analogAssets.isDirectory) {
            throw GradleException("RAWLAB_ANALOG_DIR assets directory not found: $analogAssets")
        }
        from(analogAssets) {
            into("AnalogAssets")
            include("diffusion_catalog.roptics", "film_pack_v3.rfilm")
        }
    }
}
android {
    namespace = "com.rawlab.android"
    compileSdk = 35
    ndkVersion = "27.2.12479018"
    defaultConfig {
        applicationId = "com.rawlab.android"
        minSdk = 26
        targetSdk = 35
        versionCode = 32
        versionName = "0.17.0"
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON", "-DANDROID_STL=c++_shared")
                if (analogDirPath.isNotEmpty()) {
                    // 引擎以 librawlab_analog.so 随 APK 按 ABI 打包（AGP 收集 CMake 构建出的全部共享库），
                    // 核心运行时从 nativeLibraryDir 加载；Pro 构建每次都显式传正式/开发标志。
                    // AGP 会丢掉值为空的 -D 参数，开发构建实际只收到 OFFICIAL_BUILD=OFF；参数不同的配置各用
                    // 一个 .cxx 目录，开发构建不会沿用正式构建缓存里的公钥
                    arguments += listOf(
                        "-DRAWLAB_ANALOG_DIR=${File(analogDirPath).absolutePath}",
                        "-DRAWLAB_ANALOG_OFFICIAL_BUILD=${if (rawlabAnalogOfficial) "ON" else "OFF"}",
                        "-DRAWLAB_ANALOG_ROOT_PUBKEYS=${if (rawlabAnalogOfficial) rawlabAnalogRootPubkeys else ""}",
                    )
                } else {
                    arguments += "-DRAWLAB_ANALOG_DIR="
                }
            }
        }
        usageProfile(preferences = "usage_analytics", environment = "PROD", defaultEnabled = true)
    }
    buildFeatures { compose = true; buildConfig = true }
    buildTypes {
        getByName("release") {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }
    if (rawlabRumLocal) buildTypes.getByName("debug") {
        applicationIdSuffix = ".rumlocal"
        usageProfile(preferences = "usage_analytics_rumlocal", environment = "LOCAL", defaultEnabled = false)
    }
    sourceSets["debug"].usageTransport(withSdk = rawlabRumLocal)
    sourceSets["release"].usageTransport(withSdk = rawlabRumRelease)
    // 实网验证探针要直接调用 SDK 适配层，只随本地验证构建编译
    if (rawlabRumLocal) sourceSets["androidTest"].java.srcDir("src/localAndroidTest/java")
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    externalNativeBuild { cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.22.1" } }
    sourceSets["main"].assets.srcDir(generatedAssets)
    sourceSets["debug"].assets.srcDir(layout.buildDirectory.dir("generated/x3fNotices/Debug"))
    sourceSets["release"].assets.srcDir(layout.buildDirectory.dir("generated/x3fNotices/Release"))
    sourceSets["androidTest"].assets.srcDir(testAssets)
    packaging {
        resources.excludes += listOf(
            "/META-INF/{AL2.0,LGPL2.1}",
            "/META-INF/versions/*/OSGI-INF/MANIFEST.MF",
        )
    }
    // SDK 的 webview-sdk.js 只在给 WebView 注入 H5 采集时读取（2.3.2 字节码核实）；本应用没有 WebView，
    // h5 采集也已关闭，不打包。前半段是 aapt 的默认忽略规则，原样保留；roptics/rfilm 保持未压缩以便 openFd 校验长度。
    androidResources {
        ignoreAssetsPattern = "!.svn:!.git:!.ds_store:!*.scc:.*:<dir>_*:!CVS:!thumbs.db:!picasa.ini:!*~:!webview-sdk.js"
        noCompress += listOf("roptics", "rfilm")
    }
    testOptions { unitTests.isReturnDefaultValues = true }
}

val hostCameraJniDir = layout.buildDirectory.dir("host-jni")
val hostCameraJniLib = hostCameraJniDir.map { it.file(System.mapLibraryName("rawlab-jni")) }

val compileHostCameraJni by tasks.registering {
    val repoRoot = rootProject.projectDir.parentFile
    val sqlite3C = File(repoRoot, "lutools/third_party/sqlite3/sqlite3.c")
    val sqlite3Dir = File(repoRoot, "lutools/third_party/sqlite3")
    val pugixmlCpp = File(repoRoot, "lutools/third_party/pugixml/pugixml.cpp")
    val pugixmlDir = File(repoRoot, "lutools/third_party/pugixml")
    val thirdPartyDir = File(repoRoot, "lutools/third_party")
    val lutoolsCppSources = listOf(
        File(repoRoot, "lutools/src/platform/file_lock.cpp"),
        File(repoRoot, "lutools/src/core/atomic_output_transaction.cpp"),
        File(repoRoot, "lutools/src/core/pinned_source_file.cpp"),
        File(repoRoot, "lutools/src/core/edit_store_sqlite.cpp"),
        File(repoRoot, "lutools/src/core/camera_input_profile.cpp"),
        File(repoRoot, "lutools/src/core/white_balance.cpp"),
        File(repoRoot, "lutools/src/core/lut_compatibility.cpp"),
        File(repoRoot, "lutools/src/core/lut_parser.cpp"),
        File(repoRoot, "lutools/src/core/xmp_import.cpp"),
        File(repoRoot, "lutools/src/core/cpu_executor.cpp"),
        File(repoRoot, "lutools/src/core/color_converter.cpp"),
        File(repoRoot, "lutools/src/core/photo_color.cpp"),
        File(repoRoot, "lutools/src/core/photo_tone_controls.cpp"),
        File(repoRoot, "lutools/src/core/photo_atmosphere.cpp"),
        File(repoRoot, "lutools/src/core/photo_color_grading.cpp"),
        File(repoRoot, "lutools/src/core/photo_calibration.cpp"),
        File(repoRoot, "lutools/src/core/photo_point_color.cpp"),
        File(repoRoot, "lutools/src/core/photo_selective_color.cpp"),
        File(repoRoot, "lutools/src/core/photo_bw_mixer.cpp"),
        File(repoRoot, "lutools/src/core/photo_sharpen_v2.cpp"),
        File(repoRoot, "lutools/src/core/photo_defringe.cpp"),
        File(repoRoot, "lutools/src/core/photo_local_masks.cpp"),
        File(repoRoot, "lutools/src/core/photo_spot_heal.cpp"),
        File(repoRoot, "lutools/src/core/photo_geometry.cpp"),
        File(repoRoot, "lutools/src/core/photo_effects.cpp"),
        File(repoRoot, "lutools/src/core/photo_tone_curve.cpp"),
        File(repoRoot, "lutools/src/core/edit_recipe_core.cpp"),
        File(repoRoot, "lutools/src/ffi/edit_recipe.cpp"),
        File(repoRoot, "lutools/src/core/adjustment_transfer.cpp"),
        File(repoRoot, "lutools/src/core/ai_model_package.cpp"),
        File(repoRoot, "lutools/src/core/batch_journal.cpp"),
        File(repoRoot, "lutools/src/core/diagnostics.cpp"),
        File(repoRoot, "lutools/src/core/sony_ptpip.cpp"),
        File(repoRoot, "lutools/src/core/sony_ptpip_session.cpp"),
        File(repoRoot, "lutools/src/ffi/store_c.cpp"),
        File(repoRoot, "lutools/src/ffi/domain_c.cpp"),
        File(repoRoot, "lutools/src/ffi/inspection_c.cpp"),
        File(repoRoot, "lutools/src/ffi/sony_ptpip_c.cpp"),
        File(repoRoot, "lutools/src/ffi/sony_ptpip_session_c.cpp"),
        File(repoRoot, "lutools/src/ffi/xmp_c.cpp"),
        File(repoRoot, "lutools/src/core/inspection_overlay.cpp"),
    )
    val hostShimCpp = rootProject.file("tests/host_jni/host_blob_shim.cpp")
    val jniHostSources = listOf(
        file("src/main/cpp/jni_camera_protocol.cpp"),
        file("src/main/cpp/jni_camera_focus.cpp"),
        file("src/main/cpp/jni_inspection.cpp"),
        file("src/main/cpp/jni_store.cpp"),
        file("src/main/cpp/jni_domain.cpp"),
        file("src/main/cpp/jni_sony_session.cpp"),
        file("src/main/cpp/jni_xmp.cpp"),
        file("src/main/cpp/jni_input_profile.cpp"),
    )
    val jniHeaders = listOf(
        file("src/main/cpp/jni_camera_common.h"),
        file("src/main/cpp/jni_utf8_helper.h"),
        File(repoRoot, "lutools/include/sony2fuji/ffi/sony2fuji_c.h"),
        rootProject.file("tests/host_jni/libraw/libraw_types.h"),
    )
    val includeDir = File(repoRoot, "lutools/include")
    val srcDir = File(repoRoot, "lutools/src")

    inputs.files(sqlite3C, pugixmlCpp, lutoolsCppSources, hostShimCpp, jniHostSources, jniHeaders)
    inputs.property("osName", System.getProperty("os.name").orEmpty())
    inputs.property("osArch", System.getProperty("os.arch").orEmpty())
    outputs.file(hostCameraJniLib)

    doLast {
        val osName = System.getProperty("os.name").orEmpty().lowercase()
        val osArch = System.getProperty("os.arch").orEmpty().lowercase()
        val osInclude = when {
            osName.contains("mac") || osName.contains("darwin") -> "darwin"
            osName.contains("linux") -> "linux"
            else -> throw GradleException("Unsupported host OS for compileHostCameraJni: $osName")
        }
        val javaHomeCandidates = listOfNotNull(
            System.getProperty("java.home")?.let(::File),
            System.getProperty("java.home")?.let(::File)?.parentFile,
            System.getenv("JAVA_HOME")?.takeIf { it.isNotBlank() }?.let(::File),
        )
        val jdkHome = javaHomeCandidates.firstOrNull { File(it, "include/jni.h").isFile }
            ?: throw GradleException(
                "Could not locate JDK headers (include/jni.h) in ${javaHomeCandidates.map { it.absolutePath }}",
            )
        val pathDirs = (System.getenv("PATH")?.split(File.pathSeparator) ?: emptyList()) +
            listOf("/usr/bin", "/opt/homebrew/bin", "/usr/local/bin")
        val cCompiler = System.getenv("CC")?.takeIf { it.isNotBlank() }
            ?: listOf("clang", "gcc", "cc")
                .firstNotNullOfOrNull { name ->
                    pathDirs.asSequence()
                        .filter { it.isNotBlank() }
                        .map { File(it, name) }
                        .firstOrNull { it.isFile && it.canExecute() }
                        ?.absolutePath
                }
            ?: throw GradleException("No C compiler found (CC/clang/gcc/cc) for compileHostCameraJni")
        val compiler = System.getenv("CXX")?.takeIf { it.isNotBlank() }
            ?: listOf("clang++", "g++", "c++")
                .firstNotNullOfOrNull { name ->
                    pathDirs.asSequence()
                        .filter { it.isNotBlank() }
                        .map { File(it, name) }
                        .firstOrNull { it.isFile && it.canExecute() }
                        ?.absolutePath
                }
            ?: throw GradleException("No C++ compiler found (CXX/clang++/g++/c++) for compileHostCameraJni")

        val outFile = hostCameraJniLib.get().asFile
        outFile.parentFile.mkdirs()
        val sqliteObj = File(outFile.parentFile, "sqlite3.o")
        val pugixmlObj = File(outFile.parentFile, "pugixml.o")

        val archFlags = if (osInclude == "darwin") {
            when {
                osArch == "aarch64" || osArch == "arm64" -> listOf("-arch", "arm64")
                osArch == "x86_64" || osArch == "amd64" -> listOf("-arch", "x86_64")
                else -> emptyList()
            }
        } else {
            emptyList()
        }

        val cCmd = mutableListOf(
            cCompiler,
            "-std=c11",
            "-O2",
            "-fPIC",
            "-w",
            "-DSQLITE_THREADSAFE=1",
            "-DSQLITE_OMIT_LOAD_EXTENSION=1",
            "-DSQLITE_DEFAULT_MEMSTATUS=0",
            "-DSQLITE_DQS=0",
        ) + archFlags + listOf(
            "-I${sqlite3Dir.absolutePath}",
            "-c",
            sqlite3C.absolutePath,
            "-o",
            sqliteObj.absolutePath,
        )
        val cProc = ProcessBuilder(cCmd).redirectErrorStream(true).start()
        val cOut = cProc.inputStream.bufferedReader().readText()
        if (cProc.waitFor() != 0) {
            throw GradleException("compileHostCameraJni (sqlite3.c) failed:\n$cOut")
        }

        val pugiCmd = mutableListOf(
            compiler,
            "-std=c++17",
            "-O2",
            "-fPIC",
            "-w",
        ) + archFlags + listOf(
            "-I${pugixmlDir.absolutePath}",
            "-c",
            pugixmlCpp.absolutePath,
            "-o",
            pugixmlObj.absolutePath,
        )
        val pugiProc = ProcessBuilder(pugiCmd).redirectErrorStream(true).start()
        val pugiOut = pugiProc.inputStream.bufferedReader().readText()
        if (pugiProc.waitFor() != 0) {
            throw GradleException("compileHostCameraJni (pugixml.cpp) failed:\n$pugiOut")
        }

        val cmd = (listOf(
            compiler,
            "-std=c++17",
            "-O2",
            "-shared",
            "-fPIC",
            "-Wall",
            "-Wextra",
        ) + archFlags + listOf(
            "-I${includeDir.absolutePath}",
            "-I${srcDir.absolutePath}",
            "-I${file("src/main/cpp").absolutePath}",
            "-I${rootProject.file("tests/host_jni").absolutePath}",
            "-I${sqlite3Dir.absolutePath}",
            "-I${pugixmlDir.absolutePath}",
            "-I${thirdPartyDir.absolutePath}",
            "-I${File(jdkHome, "include").absolutePath}",
            "-I${File(jdkHome, "include/$osInclude").absolutePath}",
            sqliteObj.absolutePath,
            pugixmlObj.absolutePath,
            hostShimCpp.absolutePath,
        )).toMutableList()
        cmd += lutoolsCppSources.map { it.absolutePath }
        cmd += jniHostSources.map { it.absolutePath }
        if (osInclude == "darwin") {
            cmd += listOf("-framework", "CoreFoundation", "-lz")
        } else {
            cmd += listOf("-lpthread", "-ldl", "-lm", "-lz")
        }
        cmd += listOf(
            "-o",
            outFile.absolutePath,
        )
        val proc = ProcessBuilder(cmd).redirectErrorStream(true).start()
        val output = proc.inputStream.bufferedReader().readText()
        val exitCode = proc.waitFor()
        if (exitCode != 0) {
            throw GradleException("compileHostCameraJni failed (exit $exitCode):\n$output")
        }
    }
}

tasks.withType<Test>().configureEach {
    dependsOn(compileHostCameraJni)
    systemProperty("java.library.path", hostCameraJniDir.get().asFile.absolutePath)
}

tasks.named("preBuild").configure { dependsOn(prepareAssets) }
// Native archives carry Rust and decoder notices; package the notices from the same ABI build.
for (variant in listOf("Debug", "Release")) {
    tasks.matching { it.name == "merge${variant}Assets" }.configureEach {
        dependsOn("externalNativeBuild$variant")
    }
}
// 依赖许可清单作为生成的 assets 源挂到每个应用变体：debug 与 release 的许可对话框都显示它，
// AGP 把它接到合并 assets 的任务上并带上对生成任务的依赖（lint 不读生成的 assets）；JVM 单元测试不触发它。
androidComponents {
    onVariants { variant ->
        variant.sources.assets?.addGeneratedSourceDirectory(tasks.named("generateLibraryNotices")) { task ->
            task.extensions.getByName("outputDirectory") as DirectoryProperty
        }
    }
}
tasks.matching {
    it.name.endsWith("AndroidTestAssets") || it.name.endsWith("AndroidTestLintModel") ||
        (it.name.startsWith("lintAnalyze") && it.name.endsWith("AndroidTest"))
}.configureEach { dependsOn(prepareTestAssets) }

dependencies {
    if (rawlabRumLocal) add("debugImplementation", files(verifiedRumSdk))
    if (rawlabRumRelease) add("releaseImplementation", files(verifiedRumSdk))
    implementation(platform("androidx.compose:compose-bom:2025.06.01"))
    implementation("androidx.activity:activity-compose:1.10.1")
    implementation("androidx.exifinterface:exifinterface:1.4.2")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.9.0")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.9.0")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-core")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")
    implementation("com.fasterxml.jackson.core:jackson-core:2.18.3")
    implementation("com.github.mwiede:jsch:2.28.0")
    implementation("com.squareup.okhttp3:okhttp:4.12.0")
    val cameraXVersion = "1.4.2"
    implementation("androidx.camera:camera-core:$cameraXVersion")
    implementation("androidx.camera:camera-camera2:$cameraXVersion")
    implementation("androidx.camera:camera-lifecycle:$cameraXVersion")
    implementation("androidx.camera:camera-view:$cameraXVersion")
    implementation("com.google.zxing:core:3.5.3")
    debugImplementation("androidx.compose.ui:ui-tooling")
    // Keep ActivityScenario helpers in the debug app instead of launching another package.
    debugImplementation("androidx.test:core:1.6.1")
    testImplementation("junit:junit:4.13.2")
    // JVM 合同测试使用真实 JSON parser；设备端继续使用 Android 的 org.json。
    testImplementation("org.json:json:20240303")
    testImplementation("org.apache.sshd:sshd-core:2.14.0")
    testImplementation("org.slf4j:slf4j-nop:2.0.16")
    androidTestImplementation(platform("androidx.compose:compose-bom:2025.06.01"))
    androidTestImplementation("androidx.test.ext:junit:1.2.1")
    androidTestImplementation("androidx.test:runner:1.6.2")
    androidTestImplementation("androidx.compose.ui:ui-test-junit4")
    debugImplementation("androidx.compose.ui:ui-test-manifest")
}
