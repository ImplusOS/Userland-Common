.PHONY: all clean test

APP_NAME := $(notdir $(patsubst %/,%,$(CURDIR)))
SRC_DIR  := .
TOP_BUILD_DIR ?= ../../../Build/$(ARCH)
BUILD_DIR := $(TOP_BUILD_DIR)/Userland/$(APP_NAME)
ELF      := $(BUILD_DIR)/$(APP_NAME).ELF

APP_SRC := $(shell find $(SRC_DIR) -name '*.c' ! -path './Tests/*')
APP_OBJS := $(APP_SRC:%.c=$(BUILD_DIR)/%.o)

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
          -Wall -Wextra -Wtype-limits -Wconversion -Wsign-conversion -Wshadow -MMD -MP \
          -O2 -ffunction-sections -fdata-sections
LDFLAGS := -T ../../Source/Userland.ld -e _start -nostdlib --build-id=none --gc-sections

all: $(ELF)

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ELF): $(OBJS)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) $^ -o $@

# Host tests of the model and the copy / move / delete engine against the
# host libc (Tests/FM_Test.c). The API directory is an -iquote path so that
# <time.h> stays the host's on a case-insensitive filesystem (API has Time.h).
HOST_CC   ?= cc
TEST_DIR  := $(BUILD_DIR)/Tests
TEST_CFLAGS := -std=c11 -D_GNU_SOURCE -iquote . -iquote ../../API/Source -Wall -Wextra -O1 -g

test:
	@mkdir -p $(TEST_DIR)
	$(HOST_CC) $(TEST_CFLAGS) -o $(TEST_DIR)/FM_Test Tests/FM_Test.c FM_Model.c FM_Jobs.c FM_Edit.c
	@$(TEST_DIR)/FM_Test

clean:
	rm -rf $(BUILD_DIR)

-include $(APP_OBJS:.o=.d) $(COMMON_DEPS)
