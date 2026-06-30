CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -fPIC
LDFLAGS ?=
LDLIBS ?= -lm -ldl

BUILD_DIR := build
CORE_OBJS := $(BUILD_DIR)/core.o $(BUILD_DIR)/stats.o
PLUGIN_OBJS := $(BUILD_DIR)/plugin.o
APP := $(BUILD_DIR)/app
STATIC_LIB := $(BUILD_DIR)/libcore.a
SHARED_LIB := $(BUILD_DIR)/libplugin.so

.PHONY: all clean run

all: $(APP)

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/core.o: src/core.c include/core.h include/stats.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/stats.o: src/stats.c include/stats.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/plugin.o: src/plugin.c include/core.h include/stats.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

$(STATIC_LIB): $(CORE_OBJS)
	ar rcs $@ $^

$(SHARED_LIB): $(PLUGIN_OBJS) $(STATIC_LIB)
	$(CC) -shared $(LDFLAGS) -o $@ $(PLUGIN_OBJS) $(STATIC_LIB) $(LDLIBS)

$(APP): src/main.c $(STATIC_LIB) $(SHARED_LIB) include/core.h
	$(CC) $(CFLAGS) -Iinclude src/main.c $(STATIC_LIB) -L$(BUILD_DIR) -lplugin -Wl,-rpath,'$$ORIGIN' $(LDLIBS) -o $@

run: $(APP)
	./$(APP)

clean:
	rm -rf $(BUILD_DIR)
