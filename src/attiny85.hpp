// ATtiny85 emulator: CPU core (AVR25 instruction set) + on-chip peripherals.
//
// Memory map (datasheet section 5):
//   flash   : 8 KB, 4096 words, PC is a word address (12 bits)
//   data    : 0x000-0x01F registers r0..r31
//             0x020-0x05F I/O registers (I/O address + 0x20)
//             0x060-0x25F 512 bytes SRAM
//   eeprom  : 512 bytes
//
// Pins PB0..PB5 are modelled electrically: the program drives them through
// DDRB/PORTB (or a timer's output-compare unit) and the outside world drives
// them with set_drive(). PB5 is treated as a normal I/O pin (as if the
// RSTDISBL fuse were programmed).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace t85 {

constexpr uint32_t FLASH_BYTES  = 8192;
constexpr uint16_t FLASH_WORDS  = FLASH_BYTES / 2;
constexpr uint16_t PC_MASK      = FLASH_WORDS - 1;
constexpr uint16_t IO_BASE      = 0x20;
constexpr uint16_t SRAM_BASE    = 0x60;
constexpr uint16_t SRAM_BYTES   = 512;
constexpr uint16_t DATA_END     = SRAM_BASE + SRAM_BYTES;   // 0x260
constexpr uint16_t RAMEND       = DATA_END - 1;             // 0x25F
constexpr uint16_t EEPROM_BYTES = 512;
constexpr int      NPINS        = 6;                        // PB0..PB5

// SREG bit numbers
enum { SREG_C, SREG_Z, SREG_N, SREG_V, SREG_S, SREG_H, SREG_T, SREG_I };

// I/O register addresses (I/O space), from the register summary (section 23).
namespace io {
enum : uint8_t {
  ADCSRB = 0x03, ADCL   = 0x04, ADCH   = 0x05, ADCSRA = 0x06, ADMUX  = 0x07,
  ACSR   = 0x08, USICR  = 0x0D, USISR  = 0x0E, USIDR  = 0x0F, USIBR  = 0x10,
  GPIOR0 = 0x11, GPIOR1 = 0x12, GPIOR2 = 0x13, DIDR0  = 0x14, PCMSK  = 0x15,
  PINB   = 0x16, DDRB   = 0x17, PORTB  = 0x18, EECR   = 0x1C, EEDR   = 0x1D,
  EEARL  = 0x1E, EEARH  = 0x1F, PRR    = 0x20, WDTCR  = 0x21, DWDR   = 0x22,
  DTPS1  = 0x23, DT1B   = 0x24, DT1A   = 0x25, CLKPR  = 0x26, PLLCSR = 0x27,
  OCR0B  = 0x28, OCR0A  = 0x29, TCCR0A = 0x2A, OCR1B  = 0x2B, GTCCR  = 0x2C,
  OCR1C  = 0x2D, OCR1A  = 0x2E, TCNT1  = 0x2F, TCCR1  = 0x30, OSCCAL = 0x31,
  TCNT0  = 0x32, TCCR0B = 0x33, MCUSR  = 0x34, MCUCR  = 0x35, SPMCSR = 0x37,
  TIFR   = 0x38, TIMSK  = 0x39, GIFR   = 0x3A, GIMSK  = 0x3B, SPL    = 0x3D,
  SPH    = 0x3E, SREG   = 0x3F,
};
}  // namespace io

// Name of an I/O register (nullptr if reserved).
const char* io_name(uint8_t ioaddr);

// How the outside world drives a pin.
enum class Drive : uint8_t { Float, Low, High, Analog };
const char* drive_name(Drive d);

// A symbol from an ELF file (functions: byte address in flash,
// objects: address in data space).
struct Symbol {
  std::string name;
  uint32_t    addr = 0;
  uint32_t    size = 0;
};

class ATtiny85 {
public:
  explicit ATtiny85(uint32_t base_hz = 8000000, bool ckdiv8 = false);

  // ---------------------------------------------------------------- program
  // Loads .hex (Intel HEX), .elf or raw .bin. Detected from the content.
  bool load_file(const std::string& path, std::string& err);
  bool load_hex(const std::string& text, std::string& err);
  bool load_elf(const std::vector<uint8_t>& file, std::string& err);
  void load_bin(const std::vector<uint8_t>& file);
  // Power-on (or other) reset. cause: MCUSR bit (1=PORF 2=EXTRF 8=WDRF).
  void reset(uint8_t cause = 0x01);

