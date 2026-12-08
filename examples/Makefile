# Builds the example firmware with avr-gcc into build/ (.elf and .hex).
MCU     = attiny85
F_CPU   = 8000000UL
CC      = avr-gcc
OBJCOPY = avr-objcopy
CFLAGS  = -mmcu=$(MCU) -DF_CPU=$(F_CPU) -Os -g -std=gnu11 -Wall -Wextra

NAMES = blink fade_pwm button_toggle knight_rider adc_bargraph wdt_sleep timer1_pwm eeprom_counter selftest
ELFS  = $(NAMES:%=build/%.elf)
HEXS  = $(NAMES:%=build/%.hex)

all: $(ELFS) $(HEXS)

build/%.elf: src/%.c | build
	$(CC) $(CFLAGS) $< -o $@

# The self test bakes in the checksum computed by the host build.
build/selftest_host: src/selftest.c | build
	cc -O2 -std=gnu11 $< -o $@

build/selftest.elf: src/selftest.c build/selftest_host
	$(CC) $(CFLAGS) -DEXPECTED=$$(./build/selftest_host)UL $< -o $@

build/%.hex: build/%.elf
	$(OBJCOPY) -O ihex -R .eeprom $< $@

build:
	mkdir -p build

.PHONY: all
