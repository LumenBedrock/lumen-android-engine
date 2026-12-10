// lumen_core_main: mcpelauncher-client/src/main.cpp main() from the point where Linux has set up libc, for the
// guest core (liblumen-core.so, Android x86_64 code inside the host). Log lines are kept as on Linux so the
// logs compare line by line. Left out here: sendfile mode, crash handler, libc/libm setup (host), host libz
// (the NDK's static zlib instead), the JNI AudioDevice (FMOD uses AAudio), imgui menu, glcorepatch (always GLES), file_handler RPC, Xbox Live.
#include <lumen_guest.h>
#include <log.h>
#include <dlfcn.h>
#include <game_window_manager.h>
#include <argparser.h>
#include <mcpelauncher/minecraft_utils.h>
#include <mcpelauncher/minecraft_version.h>
#include <mcpelauncher/path_helper.h>
#include <mcpelauncher/mod_loader.h>
#include <mcpelauncher/linker.h>
#include <minecraft/imported/android_symbols.h>
#include <build_info.h>
#include <FileUtil.h>
#include <properties/property.h>
#include <mcpelauncher/apkinfo.h>
#include "window_callbacks.h"
#include "fake_swappygl.h"
#include "strafe_sprint_patch.h"
#include "jni/jni_support.h"
#include "cpuid.h"
#include "main.h"
#include "fake_looper.h"
#include "fake_window.h"
#include "fake_assetmanager.h"
#include "fake_egl.h"
#include "fake_audio.h"
#include "symbols.h"
#include "core_patches.h"
#include "thread_mover.h"
#include "settings.h"
#include <zlib.h>
#include <android/log.h>
#include <sys/stat.h>
#include <cerrno>
#include <cinttypes>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

static size_t base;
LauncherOptions options;

template <const char** names, class>
class SmartStub;
template <const char** names, size_t... I>
class SmartStub<names, std::integer_sequence<size_t, I...>> {
public:
    template <size_t i>
    static int Add(std::unordered_map<std::string, void*>& android_syms) {
        android_syms.insert({names[i], (void*)+[]() { Log::warn("Main", "Android stub %s called", names[i]); }});
        return 0;
    }
    static void AddAll(std::unordered_map<std::string, void*>& android_syms) {
        int a[] = {Add<I>(android_syms)...};
    }
};

static std::string normalizePath(const std::string& path) {
    if (!path.empty() && path[path.length() - 1] != '/')
        return path + '/';
    return path;
}

static std::string getOptionsPath() {
    return PathHelper::getPrimaryDataDirectory() + "games/com.mojang/minecraftpe/options.txt";
}

static void parseOptions(properties::property_list& properties) {
    std::ifstream propertiesFile(getOptionsPath());
    if(propertiesFile) {
        properties.load(propertiesFile);
    }
}

static void saveOptions(properties::property_list& properties) {
    std::ofstream propertiesFile(getOptionsPath());
    if(propertiesFile.is_open()) {
        properties.save(propertiesFile);
    }
}

