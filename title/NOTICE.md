# Notices

## From ps5-native-app-boilerplate

This folder started as [ps5-native-app-boilerplate](https://github.com/blackbearreloaded/ps5-native-app-boilerplate)
at commit `470695e`, Copyright (C) 2026 BlackBearReloaded, GPL-3.0-or-later. Kept from it, unchanged unless noted:

- `tooling/prospero-clang18`, `tooling/native/` (start-up code, C++ runtime glue, linker script, the ELF/FSELF
  converter and the libc generator with its manifests under `tooling/native/runtime/`)
- `tools/rebuild-libc.sh`, `tools/setup-native-dependencies.sh`, `tools/validate-assets.sh`
- `runtime/libc.prx.sha256`
- `LICENSE`
- `tools/build.sh` and `Makefile`: cut down to building the app folder (no PacBrew, image formats, extra runtime
  modules, deploy, lint or test targets)
- `src/renderer.{hpp,cpp}`: the VideoOut set-up, tiling formula and glyphs 0-9 A-Z (cited in the file)

Not kept: the boilerplate's demo program, documentation, PowerShell and Windows tooling, packaging (`.ffpkg`,
`.ffpfsc`), PacBrew, deploy, lint, format and test tooling, and its art and selection music (BlackBearReloaded's
BlackBear icon, artwork and track).

Upstream's notes on these parts, in short: the ELF converter, FSELF writer, libc generator and the generated
`runtime/libc.prx` are independently authored GPL-3.0-or-later code; `libc.prx` contains compatibility stubs,
start-up code and loader metadata and no Sony runtime implementation. SharpProspero was a format reference
upstream and is not used by the build.

## Downloaded at build time

`tools/setup-native-dependencies.sh` downloads into the ignored `.deps/native/`, checks the SHA-256 digests and
does not redistribute them:

- [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk) v0.42
  (`8cfbc7cd5811e719eb4f0c47eea668d3dc7b40bc8ab11c4a5031d40c23ec02da`): headers, import stubs, lld wrapper.
  The LLVM libc++ headers in it keep their Apache-2.0 WITH LLVM-exception licence.
- zlib 1.3.2 (`bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16`), built locally for the host tool.

No Sony SDK file, proprietary runtime module, key or game file is included.

## Other sources

- `src/ps5_pad.hpp`: from [ps5-native-gamepad-input-research](https://github.com/blackbearreloaded/ps5-native-gamepad-input-research)
  at `16e9b95` (`include/ps5_pad.hpp`), GPL-3.0, unchanged apart from its header comment.
- The Reaper calibration bytes and order in `src/main.cpp`: Batocera (batocera.linux @ `f0356f5`), GPL-3.0, cited
  in the file.

## Ours

`src/` (apart from the parts above), `sce_sys/param.json`, `tools/make-artwork.py` and the art it draws
(`sce_sys/icon0.png`, `pic0.dds`, `pic1.dds`) are ps5-lightgun's own, GPL-3.0-or-later. The art's text is set in
DejaVu Sans Bold (free licence, Bitstream Vera derived).
