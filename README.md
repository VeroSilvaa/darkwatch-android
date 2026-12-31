# Darkwatch: Darker Edition — Android

An unofficial native Android port of **Darkwatch** (original Xbox, 2005),
statically recompiled and drawn with Vulkan. No emulator, no game assets
included.

> **Based on [Darkwatch: Darker Edition](https://github.com/linkssy2/DarkwatchDarkerEdition)
> by [linkssy2](https://github.com/linkssy2) — the PC port this Android port
> is built from.** Darkwatch: Darker Edition 0.8.0 is the PC port of the
> original Xbox game via XboxXBERecomp (pinned to commit `40e9c35`, title ID
> `0x43430016`). Without his port, there would be no Android port. The
> Android host itself is built on
> [Black-Android](https://github.com/RanggaCasper/Black-Android) by
> RanggaCasper. Full credits: [CREDITS.md](CREDITS.md).

## This fork (VeroSilvaa) — v3.12

Changes on top of CowKillers/darkwatch-android v29, tested on a Xiaomi
2303ERA42L (Android 15):

- **Displaced dust, smoke and glowing eyes: fixed.** Particle shaders drew at
  half their position, toward the top-left corner: the viewport constants
  (c-38/c-37) were scaled by the 0.5 multisample factor although the host never
  allocates the supersampled surface (`android/src/d3d/d3d8.cpp`).
- **COOPERATIVE LAN** in Multiplayer → Select Mode (below COOPERATIVE): the
  whole campaign on two devices over Wi-Fi. The host picks chapter and
  difficulty, each player a character, and both keep their progress. Both
  devices need the same version. Tested on a Galaxy A15 with an emulator.
- **Mali GPUs**: no more ghost columns left by fading enemies. An input thread
  that kept a CPU core busy in every level now sleeps while idle.
- **Brazilian Portuguese**: the release APK carries the PT-BR fan text and
  installs it on first start; a phone set to Portuguese starts in PT-BR, and
  Options → Graphics → Language switches it (restart). The port's new menus are
  translated too.
- Options windows use the game's own fonts and frames when it runs from an ISO;
  controller navigation no longer skips rows; Xbox button prompts only; "Quit
  to Desktop" is now EXIT; the launcher shows Import Game only when no game is
  found.
- Debug aids: performance telemetry in the log (fps, frame times, CPU per
  thread, RAM) and an automatic screenshot every 15 s under
  `/storage/emulated/0/Darkwatch/screenshots`.

### Apoie o projeto

Se este port foi útil para você, considere apoiar com uma doação via **Pix**
(qualquer valor). O botão **Donate** do launcher mostra o mesmo QR.

<img src="docs/pix-qrcode.png" alt="QR Code Pix para doação" width="220">

**Pix copia e cola:**

```
00020126580014BR.GOV.BCB.PIX01362c7f2bbb-2b6b-4b41-8b5c-b47a222531d65204000053039865802BR5915VERIDIANO SILVA6008REDENCAO62070503***6304DD08
```

Chave aleatória: `2c7f2bbb-2b6b-4b41-8b5c-b47a222531d6` (Veridiano Silva)

## Bring your own disc

This repository contains **no game data** — no XBE, no ISO, no game archives,
no videos, no APK. To build or play you must supply your own legally
acquired **Darkwatch (USA)** disc/ISO, and only the pinned revision is
accepted:

- `default.xbe` SHA-256: `72fc8033e01df4f22c703121cfd160969c642b18e841248224fc97a8f32050d7`
- Title ID `0x43430016`, XDK 5849, 128 partitions.

## Current state

**v29 (version 3.7, 2026-11-19)** — the latest build, tested on the Galaxy
S23 (Adreno 740), Galaxy S20+ (Mali-G77) and Poco X3 Pro (Adreno 640).
First public release: [Darkwatch-nativelauncher 0.1](https://github.com/CowKillers/darkwatch-android/releases/tag/v0.1).

- **Donate button (v29)** — a small pill in the launcher, in the launcher's
  colours, that opens a "Donate via Pix" dialog with the QR code, the Pix
  key and the copy-and-paste code, with copy buttons.
- **Video: fixed** (v16) — the film/movie quads render correctly.
- **Audio: fixed** (v18) — correct pitch, no double sample-rate conversion.
- **White stain when aiming: fix in progress** (v27/v28) — a large 3D draw
  close to the camera turns the screen white while aiming; v28 skips draws
  with degenerate screen bboxes during aim and logs which draws were
  skipped, so the next test can name the culprit.
- **Shot alignment: fix in progress** (v26) — the shot now aims along the
  render-camera ray instead of a stored character vector; still needs a
  moving/turning test to prove it.
- **Displaced dust/smoke: under investigation** — the emitter update is the
  remaining suspect.
- Build/test reports for every version: [`analysis/`](analysis/).

## Screenshots

Gameplay on the Galaxy S23 (v28):

![Main menu — DARKWATCH title screen, Jericho silhouette, SINGLE PLAYER menu](docs/screenshots/menu.jpg)
*Main menu — DARKWATCH title screen, Jericho silhouette, SINGLE PLAYER menu.*

![Cemetery gameplay at night — moon, rocky terrain, fence, shotgun viewmodel](docs/screenshots/cemetery.jpg)
*Cemetery gameplay at night — moon, rocky terrain, fence, shotgun viewmodel.*

![Train/mine corridor — dark interior, pipes, blood on the floor](docs/screenshots/train.jpg)
*Train/mine corridor — dark interior, pipes, blood on the floor.*

## How to build

Prerequisites: your own Darkwatch (USA) disc/ISO, Android SDK Platform 34,
NDK `28.2.13676358`, CMake `3.31.6`, Java 17+. Android 10+ (minSdk 29),
arm64-v8a only, GPU with a Vulkan 1.1 driver, 4 GB RAM.

1. **Recompile the game.** Extract `default.xbe` from your ISO
   (`android/tools/xdvdfs.py`), build the recompiler and run `xbe_recomp`
   with `android/config/game.toml` — this writes the generated C++ to
   `android/generated/game/` (128 partitions; the first build takes a
   while). On Windows, `android/build.bat` runs the full pipeline; see
   [`android/README.md`](android/README.md) and
   [`android/CLAUDE.md`](android/CLAUDE.md) for the exact steps.
2. **Build the APK.** From the repo root:
   ```sh
   scripts/build-apk.sh [versionName] [versionCode]
   ```
   (or `./gradlew assembleRelease -PversionCode=<n> -PversionName=<name>`
   from `android/`). Set `APK_KEYSTORE` (+ `APK_KEYSTORE_PASSWORD` /
   `APK_KEY_PASSWORD`) to sign with your own keystore; otherwise Gradle
   signs with the debug key. Output:
   `android/app/build/outputs/apk/release/app-release-signed.apk`.
3. **Install and import.** `adb install -r app-release-signed.apk`, then use
   the launcher's *Importar jogo* to import your `.iso` (or the extracted
   files) into `/storage/emulated/0/Darkwatch`.

To rebuild only the APK after editing host code (no re-recompile), run step
2 again. After editing `android/config/game.toml` (hooks, symbols, ABI,
partitions), the recompile step has to run again.

## Repository layout

| Path | What it is |
| --- | --- |
| `android/` | The Android port: host (`native/`), game hooks (`src/`), launcher (`app/src/`), SDK (`sdk/` → `third_party/XboxXBERecomp`), build files |
| `third_party/XboxXBERecomp/` | XboxXBERecomp SDK at pin `99078b1`, with `patches/xbexbe.patch` applied |
| `patches/xbexbe.patch` | Maintained SDK changes (CPU services, file access, input, audio, rendering) |
| `config/xbexbe-toolchain.json` | Pinned toolchain: repo, commit, title ID, entry point, XBE SHA-256 |
| `analysis/` | Build and test reports for every version (v1–v29) plus REA investigations |
| `docs/screenshots/` | Gameplay screenshots (S23) |
| `scripts/build-apk.sh` | Release APK build + sign script |
| `licenses/` | Third-party licenses (SDL, Dear ImGui, toml++, Zydis/Zycore, …) |

The recompiled game C++ (`android/generated/`), the XBE (`android/assets/`)
and the game files are **not** in this repo — they are created locally from
your own disc and are gitignored.

## Credits

- **linkssy2** — creator of Darkwatch: Darker Edition (PC), the version this
  port is based on: https://github.com/linkssy2/DarkwatchDarkerEdition
- **RanggaCasper** — Black-Android, the host this port is built on
- **TGP482** — XboxXBERecomp, the static recompilation toolchain and runtime
- **sp00nz** — xboxrecomp, the earlier investigation and host foundation
- See [CREDITS.md](CREDITS.md) for the full list, including the runtime
  dependencies and the upstream PC port's credits.

## Disclaimer

Unofficial project, not affiliated with or endorsed by the rights holders.
*Darkwatch* is a trademark of its respective owners. This project does not
grant a license to the game, and it contains no game files — you must provide
the files from your own legally acquired copy of the game.
