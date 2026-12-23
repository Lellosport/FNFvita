# FNF Vita

A native C++ port/engine recreation of *Friday Night Funkin'* (V-Slice format) for the PlayStation Vita, built with `vitasdk` and `vita2d`.

> **Disclaimer:** This repository contains **source code only**. No copyrighted game assets, audio, images, or APKs from *Friday Night Funkin'* are included. You must supply your own legally obtained game data.

## Features
- Native PS Vita rendering via `vita2d` and audio playback via `SDL2` + `libvorbisfile`.
- Pre-boot launcher (`Play Game` / `Mods & Store`) to keep RAM usage clean.
- Support for data-driven V-Slice mods located in `ux0:data/FNFVita/mods/` (with single-mod default and experimental multi-mod toggle).
- Built-in Mod Store & `.zip` downloader (`ModStore`) + on-disk PNG/XML texture optimizer (`ModOptimizer`) for PS Vita VRAM limits.
- Full **Controls / Keybinds** remapping in Options (physical buttons `D-Pad`, face buttons, `L`/`R`, plus 4 rear touchpad zones), saved in `ux0:data/FNFVita/options.json`.
- Touch screen and rear touchpad gameplay support.

## Requirements & Setup (User Data)
1. Install `FNFVita.vpk` on your PS Vita using VitaShell.
2. Place the game assets in `ux0:data/FNFVita/`.
3. Optional mods can be downloaded from the in-app **Mods & Store** menu or placed manually inside `ux0:data/FNFVita/mods/<ModName>/`.

*Note: Only `.zip` archives are supported by the in-app downloader. Heavy `.hxc` (HScript) scripts are not supported due to engine and hardware limitations.*

## Building from Source
Requires [VitaSDK](https://vitasdk.org/) properly configured (`$VITASDK` environment variable set).

```bash


