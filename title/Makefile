# Reaper Range - build entry points (Linux). Based on ps5-native-app-boilerplate @ 470695e (Makefile),
# Copyright (C) 2026 BlackBearReloaded; cut down for ps5-lightgun.
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   make             dist/PPSA99733/: the app folder to copy to /data/homebrew/PPSA99733 on the console
#   make libc        rebuild runtime/libc.prx and check it against the recorded digest
#   make art         redraw sce_sys/icon0.png, pic0.dds, pic1.dds (numpy, Pillow, DejaVu Sans Bold)
#   make clean       remove build/, dist/ and the generated libc.prx
#   make distclean   also remove the downloaded SDK and zlib in .deps/

SHELL := /bin/bash
.DEFAULT_GOAL := app

RUNTIME := runtime/libc.prx
RUNTIME_INPUTS := tools/rebuild-libc.sh $(wildcard tooling/native/*.cpp tooling/native/*.hpp) \
	$(wildcard tooling/native/runtime/*.txt)

.PHONY: app libc art clean distclean

app: $(RUNTIME)
	@bash tools/build.sh

$(RUNTIME): $(RUNTIME_INPUTS)
	@bash tools/rebuild-libc.sh

libc:
	@bash tools/rebuild-libc.sh

art:
	@python3 tools/make-artwork.py

clean:
	@rm -rf -- build dist
	@rm -f -- $(RUNTIME)

distclean: clean
	@rm -rf -- .deps
