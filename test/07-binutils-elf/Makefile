CC ?= gcc
AS ?= as
LD ?= ld
OBJCOPY ?= objcopy
STRIP ?= strip
CFLAGS ?= -g -O0 -Wall -Wextra

BUILD_DIR := build
APP := $(BUILD_DIR)/tool
DEBUG := $(BUILD_DIR)/tool.debug
STRIPPED := $(BUILD_DIR)/tool.stripped
FINAL := $(BUILD_DIR)/tool.final
RAW_OBJ := $(BUILD_DIR)/raw.o
RAW_EXE := $(BUILD_DIR)/raw

.PHONY: all clean

all: $(FINAL) $(RAW_EXE)

$(BUILD_DIR):
	mkdir -p $@

$(APP): src/main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(DEBUG): $(APP)
	$(OBJCOPY) --only-keep-debug $< $@

$(STRIPPED): $(APP)
	$(STRIP) --strip-debug -o $@ $<

$(FINAL): $(STRIPPED) $(DEBUG)
	$(OBJCOPY) --add-gnu-debuglink=$(DEBUG) $(STRIPPED) $@

$(RAW_OBJ): src/raw.s | $(BUILD_DIR)
	$(AS) -o $@ $<

$(RAW_EXE): $(RAW_OBJ)
	$(LD) -o $@ $<

clean:
	rm -rf $(BUILD_DIR)
