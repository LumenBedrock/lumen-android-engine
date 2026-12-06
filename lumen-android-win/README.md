# lumen-android.exe: the Android game on Windows (launcher contract)

`lumen-android.exe` runs the Android x86_64 build of Minecraft Bedrock (tested: 1.26.62.1) in a normal Windows process.
- **Host:** a bionic linker plus a libc shim.
- **Guest core:** `liblumen-core.so`, the Lumen engine's JNI/Android layer built with the NDK.
- **Graphics and audio:** SDL3, with GLES 3.1 through ANGLE (D3D11).

This file is the contract for a launcher.

## Command line
```
lumen-android.exe --game-dir <game> --data-dir <data> [--mod-dir <dir>]... [--credentials-helper <exe>]
```
| Option | Meaning |
|---|---|
| `--game-dir` | The unpacked game version, read only. It contains `AndroidManifest.xml`, `assets\` and `lib\x86_64\*.so`. Required. |
| `--data-dir` | The per-user game data folder; created if missing. Default: `data\` next to the exe. |
| `--mod-dir` | Folder with mods (`*.so`, Android x86_64), loaded like the Linux engine's `-m`. Repeat the option for more folders. The compatibility mod (`mcpelauncher-updates/.../x86_64`) is required for current versions: without it libPlayFabMultiplayer crashes at load. |
| `--credentials-helper` | Program that supplies Google Play credentials to a mod that asks (see below). Without it, every request is refused, and current mod versions then crash on their first HTTP response. |
| `--stage 1..3` | Loader self-tests only (1 libc++, 2 game libraries without starting the game, 3 window and GL). The default (4) is the game. |

- Paths may use `\` or `/`. The exe carries a UTF-8 code-page manifest, so non-ASCII paths work on Windows 10 1903+ (untested on real Windows).
- The working directory is set to the data folder. The game and mod folders are never written by our code.
- The compatibility mod may write its patched copy of `libmaesdk.so` into `<game>\lib\x86_64` if the game's copy differs, as on Linux. Give the game folder write access or pre-place the file.

## Files next to the exe (the "run" folder)
- **Ours:** `lumen-android.exe`, `liblumen-core.so`, `lumen-cred-file.exe` (optional, see below).
- **Third party:**
  - `libsqliteX.so` (SQLite 3.50.4 for Android x86_64, from upstream `mcpelauncher-linux-bin`; the game loads it on pairip-protected builds)
  - `SDL3.dll` (SDL 3.4.20)
  - `libEGL.dll`, `libGLESv2.dll` (ANGLE)
  - `libstdc++-6.dll`, `libgcc_s_seh-1.dll`, `libwinpthread-1.dll`, `zlib1.dll`, `libssp-0.dll` (needed by ANGLE)
  - `libcurl.dll` (curl 8.21.0), `libssl-3-x64.dll`, `libcrypto-3-x64.dll` (OpenSSL 3.5.7), `libnghttp2.dll` (nghttp2 1.66.0): HTTP, the same stack and versions as the Linux engine's runtime. Built from source by `third_party/curl/build.sh`.
  - Sources and hashes are in `third_party/SOURCES.txt`.
- **Windows system DLLs used:** kernel32, user32, gdi32, advapi32, bcrypt, crypt32, ws2_32, iphlpapi, psapi, the UCRT (`api-ms-win-crt-*`), `api-ms-win-core-synch-l1-2-0`, and for ANGLE d3d11, dxgi, d3dcompiler_47.
- **Minimum:** Windows 10, with D3D feature level 11 or WARP for GLES 3.1.

## Log, window, exit
- **Log:** `lumen-android.log` next to the exe. It is rewritten on every start and flushed per line: `HH:MM:SS.mmm [tid] text`. The game's own Android log appears as `[I/Tag] text`, engine lines as `I [Tag] text`. A fatal stop always writes a final line starting with `LAST:` (also a `CRASH (first chance)` line with module+offset for faults).
- **Game window up:** a top-level window titled `Minecraft`, owned by the process, appears. The log then shows `window created`, `[GL] Renderer: ...`, and `first frame presented` once the game draws.
- **Game ended:** the process exits. It does not keep running in the background; closing the window ends the process within about 1 s.

| Exit code | Meaning |
|---|---|
| 0 | Normal end, including the window being closed. |
| 1 | Bad command line. |
| 2 | Internal setup failed (TLS slot). |
| 3 | The guest core stopped on an uncaught exception (e.g. a mod throwing after its Google sign-in was rejected), or a missing symbol was called with `LUMEN_MISSING_ABORT=1`. |
| 40 / 41 | `liblumen-core.so` missing / unusable. |
| 51 | The game library failed to load (wrong or unsupported version, missing files). |
| 134 | Guest `abort()`, assert or stack-canary failure (see the `LAST:` line). |
| 0xC0DE (49374) | Unhandled crash. |
| others | The game's own exit code. |

## Data folder layout
`<data>` is the equivalent of the Linux engine's data dir:
- `games/com.mojang/minecraftpe/` (options, worlds under `minecraftWorlds/`, packs)
- `minecraftpe/`, `premium_cache/`, `treatments/`, `Flighting/`, `cache/`
- `mcpelauncher-client-settings.txt`
- `playapi_cache.dat`, `pass.token` (written by the compatibility mod)
- `rootfs/`: where absolute Android paths the game uses live (`/proc/cpuinfo`, `/sys/devices/system/cpu/*`, `/crash`, `/data/local/tmp`).

Android's `/data/data/com.mojang.minecraftpe` maps to `<data>`.

## Google credentials helper protocol
This is the same protocol the Linux engine uses with `mcpelauncher-ui-qt --request-google-credentials`. When a mod asks, the exe runs:
```
<helper> --request-google-credentials -v --mod <path of the requesting mod>
```
- No stdin, no window needed, no timeout. The helper must exit.
- **Success:** exit code 0, and stderr contains a line `CRED=<account identifier>:<token>` (LF or CRLF line end). The first `:` splits the two parts. Other stderr lines, for example `CREDB64=...`, are ignored.
- **Failure:** any other exit code, or no `CRED=` line. The mod's failure callback gets `Failed to get Google credentials exit code N stdout: ... stderr: ...`.
- The values are handed to the mod's success callback only and never logged.
- **File-based helper `lumen-cred-file.exe`:** it ignores its arguments, copies the `CRED`/`CREDB64` lines of the file named by env `LUMEN_CREDENTIALS_FILE` to stderr and exits 0; it exits 1 if the file has no `CRED=` line. A launcher can write that file (mode 600 / user-only ACL), point the variable at it and pass `--credentials-helper lumen-cred-file.exe`, or ship its own helper speaking the protocol above.

## Environment switches
Normal play needs none.

| Variable | Effect |
|---|---|
| `LUMEN_CREDENTIALS_HELPER` | Same as `--credentials-helper`. |
| `LUMEN_CREDENTIALS_FILE` | Answer file for `lumen-cred-file.exe`. |
| `LUMEN_AUDIO_DRIVER` | SDL audio driver name, e.g. `dummy` for silent test runs. Needed because Wine does not pass `SDL_AUDIO_DRIVER` through. |
| `LUMEN_GLES_MINOR` | GLES 3.x minor version requested from ANGLE (default 1; 0 renders black). |
| `LUMEN_SQLITE_PATH` | Set by the exe to `libsqliteX.so` next to it. |
| `LUMEN_HTTP_STALL=1` | Test only: HTTP requests never answer. |
| `LUMEN_HTTP_SHAPE=1` | Test only: logs what each HTTP request sends (TLS ClientHello summary, request line and headers, body length and sha256), to compare with the Linux engine's trace build. Query strings, secret-looking header values and body fields appear only as length and hash. |
| `LUMEN_ABORT_HOLD_MS=N` | Test only: a guest `abort()` sleeps N ms first, so the last frame stays on screen. |
| `LUMEN_DIAG=1` | Test only: GL/window diagnostics, frame dump `frame-1000.ppm` in the data folder. |
| `LUMEN_NET_TRACE=1` | Test only: one log line per socket/poll/epoll call. |
| `LUMEN_NET_SELFTEST=1` | Test only: socket self-test at start. |
| `LUMEN_MISSING_ABORT=1` | Test only: stop at the first call of an unimplemented import. |

## Building
On Linux, from the engine root:
```
cmake -S lumen-android-win/guest-core -B build-guest-core -G Ninja && ninja -C build-guest-core                       # Android NDK r30 at /opt/android-ndk
cmake -S lumen-android-win -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PWD/lumen-android-win/toolchain-mingw.cmake -DCMAKE_BUILD_TYPE=RelWithDebInfo && ninja -C build-win
cp build-guest-core/liblumen-core.so build-win/run/
x86_64-w64-mingw32-gcc -O2 -s -o build-win/run/lumen-cred-file.exe lumen-android-win/tools/cred_file_helper.c
```
- Use MinGW-w64 GCC; clang cannot do `va_start` in `sysv_abi` functions.
- `build-win/run/` is the folder to ship.

## Known limits
- Entering a local world currently times out ("InitialConnection-32, NetherNet").
- No credentials helper ships with the exe besides the file-based one.
- Websockets fail.
- HTTP uses a proxy only from the `http_proxy`/`https_proxy`/`no_proxy` variables, like the Linux engine; the Windows proxy settings are ignored.
