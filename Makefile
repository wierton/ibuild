CXX = c++
BUILD_DIR = build
TARGET = $(BUILD_DIR)/ibuild

CPPFLAGS = -Iinclude -Isrc -D_GNU_SOURCE $(EXTRA_CPPFLAGS)
CXXFLAGS = -O2 -g -std=c++11 -Wall -Wextra -Wpedantic -Wno-unused-parameter $(EXTRA_CXXFLAGS)
LDFLAGS = $(EXTRA_LDFLAGS)
LDLIBS = $(EXTRA_LDLIBS)

OBJS = $(BUILD_DIR)/main.o $(BUILD_DIR)/trace.o $(BUILD_DIR)/analyze.o

.PHONY: all check clean install

all: $(TARGET)

check: $(TARGET)
	python3 test/regression.py

$(TARGET): $(OBJS)
	mkdir -p $(BUILD_DIR)
	$(CXX) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

$(BUILD_DIR)/main.o: src/main.cpp src/trace.h
	mkdir -p $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c src/main.cpp -o $(BUILD_DIR)/main.o

$(BUILD_DIR)/trace.o: src/trace.cpp src/compiler_args.h src/trace.h
	mkdir -p $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c src/trace.cpp -o $(BUILD_DIR)/trace.o

$(BUILD_DIR)/analyze.o: src/analyze.cpp src/compiler_args.h src/trace.h
	mkdir -p $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c src/analyze.cpp -o $(BUILD_DIR)/analyze.o

install: $(TARGET)
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 0755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/ibuild

clean:
	rm -rf $(BUILD_DIR)

PREFIX = /usr/local
