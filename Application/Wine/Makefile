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

PUTTY_VERSION ?= 0.85
PUTTY_SHA256  ?= d01fdb5aae8f112526040a39b0bfb9e27d813003178645e65f8d1cfdb2a26c87
PUTTY_URL     := https://the.earth.li/~sgtatham/putty/$(PUTTY_VERSION)/w64/putty.exe
PUTTY_EXE     := $(PROGRAMS_DIR)/PuTTY/putty.exe

all: $(ELF) programs copy_resources

.PHONY: programs fetch
programs:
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

# Download again even if a copy is present (after a version bump); unlike
# the implicit fetch in `all`, a failed download is an error here.
fetch:
	rm -f $(PUTTY_EXE)
	@$(MAKE) --no-print-directory programs FETCH_REQUIRED=1

copy_resources: programs
	@mkdir -p $(BUILD_DIR)
	@if [ -d $(RESOURCE_DIR) ]; then \
		cp -a $(RESOURCE_DIR) $(BUILD_DIR)/; \
	fi
	@rm -rf $(BUILD_DIR)/$(PROGRAMS_DIR)
	@cp -a $(PROGRAMS_DIR) $(BUILD_DIR)/

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ELF): $(OBJS)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) $^ -o $@

clean:
	rm -rf $(BUILD_DIR)

-include $(APP_OBJS:.o=.d) $(COMMON_DEPS)