  // -------------------------------------------------------------- execution
  // Executes one instruction, one interrupt entry, or one slice of sleep.
  // Returns the CPU cycles it took (0 if the CPU is halted).
  int  step();
  void run_cycles(uint64_t n);
  void run_ps(uint64_t ps);                       // simulated picoseconds
  void run_us(double us) { run_ps(static_cast<uint64_t>(us * 1e6)); }

  bool halted() const { return halted_; }
  bool sleeping() const { return sleeping_; }
  const std::string& error() const { return error_; }
  // True once after a BREAK instruction or a breakpoint (cleared by run_*).
  bool break_hit() const { return break_hit_; }
  void set_breakpoint(uint16_t word_addr, bool on);
  void clear_breakpoints();

  // ---------------------------------------------------------- outside world
  void   set_drive(int pin, Drive d, double volts = 0.0);
  Drive  drive(int pin) const { return drive_[pin]; }
  double drive_volts(int pin) const { return volts_[pin]; }
  void   set_vcc(double v);
  // Pins wired together outside the chip: pins with the same non-zero group
  // number are one net. A floating input in a group follows any output pin of
  // the group, cycle by cycle (e.g. PB0 wired to PB3).
  void   set_links(const std::array<uint8_t, NPINS>& groups);
  uint8_t link(int pin) const { return links_[pin]; }
  // Level external devices drive on each net group (-1 = none), e.g. a
  // script part's output wired to a chip input. See devices.hpp.
  void   set_group_drives(const std::array<int8_t, 256>& drives);

  // Scheduler hook: on_event() is called as soon as time_ps >= event_ps
  // (used to run script parts at the right simulated time).
  uint64_t event_ps = UINT64_MAX;
  std::function<void()> on_event;
  double vcc() const { return vcc_; }

  // ----------------------------------------------------------- observation
  bool    level(int pin) const { return (levels_ >> pin) & 1; }  // electrical level
  bool    is_output(int pin) const { return (data[IO_BASE + io::DDRB] >> pin) & 1; }
  double  pin_voltage(int pin) const;
  // Duty-cycle statistics over a window (used for LED brightness).
  void    window_begin();
  double  duty_high(int pin) const;      // fraction of the window driven high
  double  duty_low(int pin) const;       // fraction of the window driven low
  uint32_t edges(int pin) const { return edges_[pin]; }
  // Name of the alternate function currently controlling/reading a pin.
  std::string pin_function(int pin) const;

  double   cpu_hz() const { return 1e12 / static_cast<double>(period_ps_); }
  uint32_t base_hz() const { return base_hz_; }
  uint16_t sp() const;
  uint8_t  sreg() const { return data[IO_BASE + io::SREG]; }
  uint8_t  peek(uint16_t addr) const;      // data space, no side effects
  void     poke(uint16_t addr, uint8_t v); // data space, with side effects
  uint16_t flash_word(uint16_t word_addr) const;

  // Disassembles the instruction at a word address. *words gets 1 or 2.
  std::string disasm(uint16_t word_addr, int* words = nullptr) const;
  // "main+0x12" for a word address, or "" if no symbols.
  std::string symbol_for(uint16_t word_addr) const;
  const std::vector<Symbol>& functions() const { return funcs_; }
  const std::vector<Symbol>& variables() const { return vars_; }
  const Symbol* find_variable(const std::string& name) const;

  // One-line JSON snapshot (used by the HTTP front end).
  std::string state_json() const;

  // Called whenever a pin's electrical level changes.
  std::function<void(int pin, bool level, uint64_t time_ps)> on_pin_change;

