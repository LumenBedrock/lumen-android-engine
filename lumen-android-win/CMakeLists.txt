# lumen-android.exe: runs the Android x86_64 game libraries inside a Windows process.
# Build (from lumen-engine-win): cmake -S lumen-android-win -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=lumen-android-win/toolchain-mingw.cmake && ninja -C build-win
# MinGW-w64 GCC only: clang cannot va_start inside sysv_abi functions.
cmake_minimum_required(VERSION 3.13)
project(lumen-android-win C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(L ${CMAKE_CURRENT_SOURCE_DIR}/../mcpelauncher-linker)
add_library(linker STATIC
  ${L}/bionic/linker/rt.cpp ${L}/bionic/linker/linker_gdb_support.cpp ${L}/bionic/libc/bionic/bionic_call_ifunc_resolver.cpp
  ${L}/bionic/linker/linker_dlwarning.cpp ${L}/bionic/linker/dlfcn.cpp ${L}/bionic/linker/linker_phdr.cpp
  ${L}/bionic/linker/linker_soinfo.cpp ${L}/bionic/linker/linker.cpp ${L}/bionic/linker/linker_config.cpp
  ${L}/bionic/linker/linker_utils.cpp ${L}/bionic/linker/linker_debug.cpp ${L}/bionic/linker/linker_block_allocator.cpp
  ${L}/bionic/linker/linker_mapped_file_fragment.cpp ${L}/bionic/linker/linker_relocate.cpp ${L}/bionic/linker/linker_namespaces.cpp
  ${L}/core/base/mapped_file.cpp ${L}/bionic/linker/linker_globals.cpp ${L}/bionic/linker/linker_main.cpp
  ${L}/bionic/linker/linker_cfi.cpp ${L}/bionic/linker/linker_sdk_versions.cpp ${L}/bionic/linker/linker_logger.cpp
  ${L}/core/base/file.cpp ${L}/core/base/logging.cpp ${L}/core/base/liblog_symbols.cpp ${L}/bionic/libc/async_safe/async_safe_log.cpp
  ${L}/core/base/stringprintf.cpp ${L}/core/base/strings.cpp ${L}/core/liblog/logger_write.cpp ${L}/core/liblog/properties.cpp
  ${L}/core/base/threads.cpp ${L}/core/base/properties.cpp ${L}/core/base/parsebool.cpp
  ${L}/src/linker.cpp ${L}/bionic/libdl/libdl.cpp ${L}/core/base/utf8.cpp linker-compat/zip_stubs.cpp
  ${L}/bionic/libc/upstream-openbsd/lib/libc/string/strlcpy.c ${L}/bionic/libc/upstream-openbsd/lib/libc/string/strlcat.c)
target_include_directories(linker PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/linker-compat ${L}/include ${L}/core/base/include ${L}/core/liblog/include ${L}/core/libcutils/include)
target_compile_definitions(linker PRIVATE PATH_MAX=256 _GNU_SOURCE)
target_compile_options(linker PRIVATE -include compat.h -w $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23>)
target_include_directories(linker PUBLIC ${L}/public_include ${CMAKE_CURRENT_SOURCE_DIR}/linker-compat)
target_link_libraries(linker PUBLIC pthread)

add_executable(lumen-android src/lumen-android.rc src/main.cpp src/win_runtime.cpp src/shim_libc.cpp src/shim_pthread.cpp
  src/shim_net.cpp src/host_http.cpp src/host_crypto.cpp src/host_process.cpp src/fmt/guest_fmt.cpp src/fmt/guest_wchar.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../libc-shim/src/ctype_data.cpp)
target_link_libraries(lumen-android PRIVATE linker bcrypt synchronization psapi ws2_32 iphlpapi)
# HTTP: libcurl + OpenSSL + nghttp2 DLLs, the Linux engine's stack (third_party/curl/build.sh)
set(CURL_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/curl)
target_include_directories(lumen-android PRIVATE ${CURL_ROOT}/include)
target_link_libraries(lumen-android PRIVATE ${CURL_ROOT}/lib/libcurl.dll.a)
target_link_options(lumen-android PRIVATE -static -static-libgcc -static-libstdc++)
# GCC emits broken SEH data for sysv_abi functions with EH cleanups; host code never throws through guest frames anyway
target_compile_options(lumen-android PRIVATE -fno-exceptions)

set(SDL3_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL3-3.4.20/x86_64-w64-mingw32)
target_sources(lumen-android PRIVATE src/window_gl.cpp)
target_include_directories(lumen-android PRIVATE ${SDL3_ROOT}/include)
target_link_libraries(lumen-android PRIVATE ${SDL3_ROOT}/lib/libSDL3.dll.a)
# runnable folder: exe + SDL3 + ANGLE + the MinGW runtime DLLs ANGLE needs + curl
set(RUNDIR ${CMAKE_BINARY_DIR}/run)
add_custom_command(TARGET lumen-android POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory ${RUNDIR}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:lumen-android> ${SDL3_ROOT}/bin/SDL3.dll
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/angle/libEGL.dll ${CMAKE_CURRENT_SOURCE_DIR}/third_party/angle/libGLESv2.dll
    /usr/x86_64-w64-mingw32/bin/libstdc++-6.dll /usr/x86_64-w64-mingw32/bin/libgcc_s_seh-1.dll
    /usr/x86_64-w64-mingw32/bin/libwinpthread-1.dll /usr/x86_64-w64-mingw32/bin/zlib1.dll /usr/x86_64-w64-mingw32/bin/libssp-0.dll ${CMAKE_CURRENT_SOURCE_DIR}/../mcpelauncher-linux-bin/lib/x86_64/libsqliteX.so
    ${CURL_ROOT}/bin/libcurl.dll ${CURL_ROOT}/bin/libssl-3-x64.dll ${CURL_ROOT}/bin/libcrypto-3-x64.dll ${CURL_ROOT}/bin/libnghttp2.dll ${RUNDIR})
# BUILD-INFO.txt: the repo commit this run folder was built from, so a package can name its exact source
# shortcut: read at configure time, so re-run cmake after a commit; "dirty" = uncommitted changes outside the submodules
execute_process(COMMAND git -C ${CMAKE_CURRENT_SOURCE_DIR}/.. rev-parse HEAD OUTPUT_VARIABLE LUMEN_ENGINE_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git -C ${CMAKE_CURRENT_SOURCE_DIR}/.. status --porcelain --untracked-files=no --ignore-submodules=all OUTPUT_VARIABLE LUMEN_ENGINE_DIRTY ERROR_QUIET)
if(LUMEN_ENGINE_DIRTY)
  set(LUMEN_ENGINE_DIRTY yes)
else()
  set(LUMEN_ENGINE_DIRTY no)
endif()
file(WRITE ${RUNDIR}/BUILD-INFO.txt "commit ${LUMEN_ENGINE_COMMIT}\ndirty ${LUMEN_ENGINE_DIRTY}\n")

# stage 4: host side of lumen_host_api.h (guest core = build-guest-core/liblumen-core.so)
set(E ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_sources(linker PRIVATE ${E}/mcpelauncher-core/src/hook.cpp linker-compat/hook_bridge.cpp)   # HookManager edits linker internals
target_include_directories(linker PRIVATE ${E}/mcpelauncher-core/include ${E}/logger/include ${L})
target_sources(lumen-android PRIVATE src/host_api.cpp src/gl_thunks.cpp src/sdl_thunks.cpp
  ${E}/game-window/src/game_window_manager.cpp ${E}/game-window/src/window_manager_sdl3.cpp ${E}/game-window/src/window_sdl3.cpp ${E}/game-window/src/game_window_error_handler.cpp)
target_include_directories(lumen-android PRIVATE include third_party/gles-headers ${E}/game-window/include ${E}/game-window/src
  ${E}/logger/include ${E}/mcpelauncher-core/include)
set_source_files_properties(${E}/game-window/src/game_window_manager.cpp ${E}/game-window/src/window_manager_sdl3.cpp ${E}/game-window/src/window_sdl3.cpp ${E}/game-window/src/game_window_error_handler.cpp PROPERTIES COMPILE_OPTIONS -fexceptions)
