CC ?= gcc
BUILD_DIR ?= build

.PHONY: all clean

all: \
	$(BUILD_DIR)/direct_app \
	$(BUILD_DIR)/chain_app \
	$(BUILD_DIR)/dir_app \
	$(BUILD_DIR)/multi_app \
	$(BUILD_DIR)/header_app \
	$(BUILD_DIR)/tree_app

$(BUILD_DIR)/direct.c: src/main.c
	mkdir -p $(BUILD_DIR)
	cp src/main.c $(BUILD_DIR)/direct.c

$(BUILD_DIR)/direct_app: $(BUILD_DIR)/direct.c
	$(CC) $(BUILD_DIR)/direct.c -o $(BUILD_DIR)/direct_app

$(BUILD_DIR)/chain1.c: src/chain.c
	mkdir -p $(BUILD_DIR)
	cp src/chain.c $(BUILD_DIR)/chain1.c

$(BUILD_DIR)/chain2.c: $(BUILD_DIR)/chain1.c
	cp $(BUILD_DIR)/chain1.c $(BUILD_DIR)/chain2.c

$(BUILD_DIR)/chain_app: $(BUILD_DIR)/chain2.c
	$(CC) $(BUILD_DIR)/chain2.c -o $(BUILD_DIR)/chain_app

$(BUILD_DIR)/copies/dir_main.c: src/dir_main.c
	mkdir -p $(BUILD_DIR)/copies
	cp src/dir_main.c $(BUILD_DIR)/copies/

$(BUILD_DIR)/dir_app: $(BUILD_DIR)/copies/dir_main.c
	$(CC) $(BUILD_DIR)/copies/dir_main.c -o $(BUILD_DIR)/dir_app

$(BUILD_DIR)/multi_a.c $(BUILD_DIR)/multi_b.c: src/multi_a.c src/multi_b.c
	mkdir -p $(BUILD_DIR)
	cp src/multi_a.c src/multi_b.c $(BUILD_DIR)/

$(BUILD_DIR)/multi_app: $(BUILD_DIR)/multi_a.c $(BUILD_DIR)/multi_b.c
	$(CC) $(BUILD_DIR)/multi_a.c $(BUILD_DIR)/multi_b.c -o $(BUILD_DIR)/multi_app

$(BUILD_DIR)/header_main.c: src/header_main.c
	mkdir -p $(BUILD_DIR)
	cp src/header_main.c $(BUILD_DIR)/header_main.c

$(BUILD_DIR)/include/copied.h: src/include/copied.h
	mkdir -p $(BUILD_DIR)/include
	cp src/include/copied.h $(BUILD_DIR)/include/copied.h

$(BUILD_DIR)/header_app: $(BUILD_DIR)/header_main.c $(BUILD_DIR)/include/copied.h
	$(CC) -I$(BUILD_DIR)/include $(BUILD_DIR)/header_main.c -o $(BUILD_DIR)/header_app

$(BUILD_DIR)/tree_copy/tree_main.c $(BUILD_DIR)/tree_copy/include/tree.h: src/tree
	mkdir -p $(BUILD_DIR)
	cp -a src/tree $(BUILD_DIR)/tree_copy

$(BUILD_DIR)/tree_app: $(BUILD_DIR)/tree_copy/tree_main.c $(BUILD_DIR)/tree_copy/include/tree.h
	$(CC) -I$(BUILD_DIR)/tree_copy/include $(BUILD_DIR)/tree_copy/tree_main.c -o $(BUILD_DIR)/tree_app

clean:
	rm -rf $(BUILD_DIR)
