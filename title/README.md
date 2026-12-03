# Reaper Range

A lightgun test range for PS5 OS (title `PPSA99733`), the test title of ps5-lightgun. It shows that a light gun
works on the console: aim, buttons, calibration and recoil, for the Retro Shooter RS3 Reaper and the Sinden
Lightgun. The gun itself is read by the bridge payload `reaperd.elf` (`../bridge/`), which sends its state to this
title over localhost UDP (`../common/reaper_link.h`): a PS5 title cannot open USB devices from its sandbox.

## Screens

| Menu entry | What it does |
|---|---|
| SHOOTING RANGE | Targets appear at random places for a few seconds each; shoot them. Score, hits and accuracy at the top. |
| CALIBRATE GUN | Reaper: the gun's own four-point calibration (centre, top-left, bottom-right, top-right), stored in the gun. Sinden: shoot the targets; the bridge works out the gun's line of sight from the camera and saves it on the console. |
| BUTTON TEST | Every gun button lights up while held, with the key and button bytes the bridge reports. |
| RECOIL: GUN / GAME / OFF | Reaper (24 V hub): the gun's own recoil on every pull, recoil only on shots the game counts, or none. |
| SINDEN BORDER | The white border the Sinden's camera looks for. It turns on by itself when a Sinden is connected, and the game is then scaled to fit inside it. |

A diagnostics panel (stick press on the gun, Options on the DualSense) shows the bridge link, the gun, its raw
position and buttons.

## Controls

| | Gun | DualSense |
|---|---|---|
| Shoot / pick | trigger (or front 1 in the menu) | R2 / Cross |
| Move in the menu | stick or D-pad up/down | D-pad |
| Menu | front 2 | Circle |
| Calibrate | hold front 2 (Reaper, about 4 s) or the right front button (Sinden) | Triangle |
| Diagnostics | stick press | Options |

Without a gun, the DualSense's left stick aims, so the title can also be checked without one.

## Build

From this folder (or `make -C title` from the top of the repo); see the top README for the tools to install:

```
make             # dist/PPSA99733/: copy it to /data/homebrew/PPSA99733 on the console
make art         # redraw the home screen art in sce_sys/ (only after changing tools/make-artwork.py)
make libc        # rebuild runtime/libc.prx and check it against the recorded digest
make clean       # remove build/, dist/ and the generated libc.prx
make distclean   # also remove the downloaded SDK and zlib in .deps/
```

The first build downloads the PS5 payload SDK v0.42 and zlib 1.3.2 into `.deps/`, checks their SHA-256 digests,
and builds zlib for the host tool.

How the build works (`tools/build.sh`):

1. `tooling/prospero-clang18` compiles `src/` for the PS5 with Clang 18 and the SDK's headers.
2. The SDK's lld links it with `tooling/native/app_crt.cpp` (start-up) and the SDK's import stubs into a PIE.
3. A host tool built from `tooling/native/` converts the PIE to the PS5's ELF layout and signs it as a
   development FSELF (`eboot.bin`).
4. `runtime/libc.prx`, a small libc module generated from `tooling/native/libc_builder.cpp` and checked
   against `runtime/libc.prx.sha256`, goes to `sce_module/`; `sce_sys/` holds `param.json` and the art.

## Files

| Path | What |
|---|---|
| `src/main.cpp` | Screens, game logic, calibration flow |
| `src/input.{hpp,cpp}` | One aim and trigger source from the gun (through the bridge) or the DualSense |
| `src/gunlink.{hpp,cpp}` | The title's side of the UDP link to the bridge |
| `src/renderer.{hpp,cpp}` | CPU drawing into a linear canvas, the Sinden border and inset scaling, VideoOut |
| `src/ps5_pad.hpp` | DualSense (libScePad) declarations |
| `sce_sys/` | `param.json` (title id, name), `icon0.png`, `pic0.dds` (selection background), `pic1.dds` (launch background) |
| `tools/` | `build.sh`, `rebuild-libc.sh`, `setup-native-dependencies.sh`, `validate-assets.sh`, `make-artwork.py` |
| `tooling/` | The PS5 compiler wrapper, linker script, start-up code, ELF/FSELF converter and libc generator |
| `runtime/libc.prx.sha256` | The expected digest of the generated libc module |

## Credits

The build, the PS5 tooling, the libc module and the VideoOut set-up come from BlackBearReloaded's
[ps5-native-app-boilerplate](https://github.com/blackbearreloaded/ps5-native-app-boilerplate) at `470695e`, and
`src/ps5_pad.hpp` from
[ps5-native-gamepad-input-research](https://github.com/blackbearreloaded/ps5-native-gamepad-input-research) at
`16e9b95`, both GPL-3.0. What was kept and changed is in `NOTICE.md`.
