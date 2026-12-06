# liblumen-core.so: the engine's JNI side (libjnivm + fake Java classes) and the client logic of mcpelauncher-client,
# built with the Android NDK as an Android x86_64 library that the host (lumen-android.exe) loads like a game
# library and starts through lumen_core_main(). Everything OS-facing goes through lumen_host_api.h.
# Build (from lumen-engine-win):
#   cmake -S lumen-android-win/guest-core -B build-guest-core -G Ninja && ninja -C build-guest-core
cmake_minimum_required(VERSION 3.13)

# defaults so the one command above is enough; android-26 (< 29) keeps thread_local on emutls: the host linker has no ELF TLS
set(CMAKE_TOOLCHAIN_FILE /opt/android-ndk/build/cmake/android.toolchain.cmake CACHE FILEPATH "")
set(ANDROID_ABI x86_64 CACHE STRING "")
set(ANDROID_PLATFORM android-26 CACHE STRING "")
set(ANDROID_STL c++_static CACHE STRING "")
set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "")

project(lumen-core C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(E ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)   # lumen-engine-win
set(C ${E}/mcpelauncher-client/src)
set(G ${CMAKE_CURRENT_SOURCE_DIR})

find_program(GIT_EXEC git)
function(git_commit_hash DIR OUT_VAL)
    execute_process(COMMAND ${GIT_EXEC} log -1 --format=%h WORKING_DIRECTORY ${DIR} OUTPUT_VARIABLE OUTPUT OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(${OUT_VAL} ${OUTPUT} PARENT_SCOPE)
endfunction()
git_commit_hash(${E} MANIFEST_GIT_COMMIT_HASH)
git_commit_hash(${E}/mcpelauncher-client CLIENT_GIT_COMMIT_HASH)
configure_file(${C}/build_info.h.in ${CMAKE_CURRENT_BINARY_DIR}/build_info/build_info.h)

# everything is hidden; only lumen_core_main is exported (version script), static libs stay private
add_compile_options(-fvisibility=hidden -fvisibility-inlines-hidden -fno-delete-null-pointer-checks)
add_compile_definitions(LUMEN_GUEST_CORE NO_OPENSSL JNI_DEBUG EnableJNIVMGC JNIVM_FAKE_JNI_MINECRAFT_LINUX_COMPAT)
include_directories(BEFORE ${G}/include)   # shadows mcpelauncher/linker.h, mcpelauncher/hook.h, curl/curl.h (on the host HTTP API)
include_directories(
    ${E}/lumen-android-win/include ${E}/logger/include ${E}/base64/include ${E}/file-util/include
    ${E}/properties-parser/include ${E}/arg-parser/include ${E}/axml-parser/include ${E}/mcpelauncher-apkinfo/include
    ${E}/mcpelauncher-common/include ${E}/mcpelauncher-core/include ${E}/minecraft-imported-symbols/include
    ${E}/android-support-headers/include ${E}/libjnivm/include ${E}/game-window/include ${E}/file-picker/include
    ${E}/libc-shim/include ${CMAKE_CURRENT_BINARY_DIR}/build_info)

# libjnivm as upstream builds it (mcpelauncher's CMakeLists options: return-non-zero, minecraft-linux compat, debug codegen)
set(J ${E}/libjnivm/src)
add_library(jnivm OBJECT ${J}/jnivm/internal/array.cpp ${J}/jnivm/internal/bytebuffer.cpp ${J}/jnivm/internal/field.cpp
    ${J}/jnivm/internal/method.cpp ${J}/jnivm/internal/string.cpp ${J}/jnivm/internal/stringUtil.cpp ${J}/jnivm/internal/findclass.cpp
    ${J}/jnivm/internal/jValuesfromValist.cpp ${J}/jnivm/internal/skipJNIType.cpp ${J}/jnivm/env.cpp ${J}/jnivm/method.cpp
    ${J}/jnivm/vm.cpp ${J}/jnivm/object.cpp ${J}/jnivm/internal/codegen/class.cpp ${J}/jnivm/internal/codegen/field.cpp
    ${J}/jnivm/internal/codegen/method.cpp ${J}/jnivm/internal/codegen/namespace.cpp ${J}/jnivm/internal/codegen/parseJNIType.cpp
    ${J}/jnivm/internal/codegen/vm.cpp
    ${J}/fake-jni/fake-jni.cpp ${J}/fake-jni/jvm.cpp ${J}/fake-jni/method.cpp ${J}/baron/jvm.cpp)
set_target_properties(jnivm PROPERTIES CXX_STANDARD 14)
target_compile_definitions(jnivm PRIVATE JNI_RETURN_NON_ZERO JNIVM_FAKE_JNI_SYNTAX=0 HAVE_LOGGER)

add_library(lumen-core SHARED
    # guest core: entry point and the host-API bridges
    ${G}/src/lumen_core.cpp ${G}/src/host_bridge.cpp ${G}/src/host_game_window.cpp ${G}/src/path_helper_guest.cpp
    ${G}/src/xbox_live_guest.cpp ${G}/src/curl_host.cpp ${G}/src/securerandom_guest.cpp ${G}/src/sdl_audio_host.cpp
    ${G}/src/host_libs.cpp
    # small engine libraries
    ${E}/base64/src/base64.cpp ${E}/file-util/src/FileUtil.cpp
    ${E}/axml-parser/lib/axml_file.cpp ${E}/axml-parser/lib/axml_parser.cpp ${E}/axml-parser/lib/chunk_header_range.cpp
    ${E}/axml-parser/lib/string_pool.cpp ${E}/mcpelauncher-apkinfo/src/apkinfo.cpp ${E}/game-window/src/game_window_manager.cpp
    # mcpelauncher-core (hook.cpp lives in the host; crash handler and android log hook are the host's job)
    ${E}/mcpelauncher-core/src/minecraft_utils.cpp ${E}/mcpelauncher-core/src/mod_loader.cpp ${E}/mcpelauncher-core/src/hybris_utils.cpp
    ${E}/mcpelauncher-core/src/patch_utils.cpp ${E}/mcpelauncher-core/src/minecraft_version.cpp ${E}/mcpelauncher-core/src/fmod_utils.cpp
    # mcpelauncher-client minus main.cpp, the JNI AudioDevice, imgui, webview backends, Xbox Live helper/CLL, OpenSSL classes
    ${C}/fake_audio.cpp ${C}/window_callbacks.cpp ${C}/splitscreen_patch.cpp ${C}/strafe_sprint_patch.cpp ${C}/fake_swappygl.cpp ${C}/gl_core_patch.cpp
    ${C}/shader_error_patch.cpp ${C}/fake_looper.cpp ${C}/fake_window.cpp ${C}/fake_assetmanager.cpp ${C}/fake_egl.cpp
    ${C}/fake_inputqueue.cpp ${C}/symbols.cpp ${C}/text_input_handler.cpp ${C}/core_patches.cpp ${C}/thread_mover.cpp
    ${C}/util.cpp ${C}/xal_webview_factory.cpp ${C}/settings.cpp ${C}/cpuid.cpp
    ${C}/jni/jni_descriptors.cpp ${C}/jni/main_activity.cpp ${C}/jni/asset_manager.cpp ${C}/jni/playfab.cpp ${C}/jni/store.cpp
    ${C}/jni/cert_manager.cpp ${C}/jni/http_stub.cpp ${C}/jni/package_source.cpp ${C}/jni/jni_support.cpp ${C}/jni/fmod.cpp
    ${C}/jni/lib_http_client.cpp ${C}/jni/lib_http_client_websocket.cpp ${C}/jni/accounts.cpp ${C}/jni/arrays.cpp
    ${C}/jni/ecdsa.cpp ${C}/jni/shahasher.cpp ${C}/jni/jbase64.cpp ${C}/jni/locale.cpp ${C}/jni/signature.cpp ${C}/jni/uuid.cpp ${C}/jni/webview.cpp
    $<TARGET_OBJECTS:jnivm>)
set_source_files_properties(${E}/file-util/src/FileUtil.cpp PROPERTIES COMPILE_DEFINITIONS HAVE_LOGGER)
# AAudio for FMOD (fake_audio.cpp on sdl_audio_host.cpp); not for jni_support/jni_descriptors, which would add the JNI AudioDevice
set_source_files_properties(${C}/fake_audio.cpp ${C}/jni/fmod.cpp ${G}/src/lumen_core.cpp PROPERTIES COMPILE_DEFINITIONS HAVE_SDL3AUDIO)
# the guest sources include client headers by "name.h" like main.cpp does; -iquote keeps <cpuid.h>, <locale.h> etc. system ones
target_compile_options(lumen-core PRIVATE -iquote ${C})
set_target_properties(lumen-core PROPERTIES OUTPUT_NAME lumen-core LINK_DEPENDS ${G}/lumen-core.map)
# -l:libz.a: the NDK's static zlib becomes the fake libz.so; the game's libc++_shared is never a dependency
target_link_libraries(lumen-core PRIVATE -l:libz.a log dl m)
target_link_options(lumen-core PRIVATE -Wl,--version-script=${G}/lumen-core.map -Wl,--exclude-libs,ALL -Wl,-z,defs)
