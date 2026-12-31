import groovy.json.JsonSlurper
import org.gradle.api.tasks.UntrackedTask
import org.gradle.process.ExecOperations
import javax.inject.Inject

plugins {
    id("com.android.application") version "9.5.3"
}

@UntrackedTask(because = "ESPHome resolves !include and !secret files and Ninja tracks native changes")
abstract class CompileESPHome @Inject constructor(private val exec: ExecOperations) : DefaultTask() {
    @get:Internal abstract val ndk: DirectoryProperty
    @get:Input abstract val minSdk: Property<Int>
    @get:Internal abstract val source: DirectoryProperty
    @get:Internal abstract val dataDir: DirectoryProperty
    @get:InputFile abstract val config: RegularFileProperty
    @get:OutputDirectory abstract val jniLibs: DirectoryProperty

    @TaskAction
    fun compile() {
        val toolchain = ndk.get().dir("toolchains/llvm/prebuilt").asFile
            .listFiles().orEmpty().single { it.isDirectory }
        val target = "aarch64-linux-android${minSdk.get()}"
        val firmware = config.get().asFile
        val root = source.get().asFile
        val data = dataDir.get().asFile
        val flags = "--target=$target -Os -fPIC \"-fmacro-prefix-map=$root=.\""

        // ESPHome's host toolchain uses CXX for both compilation and linking.
        exec.exec {
            workingDir(root)
            environment("PATH", "$toolchain/bin:${System.getenv("PATH")}")
            environment("CC", "clang $flags")
            environment(
                "CXX",
                "clang++ $flags -shared -static-libstdc++ -Qunused-arguments " +
                    "-Wl,-z,defs,-soname,libesphome.so"
            )
            environment.remove("ANDROID_KEYSTORE_PATH")
            environment.remove("ANDROID_KEYSTORE_PASSWORD")
            environment("AR", "llvm-ar")
            environment("ESPHOME_DATA_DIR", data)
            commandLine("uv", "run", "--locked", "esphome", "compile", firmware.absolutePath)
        }
        val build = JsonSlurper().parse(data.resolve("storage/${firmware.name}.json")) as Map<*, *>
        File(build["firmware_bin_path"] as String)
            .copyTo(jniLibs.file("arm64-v8a/libesphome.so").get().asFile, overwrite = true)
    }
}

android {
    namespace = "com.hydaz.myair"
    compileSdk = 36
    ndkVersion = "30.0.16248370"

    defaultConfig {
        applicationId = "com.hydaz.myair"
        minSdk = 31
        targetSdk = 36
        val version = file("../version.txt").readText().trim()
        versionName = version
        val (major, minor, patch) = version.split('.').map(String::toInt)
        versionCode = major * 1_000_000 + minor * 1_000 + patch
    }

    val path = providers.environmentVariable("ANDROID_KEYSTORE_PATH").orNull
    val password = providers.environmentVariable("ANDROID_KEYSTORE_PASSWORD").orNull
    val signer = if (path == null && password == null) {
        signingConfigs.getByName("debug")
    } else {
        require(!path.isNullOrBlank() && !password.isNullOrEmpty()) {
            "Set ANDROID_KEYSTORE_PATH and ANDROID_KEYSTORE_PASSWORD together."
        }
        signingConfigs.create("release") {
            storeFile = file(path)
            storePassword = password
            keyAlias = "release"
            keyPassword = password
        }
    }
    buildTypes.named("release") {
        signingConfig = signer
    }
}

val compileESPHome = tasks.register<CompileESPHome>("compileESPHome") {
    ndk.set(androidComponents.sdkComponents.ndkDirectory)
    minSdk.set(android.defaultConfig.minSdk)
    source.set(layout.projectDirectory)
    dataDir.set(layout.buildDirectory.dir("esphome"))
    config.set(layout.projectDirectory.file(providers.gradleProperty("config")))
}

androidComponents.onVariants { variant ->
    variant.sources.jniLibs!!.addGeneratedSourceDirectory(compileESPHome, CompileESPHome::jniLibs)
}
