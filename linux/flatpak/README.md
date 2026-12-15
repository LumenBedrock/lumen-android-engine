# The Linux engine as a Flatpak module

`lumen-engine.json` builds the engine the Lumen Flatpaks ship: upstream mcpelauncher-manifest `d79e136` (v1.8.8-qt6)
with `mouse-side-buttons.patch` (mouse side buttons reach the game) and `keyboard-layout-chat.patch` (typed characters
follow the keyboard layout). It installs into `/app/lib/lumen-engine/` (`bin/mcpelauncher-client`, its `share/`, plus
`COPYING`, `licences/` (the licence and NOTICE files of every bundled upstream part), `BUILD-INFO.txt` and `SOURCE.txt` with the SHA-256 of every installed file).

A package includes it as a module file. Before the build, put next to it: `COPYING` (this repo's `LICENSE`) and
`BUILD-INFO.txt` (`commit <this repo's commit>` and `dirty no|yes`), e.g. from a `git archive` of this repo.
The `../patches` set on the newer `ng` manifest (`../BASE`) is the development line, not yet shipped.
