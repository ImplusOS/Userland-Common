.PHONY: all clean copy_resources

APP_NAME := $(notdir $(patsubst %/,%,$(CURDIR)))
SRC_DIR  := .
TOP_BUILD_DIR ?= ../../../Build/$(ARCH)
BUILD_DIR := $(TOP_BUILD_DIR)/Userland/$(APP_NAME)
ELF      := $(BUILD_DIR)/$(APP_NAME).ELF

APP_SRC := $(shell find $(SRC_DIR) -name '*.c')
APP_OBJS := $(APP_SRC:%.c=$(BUILD_DIR)/%.o)

include ../../Source/AppCommon.mk

OBJS := $(APP_OBJS) $(COMMON_OBJS)

CFLAGS := -ffreestanding -fno-stack-protector -fno-pic -fno-builtin \
          $(ARCH_CFLAGS) -nostdlib -nostartfiles -nodefaultlibs \
          -I../../../libc/I_libc/Source/include -I../../../libc/I_libc/Source/include/sys \
          -I../../Source \
          -I../../API/Source \
          -Wall -Wextra -Wtype-limits -Wconversion -Wsign-conversion -Wshadow -MMD -MP
LDFLAGS := -T ../../Source/Userland.ld -e _start -nostdlib --build-id=none

RESOURCE_DIR := Resource

# Programs/<Name>/ holds unmodified Windows programs that this launcher runs
# from their own desktop entries ("Exec=/Userland/Wine/Wine.ELF
# /Userland/Wine/Programs/PuTTY/putty.exe"); each entry's TryExec names the
# .exe, so a program that was never fetched stays out of the Start menu.
# The icon and licence next to each .exe are committed; the .exe is not
# (see Userland/.gitignore). Like the Debian Wine runtime it runs on, it is
# fetched on the first build at a pinned version and sha256, and the copy in
# the source tree satisfies every later build offline. A failed download only
# warns -- the image is then built without that program -- but a checksum
# mismatch stops the build.
PROGRAMS_DIR := Programs

# Steam is the other kind: what is staged is only Valve's installer, and
# the launcher installs Steam into the signed-in user's Wine prefix on its
# first start (Programs/Steam/Steam.program, read by Start.c). The
# installer's URL carries no version -- Valve replaces the file in place --
# so STEAM_SETUP_SHA256 is the build last tested, not a pin: a different
# file is staged with a warning (the client it installs updates itself from
# the same CDN, unpinned, on every start anyway). Its icon is cut out of the
# .exe at build time (Tools/pe_icon.py) rather than committed.
#
# Steam's installer and bootstrapper are 32-bit Windows programs, which only
# the arm64 kernel runs (WoW64 through the translator,
# Docs/Architecture/Compat_Layers.md section 7.4), so Steam is staged for
# ARCH=arm64 only; STEAM=0/1 overrides that.
STEAM ?= $(if $(filter arm64,$(ARCH)),1,0)
STEAM_SETUP_SHA256 ?= 7d3654531c32d941b8cae81c4137fc542172bfa9635f169cb392f245a0a12bcb
STEAM_SETUP_URL    := https://cdn.akamai.steamstatic.com/client/installer/SteamSetup.exe
STEAM_DIR          := $(PROGRAMS_DIR)/Steam
STEAM_SETUP        := $(STEAM_DIR)/SteamSetup.exe
STEAM_ICON         := $(STEAM_DIR)/steam.png
PE_ICON            := ../../../Tools/pe_icon.py

PUTTY_VERSION ?= 0.85
PUTTY_SHA256  ?= d01fdb5aae8f112526040a39b0bfb9e27d813003178645e65f8d1cfdb2a26c87
PUTTY_URL     := https://the.earth.li/~sgtatham/putty/$(PUTTY_VERSION)/w64/putty.exe
PUTTY_EXE     := $(PROGRAMS_DIR)/PuTTY/putty.exe

all: $(ELF) programs copy_resources

.PHONY: programs fetch steam
programs: $(if $(filter 1,$(STEAM)),steam)
	@set -e; [ -f "$(PUTTY_EXE)" ] && exit 0; \
	tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	echo "fetch: $(PUTTY_URL)"; \
	if ! curl -fsSL --retry 3 -o "$$tmp/putty.exe" "$(PUTTY_URL)"; then \
		echo "WARN: could not download PuTTY $(PUTTY_VERSION); it is not staged" >&2; \
		exit $(if $(FETCH_REQUIRED),1,0); \
	fi; \
	got=$$(shasum -a 256 "$$tmp/putty.exe" 2>/dev/null || sha256sum "$$tmp/putty.exe"); \
	got=$${got%% *}; \
	if [ "$$got" != "$(PUTTY_SHA256)" ]; then \
		echo "fetch: sha256 mismatch for $(PUTTY_URL): $$got" >&2; exit 1; \
	fi; \
	mv "$$tmp/putty.exe" "$(PUTTY_EXE)"; \
	echo "fetch: PuTTY $(PUTTY_VERSION) -> $(PUTTY_EXE)"

steam:
	@set -e; if [ ! -f "$(STEAM_SETUP)" ]; then \
		tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
		echo "fetch: $(STEAM_SETUP_URL)"; \
		if ! curl -fsSL --retry 3 -o "$$tmp/SteamSetup.exe" "$(STEAM_SETUP_URL)"; then \
			echo "WARN: could not download SteamSetup.exe; Steam is not staged" >&2; \
			exit $(if $(FETCH_REQUIRED),1,0); \
		fi; \
		got=$$(shasum -a 256 "$$tmp/SteamSetup.exe" 2>/dev/null || sha256sum "$$tmp/SteamSetup.exe"); \
		got=$${got%% *}; \
		if [ "$$got" != "$(STEAM_SETUP_SHA256)" ]; then \
			echo "WARN: SteamSetup.exe is not the build last tested" >&2; \
			echo "WARN:   got    $$got" >&2; \
			echo "WARN:   tested $(STEAM_SETUP_SHA256)" >&2; \
		fi; \
		mv "$$tmp/SteamSetup.exe" "$(STEAM_SETUP)"; \
		echo "fetch: SteamSetup.exe -> $(STEAM_SETUP)"; \
	fi; \
	if [ ! -f "$(STEAM_ICON)" ] || [ "$(STEAM_SETUP)" -nt "$(STEAM_ICON)" ]; then \
		python3 -I $(PE_ICON) --size 48 "$(STEAM_SETUP)" "$(STEAM_ICON)"; \
	fi

# Download again even if a copy is present (after a version bump); unlike
# the implicit fetch in `all`, a failed download is an error here.
fetch:
	rm -f $(PUTTY_EXE) $(if $(filter 1,$(STEAM)),$(STEAM_SETUP) $(STEAM_ICON))
	@$(MAKE) --no-print-directory programs FETCH_REQUIRED=1

copy_resources: programs
	@mkdir -p $(BUILD_DIR)
	@if [ -d $(RESOURCE_DIR) ]; then \
		cp -a $(RESOURCE_DIR) $(BUILD_DIR)/; \
	fi
	@rm -rf $(BUILD_DIR)/$(PROGRAMS_DIR)
	@cp -a $(PROGRAMS_DIR) $(BUILD_DIR)/
	@if [ "$(STEAM)" != 1 ] || [ ! -f "$(STEAM_SETUP)" ]; then \
		rm -rf $(BUILD_DIR)/$(STEAM_DIR); \
	fi

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ELF): $(OBJS)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) $^ -o $@

clean:
	rm -rf $(BUILD_DIR)

-include $(APP_OBJS:.o=.d) $(COMMON_DEPS)
