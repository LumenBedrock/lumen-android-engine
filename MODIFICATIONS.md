# Modifications to the upstream components

Upstream: [minecraft-linux](https://github.com/minecraft-linux) (mcpelauncher), pinned as git submodules at the
commits in this repository's tree (`git submodule status`). Our changes are in `patches/`, one file per component,
applied by `setup.sh`. Everything in `lumen-android-win/` is new code of ours.

Changed by Lumen, December 2026.

## game-window (`patches/game-window.patch`)
- `window_sdl3.cpp/.h`: a key that the keyboard layout reports as its own letter (German ö, ä, ü, ß and other
  Latin-1 letters) is passed to the game as the US key at the same place, so hotkeys bound on a US layout work on
  other layouts. Text input is unchanged.

## libc-shim
- No patch since the upstream 26.70 update (libc-shim 72cb73d): upstream now exports `pthread_sigmask` and `ldiv`
  itself. Only its headers and `ctype_data.cpp` are built; the Windows libc lives in `lumen-android-win/src`.

## libjnivm (`patches/libjnivm.patch`)
- Optional JNI call tracing for debugging (compiled only with `LUMEN_JNI_TRACE`): logs which Java methods the game
  calls and from where. No change when the macro is not defined.

## mcpelauncher-client (`patches/mcpelauncher-client.patch`)
- `jni/ecdsa.*`, `jni/shahasher.*`, `jni/jni_descriptors.cpp`, `jni/jni_support.cpp`: in the Windows guest core
  (`LUMEN_GUEST_CORE`, built without OpenSSL) the XAL crypto classes `Ecdsa`, `EccPubKey` and `ShaHasher` use the
  host's OpenSSL through the host API (P-256 key, signature, SHA-256), so the game's own Xbox sign-in works.
- `xal_webview_factory.cpp`: a XAL web view backend for the Windows guest core that runs the launcher's sign-in
  window (`--webview-helper`) and returns its final URL, like the Linux `mcpelauncher-webview`.
- `jni/lib_http_client.cpp`: optional request-shape logging (`LUMEN_JNI_TRACE`), and a test switch
  (`LUMEN_HTTP_OFFLINE=direct`) that reports failed requests straight to the game for offline tests.
- `window_callbacks.*`: mouse side buttons (4/5 and 8/9) reach the game as Android BACK/FORWARD buttons.
- `settings.cpp`: the keyboard autofocus patches for 1.20.60+ are on by default.

## mcpelauncher-core (`patches/mcpelauncher-core.patch`)
- `minecraft_utils.cpp`: in the Windows guest core the Google credentials helper runs through the host's process
  API; the answer parser ends a line at `\r` as well as `\n` (Windows helpers write CRLF).
- `mod_loader.cpp`: optional tracing of mod loading (`LUMEN_JNI_TRACE` only).

## mcpelauncher-linker (`patches/mcpelauncher-linker.patch`)
- `include/compat.h`, `src/linker.cpp`: builds with MinGW-w64 for Windows; null checks for unknown handles.

## mcpelauncher-linker/bionic (`patches/mcpelauncher-linker_bionic.patch`)
- `linker/*`, `libdl/libdl.cpp`, `libc/bionic/bionic_call_ifunc_resolver.cpp`: the bionic linker runs inside a
  Windows process. It tells the host about each library it maps and initialises (`lumen_win_linker_event`), so the
  host can rewrite the stack canary reads (`%fs:0x28`, which Windows does not provide) to a TLS slot and trap the few
  raw `syscall` instructions before the code runs; missing symbols are reported to the host; ifunc resolvers are
  called with the SysV ABI; optional linker tracing.

## Not modified
libc-shim (see above), android-support-headers, arg-parser, axml-parser, base64, file-picker, file-util, logger, mcpelauncher-apkinfo,
mcpelauncher-common, minecraft-imported-symbols, properties-parser, mcpelauncher-linux-bin (we use its
`lib/x86_64/libsqliteX.so`, SQLite 3.50.4), mcpelauncher-linker/core.