static void readOptions() {
    properties::property_list properties(':');
    properties::property<int> leftKey(properties, "keyboard_type_0_key.left", 'A');
    properties::property<int> downKey(properties, "keyboard_type_0_key.back", 'S');
    properties::property<int> rightKey(properties, "keyboard_type_0_key.right", 'D');
    properties::property<int> upKey(properties, "keyboard_type_0_key.forward", 'W');

    properties::property<int> leftKeyFullKeyboard(properties, "keyboard_type_1_key.left", 'A');
    properties::property<int> downKeyFullKeyboard(properties, "keyboard_type_1_key.back", 'S');
    properties::property<int> rightKeyFullKeyboard(properties, "keyboard_type_1_key.right", 'D');
    properties::property<int> upKeyFullKeyboard(properties, "keyboard_type_1_key.forward", 'W');

    properties::property<bool> fullKeyboard(properties, "ctrl_fullkeyboardgameplay", false);

    parseOptions(properties);

    if(leftKey > 512 || downKey > 512 || rightKey > 512 || upKey > 512 || leftKeyFullKeyboard > 512 || downKeyFullKeyboard > 512 || rightKeyFullKeyboard > 512 || upKeyFullKeyboard > 512) {
        Log::trace("BUG", "Launcher Release v1.7.2 might caused corruption reset Direction to WASD");
        leftKey.set('A');
        leftKeyFullKeyboard.set('A');
        downKey.set('S');
        downKeyFullKeyboard.set('S');
        rightKey.set('D');
        rightKeyFullKeyboard.set('D');
        upKey.set('W');
        upKeyFullKeyboard.set('W');
        saveOptions(properties);
    }

    GameOptions::leftKey = leftKey;
    GameOptions::downKey = downKey;
    GameOptions::rightKey = rightKey;
    GameOptions::upKey = upKey;

    GameOptions::leftKeyFullKeyboard = leftKeyFullKeyboard;
    GameOptions::downKeyFullKeyboard = downKeyFullKeyboard;
    GameOptions::rightKeyFullKeyboard = rightKeyFullKeyboard;
    GameOptions::upKeyFullKeyboard = upKeyFullKeyboard;

    GameOptions::fullKeyboard = fullKeyboard;
}

static void writeFile(const char* path, const char* content) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if(f.is_open())
        f << content;
}

// /proc/cpuinfo and /sys/devices/system/cpu/{present,possible} for pytorch/cpuinfo in the game, as main.cpp writes
// them on non-Linux hosts; here through plain Android paths, which the host maps into the data folder
static void createFakeProcSys() {
    for(const char* dir : {"/proc", "/sys", "/sys/devices", "/sys/devices/system", "/sys/devices/system/cpu"}) {
        if(mkdir(dir, 0744) != 0 && errno != EEXIST)
            Log::warn("Launcher", "mkdir %s failed: %s", dir, strerror(errno));
    }
    writeFile("/proc/cpuinfo", R"(processor	: 0
vendor_id	: GenuineIntel
cpu family	: 6
model		: 142
model name	: Intel(R) Core(TM) i7-8550U CPU @ 1.80GHz
stepping	: 10
microcode	: 0xffffffff
cpu MHz		: 1991.999
cache size	: 8192 KB
physical id	: 0
siblings	: 8
core id		: 0
cpu cores	: 4
apicid		: 0
initial apicid	: 0
fpu		: yes
fpu_exception	: yes
cpuid level	: 22
wp		: yes
flags		: fpu vme de pse tsc msr pae mce cx8 apic sep mtrr pge mca cmov pat pse36 clflush mmx fxsr sse sse2 ss ht syscall nx pdpe1gb rdtscp lm constant_tsc rep_good nopl xtopology cpuid pni pclmulqdq vmx ssse3 fma cx16 pcid sse4_1 sse4_2 movbe popcnt aes xsave avx f16c rdrand hypervisor lahf_lm abm 3dnowprefetch invpcid_single pti ssbd ibrs ibpb stibp tpr_shadow vnmi ept vpid ept_ad fsgsbase bmi1 avx2 smep bmi2 erms invpcid rdseed adx smap clflushopt xsaveopt xsavec xgetbv1 xsaves flush_l1d arch_capabilities
vmx flags	: vnmi invvpid ept_x_only ept_ad ept_1gb tsc_offset vtpr ept vpid unrestricted_guest ept_mode_based_exec
bugs		: cpu_meltdown spectre_v1 spectre_v2 spec_store_bypass l1tf mds swapgs itlb_multihit srbds
bogomips	: 3983.99
clflush size	: 64
cache_alignment	: 64
address sizes	: 39 bits physical, 48 bits virtual
power management:


)");
    // cpuinfo for arm64 fails if these are missing...
    writeFile("/sys/devices/system/cpu/present", "0-3");
    writeFile("/sys/devices/system/cpu/possible", "0-3");
}

