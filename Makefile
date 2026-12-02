# SPDX-License-Identifier: GPL-3.0-or-later
# Sono-PS5 — PS5 audio payload (ps5-payload-sdk)
# Rebranded from a GPL-3.0 PS5 Bluetooth audio payload; the Bluetooth/A2DP core and driver stack are unchanged.
#
# The whole program is C++20, built without exceptions and RTTI. libsbc from
# third_party/sbc is C and is built unmodified. The layers:
#
#   src/core            the Bluetooth stack, A2DP and the radio; no PS5 header
#   src/service         the service state machine, the web server, the log
#   src/platform/ps5    the only code that talks to the console
#   src/platform/posix  plain files (bonds, the log file)
#   src/app             main(): builds the real objects
#
# Host tests (gtest/gmock) are built with CMake: tests/run.sh.

HERE      := $(patsubst %/,%,$(dir $(realpath $(lastword $(MAKEFILE_LIST)))))
SRC_DIR   := $(HERE)/src
BUILD_DIR := $(HERE)/build
OBJ_DIR   := $(BUILD_DIR)/obj

TOOLCHAIN ?= /opt/ps5-payload-sdk/bin
CC        := $(TOOLCHAIN)/prospero-clang
CXX       := $(TOOLCHAIN)/prospero-clang++
STRIP     := $(TOOLCHAIN)/prospero-strip

VERSION  := $(shell cat $(HERE)/VERSION)

TARGET   := $(BUILD_DIR)/sono.elf
STRIPPED := $(BUILD_DIR)/sono.stripped.elf
RELEASE_DIR := $(BUILD_DIR)/release
RELEASE  := $(RELEASE_DIR)/sono.elf

# Two-stage build, as in Kraken Mount: stage 1 is stripped and embedded in
# stage 2. The running payload writes it to /data/sono/sono.elf, so the home
# screen tile's cached page can ask elfldr (9021) to start it when it is not
# running. Without the embedded copy the tile would only open a dead page.
STAGE1_OBJ := $(BUILD_DIR)/obj-stage1
STAGE1_TARGET := $(BUILD_DIR)/stage1/sono.elf
STAGE1_STRIPPED := $(BUILD_DIR)/stage1.elf
SELF_HEADER := $(BUILD_DIR)/self_elf.h

SBC_DIR   := $(HERE)/third_party/sbc/sbc

INCLUDES := -I$(SRC_DIR) -I$(SRC_DIR)/compat -I$(SBC_DIR) -I$(BUILD_DIR)
COMMON   := -O2 -Wall -Wextra -fno-strict-aliasing -MMD -MP \
            -ffile-prefix-map=$(HERE)=. \
            -DHAVE_CONFIG_H $(INCLUDES)
ifdef DEBUG
COMMON  += -g
endif
CFLAGS   := $(COMMON)
CXXFLAGS := $(COMMON) -std=c++20 -fno-exceptions -fno-rtti \
            -DSONO_VERSION=\"$(VERSION)\"
LDFLAGS  := -lkernel_sys

CXX_SRC := $(patsubst $(SRC_DIR)/%.cpp,%,$(shell find $(SRC_DIR)/core $(SRC_DIR)/service \
             $(SRC_DIR)/platform/ps5 $(SRC_DIR)/platform/posix $(SRC_DIR)/app -name '*.cpp' | sort))
SBC_SRC := sbc sbc_primitives sbc_primitives_mmx sbc_primitives_sse

OBJS := $(addprefix $(OBJ_DIR)/,$(addsuffix .o,$(CXX_SRC))) \
        $(addprefix $(OBJ_DIR)/sbc/,$(addsuffix .o,$(SBC_SRC)))
STAGE1_OBJS := $(addprefix $(STAGE1_OBJ)/,$(addsuffix .o,$(CXX_SRC))) \
              $(addprefix $(OBJ_DIR)/sbc/,$(addsuffix .o,$(SBC_SRC)))

all: $(TARGET)

# the version is compiled into main.cpp only
$(OBJ_DIR)/app/main.o: $(HERE)/VERSION

$(BUILD_DIR)/web_page.h: $(HERE)/web/index.html $(HERE)/tools/embed.py
	@mkdir -p $(BUILD_DIR)
	python3 $(HERE)/tools/embed.py $< > $@

$(BUILD_DIR)/icon_png.h: $(HERE)/assets/icon0.png $(HERE)/tools/embed.py
	@mkdir -p $(BUILD_DIR)
	python3 $(HERE)/tools/embed.py $< icon_png > $@

# libsbc is built unmodified; compat/config.h is force-included for the
# build settings (SIMD paths, no run-time CPU probe).
$(OBJ_DIR)/sbc/%.o: $(SBC_DIR)/%.c | $(SBC_DIR)/sbc.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -include $(SRC_DIR)/compat/config.h -c $< -o $@

# Dependencies are vendored in third_party/ so a fresh clone needs no network.
$(SBC_DIR)/sbc.h:
	@echo "missing vendored file: $(SBC_DIR)/sbc.h" >&2; exit 1

# Stage 1: no embedded copy, so the build cannot depend on itself.
$(STAGE1_OBJ)/%.o: $(SRC_DIR)/%.cpp | $(BUILD_DIR)/web_page.h $(BUILD_DIR)/icon_png.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DSONO_NO_SELF -c $< -o $@

$(STAGE1_TARGET): $(STAGE1_OBJS)
	@mkdir -p $(dir $@)
	$(CXX) $(STAGE1_OBJS) -o $@ $(LDFLAGS)

$(STAGE1_STRIPPED): $(STAGE1_TARGET)
	$(TOOLCHAIN)/llvm-strip --strip-all -o $@ $<

$(SELF_HEADER): $(STAGE1_STRIPPED) $(HERE)/tools/embed.py
	python3 $(HERE)/tools/embed.py $< self_elf > $@

# Stage 2: the file the tile starts is now inside the payload.
$(OBJ_DIR)/%.o: $(SRC_DIR)/%.cpp | $(BUILD_DIR)/web_page.h $(BUILD_DIR)/icon_png.h $(SELF_HEADER)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DSONO_EMBED_SELF -c $< -o $@

$(TARGET): $(OBJS)
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(OBJS) -o $@ $(LDFLAGS)

strip: $(TARGET)
	$(STRIP) -o $(STRIPPED) $(TARGET)

# The file to put in a release: optimised (the default), without the symbol
# table and the compiler note, and with the paths of this machine taken out
# (tools/scrub_paths.py fails the build when one is left). Build it from a clean
# tree at the tag: make clean release. The file is build/release/sono.elf,
# apart from build/sono.elf, which is not scrubbed and must not be published.
release: $(TARGET)
	@mkdir -p $(RELEASE_DIR)
	$(TOOLCHAIN)/llvm-strip --strip-all -o $(RELEASE) $(TARGET)
	$(TOOLCHAIN)/llvm-objcopy --remove-section=.comment $(RELEASE)
	python3 $(HERE)/tools/scrub_paths.py $(RELEASE)
	cd $(RELEASE_DIR) && sha256sum sono.elf > sono.elf.sha256
	@echo "release file: $(RELEASE)"

clean:
	rm -rf $(BUILD_DIR)

-include $(OBJS:.o=.d) $(STAGE1_OBJS:.o=.d)

.PHONY: all strip release clean
