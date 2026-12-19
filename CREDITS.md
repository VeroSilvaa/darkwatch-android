# Credits

## This fork

- **[CowKillers — darkwatch-android](https://github.com/CowKillers/darkwatch-android):**
  the Android port this fork continues (v29, MIT, Copyright (c) 2026 Rangga
  Casper); every credit below is theirs to keep.
- **Veridiano Silva ([VeroSilvaa](https://github.com/VeroSilvaa)):** v3.10–3.11
  — particle position fix, COOPERATIVE LAN menu, PT-BR bundling and menu
  translations, UI and controller fixes, debug telemetry; made with Claude Code.

## The PC version this port is based on

- **[linkssy2 — Darkwatch: Darker Edition](https://github.com/linkssy2/DarkwatchDarkerEdition):**
  creator of Darkwatch: Darker Edition 0.8.0, the PC port of Darkwatch
  (original Xbox, 2005) via XboxXBERecomp. This Android port is built from
  his PC version (pinned to commit `40e9c35`, title ID `0x43430016`). Without
  his port, there would be no Android port. For the full credits of the PC
  port — its launcher, translations, testers and contributors — see the
  upstream repository's `CREDITS.md`.

## The Android host

- **[RanggaCasper — Black-Android](https://github.com/RanggaCasper/Black-Android):**
  the Android host this port is built on (HEAD `8e9c6fc`, v1.8.1) — Vulkan
  1.1 + SDL3, arm64, with the Mali fallbacks this port reuses. MIT licensed;
  see `android/LICENSE`.

## The toolchain

- **[XboxXBERecomp — TGP482](https://github.com/TGP482/Xbox-XBERecomp):** the
  static recompilation toolchain and runtime powering both the PC and the
  Android port. This repo pins the SDK at commit `99078b1` (see
  `config/xbexbe-toolchain.json`); the maintained local patch is
  `patches/xbexbe.patch` (already applied to the `third_party/XboxXBERecomp`
  copy in this repo).
- **[xboxrecomp — sp00nz](https://github.com/sp00nznet/xboxrecomp):** the
  earlier investigation and host foundation behind the toolchain.

## Runtime dependencies

- **SDL3, Dear ImGui, toml++, Zydis/Zycore and glslang:** original notices
  are retained under `licenses/` and in `third_party/XboxXBERecomp/THIRD_PARTY.txt`.

## The game itself

- **Darkwatch's creators and rights holders:** original game content and
  marks remain theirs. This unofficial project does not grant a license to
  the game, and it contains no game data — no XBE, no ISO, no game archives,
  no videos. The user supplies the original supported disc.
- **Brazilian Portuguese text adaptation (HNNEWGAMES v1.1):** part of the
  upstream PC port; see `licenses/PORTUGUESE-TRANSLATION.txt`. The original
  fan patch supplied no explicit redistribution license; no Portuguese
  dubbing or original English text table is included.
- **Launcher artwork:** the launcher's cover art and insignia are the
  game's official art, used only as the launcher's visual identity. They
  are not claimed as freely licensed artwork.
