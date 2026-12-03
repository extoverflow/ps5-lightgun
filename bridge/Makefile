# ps5-lightgun bridge payload. SPDX-License-Identifier: GPL-3.0-or-later
#   make            reaperd.elf, reaperd-probe.elf, sindenprobe.elf, sindencam.elf (needs PS5_PAYLOAD_SDK, see ../README.md)
#   make test       host unit tests (HID parser, Sinden tracker, Sinden protocol): host compiler only, no SDK
-include ../.env
PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
GOALS := $(or $(MAKECMDGOALS),all)
ifneq ($(filter-out test clean,$(GOALS)),)
ifeq ($(wildcard $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk),)
$(error PS5 payload SDK not found in $(PS5_PAYLOAD_SDK): set PS5_PAYLOAD_SDK (see ../README.md))
endif
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
endif

SRCS    := reaperd.c gun.c usbd.c hidparse.c log.c klog.c sinden_cam.c sinden_vision.c sinden_gun.c sha256.c
HDRS    := gun.h usbd.h hidparse.h log.h ../common/reaper_link.h klog.h sinden_cam.h sinden_vision.h sinden_gun.h sha256.h
CFLAGS  := -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -O2
LDLIBS  := -lpthread
BUILD   := build
HOSTCC  ?= cc

all: $(BUILD)/reaperd.elf $(BUILD)/reaperd-probe.elf $(BUILD)/sindenprobe.elf $(BUILD)/sindencam.elf

$(BUILD)/sindencam.elf: sindencam.c sinden_vision.c usbd.c log.c usbd.h log.h sinden_vision.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ sindencam.c sinden_vision.c usbd.c log.c $(LDLIBS)

$(BUILD)/sindenprobe.elf: sindenprobe.c usbd.c log.c usbd.h log.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ sindenprobe.c usbd.c log.c $(LDLIBS)

$(BUILD)/reaperd.elf: $(SRCS) $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDLIBS)

$(BUILD)/reaperd-probe.elf: $(SRCS) $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -DREAPERD_PROBE=1 -o $@ $(SRCS) $(LDLIBS)

$(BUILD):
	mkdir -p $@

test: | $(BUILD)
	$(HOSTCC) -std=c11 -Wall -Wextra -O1 -fsanitize=address,undefined -o $(BUILD)/test_hidparse tests/test_hidparse.c hidparse.c
	$(BUILD)/test_hidparse
	$(HOSTCC) -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -O2 -fsanitize=address,undefined -o $(BUILD)/test_vision tests/test_vision.c sinden_vision.c -lm
	$(BUILD)/test_vision
	$(HOSTCC) -std=c11 -Wall -Wextra -O1 -fsanitize=address,undefined -o $(BUILD)/test_sinden_gun tests/test_sinden_gun.c sinden_gun.c sha256.c
	$(BUILD)/test_sinden_gun

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
