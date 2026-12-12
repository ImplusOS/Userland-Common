.PHONY: all clean copy_resources

APP_NAME := $(notdir $(patsubst %/,%,$(CURDIR)))
SRC_DIR  := .
TOP_BUILD_DIR ?= ../../../Build/$(ARCH)
BUILD_DIR := $(TOP_BUILD_DIR)/Userland/$(APP_NAME)
ELF      := $(BUILD_DIR)/$(APP_NAME).ELF

APP_SRC := $(shell find $(SRC_DIR) -name '*.c')
APP_OBJS := $(APP_SRC:%.c=$(BUILD_DIR)/%.o)

# The login screen draws with the window manager's own rasteriser, font
# renderer (FreeType), icons and theme, so that it looks like the desktop
# it leads to. Those sources are compiled in from the WM's tree.
WM_DIR := ../com.ImplusOS.windowmanager
WM_SRC := Compositor/WM_Raster.c Compositor/WM_Damage.c Font/WM_Font.c \
          UI/WM_Icons.c Theme/WM_Theme.c
WM_OBJS := $(WM_SRC:%.c=$(BUILD_DIR)/wm/%.o)
APP_OBJS += $(WM_OBJS)

include ../../Source/AppCommon.mk

OBJS := $(APP_OBJS) $(COMMON_OBJS)

CFLAGS := -ffreestanding -fno-stack-protector -fno-pic -fno-builtin \
          $(ARCH_CFLAGS) -nostdlib -nostartfiles -nodefaultlibs \
          -I. \
          -I../../../libc/I_libc/Source/include -I../../../libc/I_libc/Source/include/sys \
          -I../../Source \
          -I../../API/Source \
          -I../../../Library/Source \
          -I../../../Vendor \
          -I$(WM_DIR) \
          -I../../../Vendor/Library/freetype/include \
          -Wall -Wextra -Wtype-limits -Wconversion -Wsign-conversion -Wshadow -MMD -MP \
          -O2 -ffunction-sections -fdata-sections
LDFLAGS := -T ../../Source/Userland.ld -e _start -nostdlib --build-id=none --gc-sections -L$(TOP_BUILD_DIR)/Vendor/Library
LDLIBS := -lfreetype

RESOURCE_DIR := Resource

all: $(ELF) copy_resources

copy_resources:
	@if [ -d $(RESOURCE_DIR) ]; then \
		mkdir -p $(BUILD_DIR); \
		cp -a $(RESOURCE_DIR) $(BUILD_DIR)/; \
	fi

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/wm/%.o: $(WM_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ELF): $(OBJS)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) $^ $(LDLIBS) -o $@

clean:
	rm -rf $(BUILD_DIR)

-include $(APP_OBJS:.o=.d) $(COMMON_DEPS)