  // ------------------------------------------------------------ raw state
  std::array<uint8_t, FLASH_BYTES>  flash{};
  std::array<uint8_t, DATA_END>     data{};    // r0..r31, I/O, SRAM
  std::array<uint8_t, EEPROM_BYTES> eeprom{};
  uint16_t pc           = 0;
  uint64_t cycles       = 0;
  uint64_t instructions = 0;
  uint64_t time_ps      = 0;
  uint32_t program_bytes = 0;

private:
  // CPU
  int      execute();
  int      illegal(uint16_t op);
  uint16_t fetch(uint16_t a) const { return flash[(a & PC_MASK) * 2] | (flash[(a & PC_MASK) * 2 + 1] << 8); }
  static bool is_two_word(uint16_t op);
  uint8_t  read_data(uint16_t a);
  void     write_data(uint16_t a, uint8_t v);
  void     push(uint8_t v);
  uint8_t  pop();
  void     set_sp(uint16_t v);
  uint8_t& SR() { return data[IO_BASE + io::SREG]; }
  uint8_t  alu_add(uint8_t a, uint8_t b, uint8_t c);
  uint8_t  alu_sub(uint8_t a, uint8_t b, uint8_t c, bool keep_z);
  void     alu_logic(uint8_t r);
  void     alu_shift(uint8_t r, bool carry);
  int      pending_vector() const;
  int      enter_interrupt(int vec);

  // I/O
  uint8_t io_read(uint8_t a);
  void    io_write(uint8_t a, uint8_t v);
  uint8_t& IO(uint8_t a) { return data[IO_BASE + a]; }
  uint8_t  IO(uint8_t a) const { return data[IO_BASE + a]; }

  // Peripherals
  void tick(int n);
  void update_pins();
  void account_duty();
  void timer0_clock(int n);
  void timer0_tick();
  void timer0_match(int ch);
  void timer1_clock(int n, uint64_t dt_ps);
  void timer1_tick();
  void update_oc();
  void adc_start();
  void adc_clock(int n);
  void adc_complete();
  void acomp_update();
  void wdt_clock(uint64_t dt_ps);
  void set_clock_prescaler(uint8_t clkps);

  // Clock
  uint32_t base_hz_;
  bool     ckdiv8_;
  uint64_t period_ps_ = 125000;

  // CPU state
  bool halted_     = false;
  bool sleeping_   = false;
  bool sei_delay_  = false;   // one instruction runs after SEI/RETI
  bool break_hit_  = false;
  std::string error_;
  std::vector<bool> breakpoints_;
  bool any_breakpoint_ = false;

  // Pins
  int  linked_value(int pin, uint8_t ddr, uint8_t outbits) const;
  void idle_until(uint64_t end_ps);
  std::array<uint8_t, NPINS> links_{};
  std::array<int8_t, 256>    group_drive_{};
  std::array<Drive, NPINS>  drive_{};
  std::array<double, NPINS> volts_{};
  double  vcc_ = 5.0;
  uint8_t levels_ = 0;        // electrical levels
  uint8_t din_ = 0;           // digital input (after DIDR0) = PINB
  uint8_t drv_hi_ = 0, drv_lo_ = 0;
  uint8_t oc_mask_ = 0, oc_val_ = 0;   // pins overridden by timers
  bool    in_update_ = false;
  std::array<uint64_t, NPINS> hi_ps_{}, lo_ps_{};
  std::array<uint32_t, NPINS> edges_{};
  uint64_t window_start_ = 0, acc_ps_ = 0;

  // Timer0
  uint32_t psc0_ = 0;
  bool     t0_up_ = true;
  uint8_t  ocr0a_ = 0, ocr0b_ = 0;      // active (double-buffered) values
  bool     oc0a_ = false, oc0b_ = false;
  uint32_t t0_ext_ = 0;                 // pending external T0 clocks

  // Timer1
  uint32_t psc1_ = 0;
  uint64_t pck_acc_ps_ = 0;
  uint8_t  ocr1a_ = 0, ocr1b_ = 0;
  bool     oc1a_ = false, oc1b_ = false;

  // ADC / comparator
  int64_t adc_left_ = 0;
  bool    adc_first_ = true;
  bool    aco_ = false;

  // Watchdog, EEPROM, timed sequences
  uint64_t wdt_ps_ = 0;
  uint64_t ee_busy_ps_ = 0;
  int      eempe_left_ = 0;
  int      clkpce_left_ = 0;

  // Symbols
  std::vector<Symbol> funcs_, vars_;
};

}  // namespace t85
