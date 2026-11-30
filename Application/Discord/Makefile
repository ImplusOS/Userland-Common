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

# Resource/ is the unmodified upstream Linux Discord tarball (x86_64; on
# arm64 it runs under the translator): not built here, only staged. Not
# committed to git (see Userland/.gitignore). `make fetch` downloads the
# pinned release below from Discord, checks its sha256 and unpacks it into
# Resource/ -- the only step that needs the network; `all` never fetches.
#
# The tarball is Discord's small "distro" installer: a launcher (`discord`)
# and a bootstrap updater (`updater_bootstrap`). On first start they download
# the Discord application itself (Electron, ~95 MB) from updates.discord.com
# into the user's ~/.config/discord and keep it up to date from then on,
# exactly as on a Linux desktop -- see Start.c.
DISCORD_VERSION ?= 1.0.171
DISCORD_SHA256  ?= efc517cf1551d93bdcb6f5c03fec52c2f05eb82805bd0ab2beed671bce56fdc8
DISCORD_TARBALL := Discord.tar.gz
DISCORD_URL     := https://stable.dl2.discordapp.net/distro/app/stable/linux/x64/$(DISCORD_VERSION)/$(DISCORD_TARBALL)

all: $(ELF) copy_resources

.PHONY: fetch
fetch:
	@set -e; tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	echo "fetch: $(DISCORD_URL)"; \
	curl -fL --retry 3 -o "$$tmp/$(DISCORD_TARBALL)" "$(DISCORD_URL)"; \
	got=$$(shasum -a 256 "$$tmp/$(DISCORD_TARBALL)" 2>/dev/null || sha256sum "$$tmp/$(DISCORD_TARBALL)"); \
	got=$${got%% *}; \
	if [ "$$got" != "$(DISCORD_SHA256)" ]; then \
		echo "fetch: sha256 mismatch: $$got" >&2; exit 1; \
	fi; \
	mkdir -p "$$tmp/x"; tar -xzf "$$tmp/$(DISCORD_TARBALL)" -C "$$tmp/x"; \
	rm -rf $(RESOURCE_DIR); mv "$$tmp/x/Discord" $(RESOURCE_DIR); \
	echo "fetch: Discord $(DISCORD_VERSION) -> $(RESOURCE_DIR)/"

copy_resources:
	@if [ -d $(RESOURCE_DIR) ]; then \
		mkdir -p $(BUILD_DIR); \
		cp -a $(RESOURCE_DIR) $(BUILD_DIR)/; \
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
