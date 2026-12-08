# ATtiny85 emulator
#   make            build build/attiny85
#   make examples   rebuild the example firmware (needs avr-gcc)
#   make test       run the self-test firmware and the mmcode testbenches
#   make clean

CXX      ?= g++
CXXFLAGS ?= -std=c++23 -O2 -Wall -Wextra
CPPFLAGS += -Isrc -Ithird_party/mmcode
BUILD    := build
SRC      := src/cpu.cpp src/periph.cpp src/loader.cpp src/disasm.cpp src/devices.cpp src/main.cpp
OBJ      := $(SRC:src/%.cpp=$(BUILD)/%.o)
BIN      := $(BUILD)/attiny85

all: $(BIN)

$(BIN): $(OBJ)
	$(CXX) $(CXXFLAGS) $(OBJ) -o $@

$(BUILD)/%.o: src/%.cpp src/attiny85.hpp src/devices.hpp | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD):
	mkdir -p $(BUILD)

examples:
	$(MAKE) -C examples

test: $(BIN)
	sh tests/run_tests.sh

clean:
	rm -rf $(BUILD)

.PHONY: all examples test clean
