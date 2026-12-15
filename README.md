# Lumen Android engine for Windows

The source of `lumen-android.exe` and `liblumen-core.so`, which the Lumen Launcher for Windows uses to run Minecraft
Bedrock from Google Play (the Android x86_64 build) natively on Windows 10 and 11, without WSL or an emulator.

It is built on the Linux launcher engine of [minecraft-linux/mcpelauncher](https://github.com/minecraft-linux/mcpelauncher-manifest)
(GPL-3.0). The game files are not part of this repository: the launcher downloads them from Google Play with the
player's own Google account, and only a copy bought on Google Play can be started.

## Layout
- `linux/`: the Linux engine: Lumen's patches on pinned upstream mcpelauncher commits (`linux/BASE`, `linux/apply.sh`).
- `lumen-android-win/`: our code. The Windows host program (`src/`: bionic linker host, libc shim with SysV wrappers,
  Winsock and HTTP layer, GL thunks to ANGLE, SDL3 window and audio), the guest core built with the Android NDK
  (`guest-core/`), and the launcher contract (`lumen-android-win/README.md`).
- The other folders are git submodules: the upstream mcpelauncher components at the exact commits we build against
  (pinned in this repository's tree; `git submodule status` lists them).
- `patches/`: our changes to those components, one patch per component. `MODIFICATIONS.md` says what each one does.
- `lumen-android-win/third_party/`: where the third-party files go (`SOURCES.txt` lists them with hashes and licences;
  `fetch.sh` downloads and checks them).

## Build (on Linux)
Needs: git, MinGW-w64 GCC (`x86_64-w64-mingw32-gcc`), the Android NDK r30, cmake, ninja, perl, curl, zstd, python3.
```
./setup.sh                      # submodules at the pinned commits, patches/, third-party files
cmake -S lumen-android-win/guest-core -B build-guest-core -G Ninja && ninja -C build-guest-core
cmake -S lumen-android-win -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PWD/lumen-android-win/toolchain-mingw.cmake \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo && ninja -C build-win
cp build-guest-core/liblumen-core.so build-win/run/
```
`build-win/run/` is then the runnable folder (the launcher ships it as `app\android\`).

## Licence
GPL-3.0 (`LICENSE`), like the mcpelauncher engine it is built on. The upstream components keep their own licences
(several are MIT); the third-party libraries are listed with their licences in `lumen-android-win/third_party/SOURCES.txt`.