// libz.so for the game and mods: the NDK's static zlib (Linux hands over the host's libz.so.1 here)
static std::unordered_map<std::string, void*> zlibSymbols() {
    return {
        {"deflate", (void*)deflate}, {"deflateEnd", (void*)deflateEnd}, {"deflateInit_", (void*)deflateInit_},
        {"deflateInit2_", (void*)deflateInit2_}, {"deflateBound", (void*)deflateBound}, {"deflateReset", (void*)deflateReset},
        {"deflateParams", (void*)deflateParams}, {"deflateSetDictionary", (void*)deflateSetDictionary},
        {"inflate", (void*)inflate}, {"inflateEnd", (void*)inflateEnd}, {"inflateInit_", (void*)inflateInit_},
        {"inflateInit2_", (void*)inflateInit2_}, {"inflateReset", (void*)inflateReset}, {"inflateReset2", (void*)inflateReset2},
        {"inflateSetDictionary", (void*)inflateSetDictionary}, {"inflateSync", (void*)inflateSync},
        {"compress", (void*)compress}, {"compress2", (void*)compress2}, {"compressBound", (void*)compressBound},
        {"uncompress", (void*)uncompress}, {"uncompress2", (void*)uncompress2},
        {"crc32", (void*)crc32}, {"crc32_z", (void*)crc32_z}, {"crc32_combine", (void*)crc32_combine},
        {"adler32", (void*)adler32}, {"adler32_z", (void*)adler32_z}, {"adler32_combine", (void*)adler32_combine},
        {"get_crc_table", (void*)get_crc_table}, {"zlibVersion", (void*)zlibVersion}, {"zError", (void*)zError},
    };
}

