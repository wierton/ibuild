CC ?= gcc
AR ?= ar
CFLAGS ?= -O2 -Wall -Wextra

BUILD_DIR := build
OBJS := $(BUILD_DIR)/add.o $(BUILD_DIR)/mul.o
LIB := $(BUILD_DIR)/libmathops.a
APP := $(BUILD_DIR)/calc

.PHONY: all clean

all: $(APP)

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/add.o: src/add.c include/mathops.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/mul.o: src/mul.c include/mathops.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

$(APP): src/main.c $(LIB) include/mathops.h
	$(CC) $(CFLAGS) -Iinclude src/main.c $(LIB) -o $@

clean:
	rm -rf $(BUILD_DIR)
