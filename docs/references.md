# References

Re-clone at these commits to check a citation.

| Repo | Commit | Licence | Used for |
|---|---|---|---|
| batocera-linux/batocera.linux | `f0356f5` | GPL-3.0 | `package/batocera/controllers/guns/retroshooter-guns/`: Reaper device names, button/key map, calibration bytes and order |
| bl1tmaps/RetroshooterRS3Calibrator | (2026-09-26 tip) | GPL-2.0 | confirms the Reaper calibration bytes on a desktop Linux (`calibrate.py:210-252`) |
| Fusion-Lightguns/Hook-Of-The-Reaper | (2026-05-15 tip) | GPL-3.0 | Reaper serial commands (`data/rs3Reaper.hor`, `Global.h:67-93`, `HookerEngine/HookCOMPort.cpp:137-160`) |
| schlarpc/sindenrs | `9c287a7` | MIT | Sinden ids, serial protocol, handshake constants, button reports, firmware hazards (`src/ids.rs`, `src/protocol/`, `src/gun.rs`, `docs/notes.md`) |
| djalexkidd/opensinden | `210c993` | WTFPL | second look at the Sinden protocol |
| nothings/stb | `6b5799bae8a1` | public domain / MIT | `bridge/third_party/stb_image.h` (JPEG decoder for the Sinden camera) |
| slashbot28/Buzz-USB-drivers-for-PS5 | `4219a8f` | GPL-3.0-or-later | libSceUsbd from a payload, bridge-to-app over localhost UDP |
| rbalage/mkb-global | `ea933e6` | GPL-3.0 | ugen transport notes, "no /dev/uhid" (`docs/HID.md`) |
| blackbearreloaded/ps5-native-app-boilerplate | `470695e` | GPL-3.0-or-later | the whole `title/` build, VideoOut, tiling, font |
| blackbearreloaded/ps5-native-gamepad-input-research | `16e9b95` | GPL-3.0 | `title/src/ps5_pad.hpp`, pad lifecycle; libSceMouse is relative-only |
| OpenOrbis/OpenOrbis-PS4-Toolchain | master | GPL-3.0 | `include/orbis/Usbd.h`: libSceUsbd function names and signatures |
| ps5-payload-dev/sdk | v0.45 | GPL-3.0 (toolchain files) | bridge build |

Specifications: USB Video Class 1.1 (probe/commit, payload headers, controls), USB CDC 1.2 (line coding,
control line state), FIPS 180-4 (SHA-256).

Web pages: https://retroshooter.com/compatibility/ , https://retroshooter.com/?p=22789 (RS3 Reaper product
page), https://wiki.batocera.org/emulators:lightgun_games.
