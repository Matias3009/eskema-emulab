#!/bin/sh
# Runs every mmcode testbench against its example firmware.
# Usage: sh tests/run_tests.sh   (or: make test)
cd "$(dirname "$0")/.." || exit 2
EMU=./build/attiny85
FW=examples/build
TB=examples/testbench
fail=0
run() {
  printf '%-28s ' "$2"
  if out=$("$EMU" "$FW/$1" --script "$TB/$2" 2>&1); then
    echo "ok   ($(echo "$out" | tail -1 | sed 's/testbench: //'))"
  else
    echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1
  fi
}
run selftest.elf       tb_selftest.mm
run blink.elf          tb_blink.mm
run button_toggle.elf  tb_button.mm
run fade_pwm.elf       tb_fade.mm
run knight_rider.elf   tb_knight.mm
run adc_bargraph.elf   tb_adc.mm
run wdt_sleep.elf      tb_wdt.mm
run timer1_pwm.elf     tb_timer1.mm
run eeprom_counter.elf tb_eeprom.mm
if command -v python3 >/dev/null 2>&1; then               # script parts (mmcode devices)
  if out=$(python3 tests/test_devices.py 2>&1); then
    printf '%-28s ok   (%s)\n' "test_devices.py" "$(echo "$out" | tail -1)"
  else
    echo "test_devices.py              FAIL"; echo "$out" | sed 's/^/    /'; fail=1
  fi
fi
if command -v python3 >/dev/null 2>&1; then               # ESP32 lab (QEMU; skipped if not installed)
  if out=$(python3 tests/test_esp32.py 2>&1); then
    printf '%-28s ok   (%s)\n' "test_esp32.py" "$(echo "$out" | tail -1)"
  else
    echo "test_esp32.py                FAIL"; echo "$out" | sed 's/^/    /'; fail=1
  fi
fi
[ $fail -eq 0 ] && echo "all testbenches passed" || echo "some testbenches FAILED"
exit $fail
