# Lumen Android engine for Linux: patches

Lumen's changes to the minecraft-linux game launcher (mcpelauncher, GPL-3.0), kept as patches on top of pinned
upstream commits (`BASE`).

| Patch | What it does |
|---|---|
| `game-window.patch` | SDL3: typed characters follow the keyboard layout (chat on non-US layouts) |
| `libc-shim.patch` | adds `pthread_sigmask` and `ldiv`, which current game versions need |
| `mcpelauncher-client.patch` | keyboard autofocus patches on by default; mouse side buttons reach the game as back/forward buttons |

## Build

```sh
linux/apply.sh lumen-engine
cmake -S lumen-engine -B lumen-engine/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DBUILD_CLIENT=ON -DBUILD_UI=OFF -DBUILD_WEBVIEW=OFF -DGAMEWINDOW_SYSTEM=SDL3 \
  -DUSE_IMGUI=ON -DUSE_SDL3_AUDIO=ON -DUSE_OWN_CURL=OFF -DENABLE_DEV_PATHS=OFF
cmake --build lumen-engine/build
```

The result is `build/mcpelauncher-client/mcpelauncher-client`.

To refresh a patch after editing a submodule: `git -C <submodule> diff > patches/<submodule>.patch`.

This folder is the Linux side of the engine: upstream mcpelauncher (GPL-3.0) at the commits in `BASE`, plus these
patches. The Windows engine is the rest of this repository.