static int coreMain(int argc, char* argv[]) {
    MinecraftUtils::workaroundLocaleBug();

    argparser::arg_parser p;
    argparser::arg<bool> printVersion(p, "--version", "-v", "Prints version info");
    argparser::arg<std::string> gameDir(p, "--game-dir", "-dg", "Directory with the game and assets");
    argparser::arg<std::string> dataDir(p, "--data-dir", "-dd", "Directory to use for the data");
    argparser::arg<std::string> cacheDir(p, "--cache-dir", "-dc", "Directory to use for cache");
    argparser::arg<std::string> importFilePath(p, "--import-file-path", "-ifp", "File to import to the game");
    argparser::arg<std::string> sendUri(p, "--uri", "-u", "URI to send to the game");
    argparser::arg<std::string> v8Flags(p, "--v8-flags", "-v8f", "Flags to pass to the v8 engine of the game", "");
    argparser::arg<bool> webrtcdebug(p, "--webrtc-debug", "-drtc", "Enable webrtc debug logging");
    argparser::arg<int> windowWidth(p, "--width", "-ww", "Window width", 720);
    argparser::arg<int> windowHeight(p, "--height", "-wh", "Window height", 480);
    argparser::arg<bool> disableFmod(p, "--disable-fmod", "-df", "Disables usage of the FMod audio library");
    argparser::arg<bool> forceEgl(p, "--force-opengles", "-fes", "Accepted for compatibility, the guest core always uses OpenGL ES", true);
    argparser::arg<bool> texturePatch(p, "--texture-patch", "-tp", "Rewrite textures of the game for Minecraft 1.16.210 - 1.17.4X", false);
    argparser::arg<bool> stdinImpt(p, "--stdin-import", "-si", "Use stdin for file import", false);
    argparser::arg<bool> resetSettings(p, "--reset-settings", "-gs", "Save the default Settings", false);
    argparser::arg<bool> freeOnly(p, "--free-only", "-f", "Only allow starting free versions", false);
    argparser::arg<bool> emulateTouch(p, "--emulate-touch", "-et", "Emulate touch with mouse", false);
    argparser::arg<std::vector<std::string>> mods(p, "--mods", "-m", "Additional directories to load mods from split by ','");

    if(!p.parse(argc, (const char**)argv))
        return 1;
    if(printVersion) {
        Log::info("Launcher", "mcpelauncher-client %s / manifest %s (lumen guest core)", CLIENT_GIT_COMMIT_HASH, MANIFEST_GIT_COMMIT_HASH);
        return 0;
    }
    options.importFilePath = importFilePath;
    options.sendUri = sendUri;
    options.windowWidth = windowWidth;
    options.windowHeight = windowHeight;
    options.graphicsApi = GraphicsApi::OPENGL_ES2; // the host gives a GLES context (ANGLE); no desktop GL / glcorepatch
    options.useStdinImport = stdinImpt;
    options.emulateTouch = emulateTouch;
    std::vector<std::string> modDirs;
    for(auto&& m : mods.get()) {
        for(size_t i = 0; i < m.length();) {
            auto r = m.find(',', i);
            if(r == std::string::npos) {
                modDirs.push_back(normalizePath(m.substr(i)));
                break;
            } else {
                modDirs.push_back(normalizePath(m.substr(i, r - i)));
                i = r + 1;
            }
        }
    }

    FakeEGL::enableTexturePatch = texturePatch.get();

    PathHelper::setGameDir(gameDir.get().empty() ? lumen_api->game_dir : gameDir.get());
    PathHelper::setDataDir(dataDir.get().empty() ? lumen_api->data_dir : dataDir.get());
    PathHelper::setCacheDir(cacheDir.get().empty() ? lumen_api->cache_dir : cacheDir.get());

    Log::info("Launcher", "Version: client %s / manifest %s", CLIENT_GIT_COMMIT_HASH, MANIFEST_GIT_COMMIT_HASH);
    Log::info("Launcher", "OS: %s", "lumen guest core");
    Log::info("Launcher", "Arch: %s", "x86_64");

    std::ifstream manifestFileStream(PathHelper::getGameDir() + "AndroidManifest.xml", std::ios::binary);
    if(manifestFileStream.is_open()) {
        std::stringstream manifest;
        manifest << manifestFileStream.rdbuf();
        auto smanifest = manifest.str();

        axml::AXMLFile manifestFile (smanifest.data(), smanifest.size());
        axml::AXMLParser manifestParser (manifestFile);
        ApkInfo apkInfo = ApkInfo::fromXml(manifestParser);

        Log::info("Launcher", "Minecraft Package: %s", apkInfo.package.c_str());
        Log::info("Launcher", "Minecraft Version Code: %d", apkInfo.versionCode);

        MinecraftVersion::init(apkInfo.package, apkInfo.versionCode);
    }
    Log::info("Launcher", "Game version: %s", MinecraftVersion::getString().c_str());

    readOptions();

    {
        CpuId cpuid;
        Log::info("Launcher", "CPU: %s %s", cpuid.getManufacturer(), cpuid.getBrandString());
        Log::info("Launcher", "CPU supports SSSE3: %s",
                  cpuid.queryFeatureFlag(CpuId::FeatureFlag::SSSE3) ? "YES" : "NO");
    }

    if(resetSettings.get()) {
        Log::info("Launcher", "Resetting Launcher Settings File: %s", Settings::getPath().data());
        Settings::save();
        Log::info("Launcher", "Launcher Settings reset");
    } else {
        Log::info("Launcher", "Reading Launcher Settings File: %s", Settings::getPath().data());
        Settings::load();
        Log::info("Launcher", "Applied Launcher Settings");
    }

    Log::trace("Launcher", "Loading android libraries");
    linker::init();
    Log::trace("Launcher", "linker loaded");
    auto windowManager = GameWindowManager::getManager();

    createFakeProcSys();

    // libc.so is the host's; route the game's pthread_create through ThreadMover like main.cpp does before
    // load_library("libc.so"). The core's own pthread_create was bound at load time and stays the original.
    {
        void* libc = linker::dlopen("libc.so", 0);
        std::unordered_map<std::string, void*> libC = {{"pthread_create", linker::dlsym(libc, "pthread_create")}};
        ThreadMover::hookLibC(libC);
        linker::relocate(libc, libC);
        linker::dlclose(libc);
    }

    // = MinecraftUtils::setupHybris(), minus liblog.so (the host's own) and with the NDK zlib as libz.so
    linker::load_library("libz.so", zlibSymbols());
    linker::load_library("libmcpelauncher_mod.so", MinecraftUtils::getApi());
    linker::load_library("libOpenSLES.so", {});
    linker::load_library("libGLESv1_CM.so", {});
    linker::load_library("libstdc++.so", {});
    // 1.26.70+: the game links libMallocRedirect.so; like upstream main.cpp, replace it with the host allocator
    {
        void* libc = linker::dlopen("libc.so", 0);
        std::unordered_map<std::string, void*> syms;
        for(const char* s : {"malloc_usable_size", "malloc", "free", "realloc", "calloc", "memalign", "posix_memalign", "strdup"})
            syms[s] = linker::dlsym(libc, s);
        linker::load_library("libMallocRedirect.so", syms);
        linker::dlclose(libc);
    }

    try {
        PathHelper::findGameFile(std::string("lib/") + MinecraftUtils::getLibraryAbi() + "/libminecraftpe.so");
    } catch(std::exception& e) {
        Log::error("LAUNCHER", "Could not find the game, use the -dg flag to fix this error. Original Error: %s", e.what());
        return 1;
    }
    linker::update_LD_LIBRARY_PATH(PathHelper::findGameFile(std::string("lib/") + MinecraftUtils::getLibraryAbi()).data());
    if(!disableFmod) {
        try {
            MinecraftUtils::loadFMod();
        } catch(std::exception& e) {
            Log::info("FMOD", "Failed to load host libfmod: '%s', use pulseaudio/sdl3 backend with android fmod if available", e.what());
        }
    }
    FakeEGL::setProcAddrFunction((void* (*)(const char*))windowManager->getProcAddrFunc());
    FakeEGL::installLibrary();
    // creates the window on this thread, which becomes the game's main (render) thread via ThreadMover
    FakeLooper::initWindow();
    MinecraftUtils::setupGLES2Symbols(fake_egl::eglGetProcAddress);

    std::unordered_map<std::string, void*> android_syms;
    FakeAssetManager::initHybrisHooks(android_syms);
    FakeInputQueue::initHybrisHooks(android_syms);
    FakeLooper::initHybrisHooks(android_syms);
    FakeWindow::initHybrisHooks(android_syms);
    SmartStub<android_symbols, std::make_index_sequence<(sizeof(android_symbols) / sizeof(*android_symbols)) - 1>>::AddAll(android_syms);
    linker::load_library("libandroid.so", android_syms);
    CorePatches::loadGameWindowLibrary();

    std::unordered_map<std::string, void*> audio_syms;
    FakeAudio::initHybrisHooks(audio_syms);
    linker::load_library("libaaudio.so", audio_syms);

    JniSupport support;
    ModLoader modLoader;
    if(!freeOnly.get()) {
        modLoader.loadModsFromDirectory(PathHelper::getPrimaryDataDirectory() + "mods/", true);
        for(auto&& d : modDirs) {
            modLoader.loadModsFromDirectory(d, true);
        }
    }

    std::vector<mcpelauncher_hook_t> mcpeHooks;
    FakeSwappyGL::initHooks(mcpeHooks);

    Log::trace("Launcher", "Loading Minecraft library");
    static void* handle = MinecraftUtils::loadMinecraftLib(reinterpret_cast<void*>(&CorePatches::showMousePointer), reinterpret_cast<void*>(&CorePatches::hideMousePointer), reinterpret_cast<void*>(&CorePatches::setFullscreen), reinterpret_cast<void*>(&FakeLooper::onGameActivityClose), mcpeHooks);
    // main.cpp retries here after unloading a host libfmod (1.21.30.22 needs a newer one); the guest never has a
    // host libfmod, and unloading the game's own libfmod leaves loadMinecraftLib's cached handle dangling
    if(!handle) {
        Log::error("Launcher", "Failed to load Minecraft library, please reinstall or wait for an update to support the new release");
        return 51;
    }
    Log::info("Launcher", "Loaded Minecraft library");
    Log::debug("Launcher", "Minecraft is at offset 0x%" PRIXPTR, (uintptr_t)MinecraftUtils::getLibraryBase(handle));
    base = MinecraftUtils::getLibraryBase(handle);

    if(!freeOnly.get()) {
        modLoader.loadModsFromDirectory(PathHelper::getPrimaryDataDirectory() + "mods/");
        for(auto&& d : modDirs) {
            modLoader.loadModsFromDirectory(d);
        }
    }

    Log::info("Launcher", "Applying patches");
    if(v8Flags.get().size()) {
        void (*V8SetFlagsFromString)(const char* str, int length);
        V8SetFlagsFromString = (decltype(V8SetFlagsFromString))linker::dlsym(handle, "_ZN2v82V818SetFlagsFromStringEPKc");
        if(V8SetFlagsFromString) {
            Log::info("V8", "Applying v8-flags %s", v8Flags.get().data());
            V8SetFlagsFromString(v8Flags.get().data(), v8Flags.get().size());
        } else {
            Log::warn("V8", "Couldn't apply v8-flags %s to the game", v8Flags.get().data());
        }
    }
    if(webrtcdebug.get()) {
        void (*LogToDebug)(int servity) = (decltype(LogToDebug))linker::dlsym(handle, "_ZN3rtc10LogMessage10LogToDebugENS_15LoggingSeverityE");
        if(LogToDebug) {
            LogToDebug(0);
        }
        void (*SetLogToStderr)(bool on) = (decltype(SetLogToStderr))linker::dlsym(handle, "_ZN3rtc10LogMessage14SetLogToStderrEb");
        if(SetLogToStderr) {
            SetLogToStderr(true);
        }
    }
    bool (*isAndroidTrial)() = (decltype(isAndroidTrial))linker::dlsym(handle, "Java_com_mojang_minecraftpe_MainActivity_isAndroidTrial");
    bool (*isAndroidChromebook)() = (decltype(isAndroidChromebook))linker::dlsym(handle, "Java_com_mojang_minecraftpe_MainActivity_isAndroidChromebook");
    bool (*isAndroidAmazon)() = (decltype(isAndroidAmazon))linker::dlsym(handle, "Java_com_mojang_minecraftpe_MainActivity_isAndroidAmazon");
    bool (*isEduMode)() = (decltype(isEduMode))linker::dlsym(handle, "Java_com_mojang_minecraftpe_MainActivity_isEduMode");

    if(isAndroidTrial && isAndroidTrial()) {
        Log::info("Launcher", "Detected Trial build");
    }
    if(isAndroidChromebook && isAndroidChromebook()) {
        Log::info("Launcher", "Detected Chromebook build");
    }
    if(isAndroidAmazon && isAndroidAmazon()) {
        Log::info("Launcher", "Detected Amazon build");
    }
    if(isEduMode && isEduMode()) {
        Log::info("Launcher", "Detected Education build");
    }
    if(freeOnly.get() && !(isAndroidTrial && isAndroidTrial()) && !(isAndroidAmazon && isAndroidAmazon()) && !(isEduMode && isEduMode())) {
        Log::error("Launcher", "Something went wrong");
        return 1;
    }

    SymbolsHelper::initSymbols(handle);
    CorePatches::install(handle);
    if(Settings::enable_intel_sprint_strafe_patch) {
        StrafeSprintPatch::install(handle);
    }

    Log::info("Launcher", "Initializing JNI");

    FakeLooper::setJniSupport(&support);
    support.registerMinecraftNatives(+[](const char* sym) {
        return linker::dlsym(handle, sym);
    });
    std::thread startThread([&support]() {
        ThreadMover::storeStartThreadId();
        support.startGame((ANativeActivity_createFunc*)linker::dlsym(handle, "ANativeActivity_onCreate"), handle,
                          linker::dlsym(handle, "stbi_load_from_memory"),
                          linker::dlsym(handle, "stbi_image_free"));
        linker::dlclose(handle);
    });
    startThread.detach();

    if(MinecraftVersion::isExactly(1, 26, 0, 2)) {
        // Fix corrupted __emutls_control structs in libminecraftpe.so
        // The v1.26 binary has 71 emutls controls but 2 have invalid data due to
        // linker symbol collisions. Patch them to valid {size=8, align=8, index=0, templ=NULL}.
        struct EmutlsControl {
            size_t size;
            size_t align;
            uintptr_t index;
            void* templ;
        };
        static const uintptr_t bad_controls[] = {
            0x13701258,  // overlaps with rand_meth data (garbage bytes)
        };
        for (auto offset : bad_controls) {
            auto* ctrl = (EmutlsControl*)((uintptr_t)base + offset);
            ctrl->size = 8;
            ctrl->align = 8;
            ctrl->index = 0;
            ctrl->templ = nullptr;
            Log::info("Launcher", "Fixed corrupted emutls control at base+0x%lx", (unsigned long)offset);
        }
    }
    // Vibrant Visuals Crash Nvidia
    // Issue: https://github.com/minecraft-linux/mcpelauncher-manifest/issues/1584
    if(MinecraftVersion::isAtLeast(1, 21, 130, 0)) {
        auto _glGetString = (const char*(*)(int)) windowManager->getProcAddrFunc()("glGetString");
        if(_glGetString) {
            auto renderer = _glGetString(0x1F01); // GL_RENDERER
            if(renderer != nullptr && strstr(renderer, "NVIDIA") != nullptr) {
                properties::property_list properties(':');
                properties::property<int> volumetricFogQuality(properties, "volumetric_fog_quality", 0);
                parseOptions(properties);
                if(volumetricFogQuality.get() != 0) {
                    Log::warn("Launcher", "Vibrant Visuals volumetric Fog via NVIDIA drivers are not supported causing crashs when entering worlds / server, disabling this graphics mode!");
                }
                volumetricFogQuality.set(0);
                saveOptions(properties);
            }
        }
    }

    Log::info("Launcher", "Executing main thread");
    ThreadMover::executeMainThread();
    support.setLooperRunning(false);
    // Linux _Exit(0)s here (XboxLive shutdown freeze); the host decides what happens after the return
    return 0;
}

extern "C" __attribute__((visibility("default"))) int lumen_core_main(const LumenHostApi* api, int argc, char** argv) {
    // fields after cache_dir came later: older hosts lack them and the core checks size before each use
    const size_t base = offsetof(LumenHostApi, cache_dir) + sizeof(api->cache_dir);
    if(!api || api->version != LUMEN_HOST_API_VERSION || api->size < base) {
        __android_log_print(6, "LumenCore", "host API mismatch: version %u size %u, core wants version %d size >= %zu",
                            api ? api->version : 0, api ? api->size : 0, LUMEN_HOST_API_VERSION, base);
        return 2;
    }
    lumen_api = api;
    // no C++ exception may leave the core
    try {
        return coreMain(argc, argv);
    } catch(std::exception& e) {
        Log::error("LumenCore", "uncaught exception: %s", e.what());
    } catch(...) {
        Log::error("LumenCore", "uncaught exception of unknown type");
    }
    return 3;
}
