// Devices: parts of the circuit whose behaviour is an mmcode program
// (gitlab.com/matsuori/mm-code), run inside the emulator on the same
// simulated clock as the ATtiny85: script parts and boards such as the
// ESP32-WROOM-32 (configured with DeviceOptions).
//
// Memory map of a device program (pin i):
//   cell           i   output: 1 = drive high, 0 = drive low, -1 = release
//   cell in_base + i   level the pin sees (0/1), written before each run
//   cell mv_base + i   voltage the pin sees, in millivolts
// (script parts: in_base 16, mv_base 32; ESP32: pin = GPIO number, 100, 200)
// Native functions: wait_us N, wait_ms N, wait_change MS (until an input
// changes, 0 = no timeout), time_us, time_ms, print N, putc C, rand MAX,
// analog_read PIN (12-bit ADC reading, -1 if the pin has no ADC).
//
// Wiring: device pins and chip pins with the same group number (see
// ATtiny85::set_links) are one net. A device output drives the chip input
// cycle by cycle, and the device reads the chip output directly.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "attiny85.hpp"

namespace t85 {

constexpr int DEV_MAX_PINS = 64;
constexpr int DEV_OUT = 0, DEV_IN = 16, DEV_MV = 32;   // default memory map (script parts)

// How a device behaves electrically (defaults: a script part).
struct DeviceOptions {
  int      in_base   = DEV_IN;
  int      mv_base   = DEV_MV;
  double   vcc       = 0.0;        // 0 = same supply as the chip
  int      reset_pin = -1;         // pin that holds the device in reset while low (ESP32: EN)
  uint64_t no_out    = 0;          // input-only pins (writes ignored)
  uint64_t adc       = ~0ULL;      // pins analog_read works on
};

class DeviceManager {
public:
  struct Device;

  explicit DeviceManager(ATtiny85& chip);
  ~DeviceManager();

  // Compiles and (re)starts a device. On a compile error the previous
  // program (if any) keeps running and err holds the compiler messages.
  bool set(const std::string& id, int npins, const std::string& source, std::string& err,
           const DeviceOptions& opt = {});
  bool remove(const std::string& id);
  bool restart(const std::string& id);
  bool set_links(const std::string& id, const std::vector<uint8_t>& groups);
  bool set_drive(const std::string& id, int pin, Drive d, double volts);
  void window_begin();
  std::string json() const;            // "[{...}, ...]"

  // hooks called by the chip
  void service();                      // run the devices that are due
  void chip_pin_changed(int pin);

private:
  Device* find(const std::string& id) const;
  void run_device(Device& d);
  int  input_level(const Device& d, int pin, int* mv) const;
  void refresh_inputs(Device& d);
  bool apply_outputs(Device& d);
  void update_chip();
  void schedule();
  void account(Device& d);
  bool reset_held(const Device& d) const;
  void wake_on_group(uint8_t g);

  ATtiny85& chip_;
  std::vector<std::unique_ptr<Device>> devs_;
  bool in_service_ = false;
};

}  // namespace t85
