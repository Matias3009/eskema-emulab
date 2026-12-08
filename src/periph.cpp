// ATtiny85 on-chip peripherals: I/O ports, Timer/Counter0, Timer/Counter1,
// ADC, analog comparator, watchdog, EEPROM, clock prescaler, sleep.
// Section numbers refer to the ATtiny25/45/85 datasheet (2586Q-AVR-08/2013).

#include "attiny85.hpp"

#include <algorithm>
#include <cmath>

namespace t85 {

namespace {
// ADC channel -> pin (ADC0=PB5, ADC1=PB2, ADC2=PB4, ADC3=PB3)
constexpr int kAdcPin[4] = {5, 2, 4, 3};
constexpr uint64_t kPs16ms = 16000000000ULL;  // watchdog base time-out
constexpr uint64_t kPckPs  = 15625;           // 64 MHz PLL clock period
}  // namespace

const char* drive_name(Drive d)
{
  switch (d)
    {
    case Drive::Low:    return "low";
    case Drive::High:   return "high";
    case Drive::Analog: return "analog";
    default:            return "float";
    }
}

// ------------------------------------------------------------ construction

ATtiny85::ATtiny85(uint32_t base_hz, bool ckdiv8) : base_hz_(base_hz), ckdiv8_(ckdiv8)
{
  breakpoints_.assign(FLASH_WORDS, false);
  group_drive_.fill(-1);
  drive_.fill(Drive::Float);
  volts_.fill(0.0);
  flash.fill(0xFF);  // erased flash
  eeprom.fill(0xFF);
  reset(0x01);
}

void ATtiny85::reset(uint8_t cause)
{
  const uint8_t old_mcusr = IO(io::MCUSR);
  const bool power_on = cause & 0x01;

  std::fill(data.begin(), data.begin() + SRAM_BASE, 0);   // registers + I/O
  if (power_on) std::fill(data.begin() + SRAM_BASE, data.end(), 0);

  IO(io::SPL)    = RAMEND & 0xFF;
  IO(io::SPH)    = RAMEND >> 8;
  IO(io::OCR1C)  = 0xFF;
  IO(io::OSCCAL) = 0x80;
  IO(io::MCUSR)  = power_on ? 0x01 : static_cast<uint8_t>((old_mcusr | cause) & 0x0F);
  if (cause & 0x08) IO(io::WDTCR) = 0x08;  // WDRF keeps the watchdog enabled (16 ms)

  set_clock_prescaler(ckdiv8_ ? 3 : 0);

  pc = 0;
  halted_ = sleeping_ = sei_delay_ = break_hit_ = false;
  error_.clear();

  psc0_ = psc1_ = 0;
  t0_up_ = true;
  ocr0a_ = ocr0b_ = ocr1a_ = ocr1b_ = 0;
  oc0a_ = oc0b_ = oc1a_ = oc1b_ = false;
  t0_ext_ = 0;
  pck_acc_ps_ = 0;
  adc_left_ = 0;
  adc_first_ = true;
  aco_ = false;
  wdt_ps_ = ee_busy_ps_ = 0;
  eempe_left_ = clkpce_left_ = 0;
  oc_mask_ = oc_val_ = 0;
  update_pins();
}

void ATtiny85::set_clock_prescaler(uint8_t clkps)
{
  clkps = std::min<uint8_t>(clkps & 0x0F, 8);
  period_ps_ = static_cast<uint64_t>(std::llround(1e12 * (1u << clkps) / base_hz_));
  IO(io::CLKPR) = clkps;
}

// ----------------------------------------------------------------- I/O bus

uint8_t ATtiny85::io_read(uint8_t a)
{
  return IO(a & 0x3F);
}

void ATtiny85::io_write(uint8_t a, uint8_t v)
{
  a &= 0x3F;
  const uint8_t old = IO(a);
  switch (a)
    {
    // ---- port B (section 10)
    case io::PINB:                       // writing 1 toggles PORTB
      if (v & 0x3F) { IO(io::PORTB) ^= v & 0x3F; update_pins(); }
      return;
    case io::PORTB:
    case io::DDRB:
      IO(a) = v & 0x3F;
      update_pins();
      return;
    case io::MCUCR:
      IO(a) = v;
      update_pins();
      return;
    case io::DIDR0:
    case io::PCMSK:
      IO(a) = v & 0x3F;
      update_pins();
      return;

    // ---- interrupt flags: write 1 to clear
    case io::GIFR:  IO(a) &= static_cast<uint8_t>(~(v & 0x60)); return;
    case io::TIFR:  IO(a) &= static_cast<uint8_t>(~(v & 0x7E)); return;
    case io::GIMSK: IO(a) = v & 0x60; return;
    case io::TIMSK: IO(a) = v & 0x7E; return;

    // ---- Timer/Counter0 (section 11)
    case io::TCCR0A:
      IO(a) = v & 0xF3;
      if (!(v & 1)) { ocr0a_ = IO(io::OCR0A); ocr0b_ = IO(io::OCR0B); }  // non-PWM: unbuffered
      update_oc();
      return;
    case io::TCCR0B:
      IO(a) = v & 0x0F;                  // FOC0A/B always read as 0
      if (!(((IO(io::TCCR0A) & 3)) & 1)) // force compare only in non-PWM modes
        {
          if (v & 0x80) timer0_match(0);
          if (v & 0x40) timer0_match(1);
        }
      update_oc();
      return;
    case io::OCR0A:
      IO(a) = v;
      if (!(IO(io::TCCR0A) & 1)) ocr0a_ = v;  // PWM modes are double buffered
      return;
    case io::OCR0B:
      IO(a) = v;
      if (!(IO(io::TCCR0A) & 1)) ocr0b_ = v;
      return;

    // ---- Timer/Counter1 (section 12)
    case io::TCCR1:
      IO(a) = v;
      if (!(v & 0x40)) ocr1a_ = IO(io::OCR1A);
      update_oc();
      return;
    case io::GTCCR:
      if (v & 0x02) psc1_ = 0;
      if (v & 0x01) psc0_ = 0;
      if ((v & 0x04) && !(IO(io::TCCR1) & 0x40))   // FOC1A
        {
          switch ((IO(io::TCCR1) >> 4) & 3) { case 1: oc1a_ = !oc1a_; break; case 2: oc1a_ = false; break; case 3: oc1a_ = true; break; }
        }
      if ((v & 0x08) && !(v & 0x40))               // FOC1B
        {
          switch ((v >> 4) & 3) { case 1: oc1b_ = !oc1b_; break; case 2: oc1b_ = false; break; case 3: oc1b_ = true; break; }
        }
      IO(a) = static_cast<uint8_t>((v & 0xF0) | ((v & 0x80) ? (v & 0x03) : 0));
      if (!(v & 0x40)) ocr1b_ = IO(io::OCR1B);
      update_oc();
      return;
    case io::OCR1A:
      IO(a) = v;
      if (!(IO(io::TCCR1) & 0x40)) ocr1a_ = v;
      return;
    case io::OCR1B:
      IO(a) = v;
      if (!(IO(io::GTCCR) & 0x40)) ocr1b_ = v;
      return;
    case io::PLLCSR:                     // PLL locks instantly
      IO(a) = static_cast<uint8_t>((v & 0x86) | ((v & 0x02) ? 0x01 : 0));
      return;

    // ---- clock prescaler (section 6.5.2): CLKPCE then CLKPS within 4 cycles
    case io::CLKPR:
      if (v == 0x80) { clkpce_left_ = 4; IO(a) = static_cast<uint8_t>(old | 0x80); }
      else if (clkpce_left_ > 0 && !(v & 0x80)) { set_clock_prescaler(v); clkpce_left_ = 0; }
      return;

    // ---- watchdog (section 8.4)
    case io::WDTCR:
      {
        uint8_t nv = static_cast<uint8_t>((v & 0x6F) | (old & 0x80 & ~v));  // WDIF: write 1 clears
        if (IO(io::MCUSR) & 0x08) nv |= 0x08;   // WDE can't be cleared while WDRF is set
        IO(a) = nv;
        if ((nv & 0x48) && !(old & 0x48)) wdt_ps_ = 0;
      }
      return;
    case io::MCUSR:
      IO(a) = v & 0x0F;
      return;

    // ---- ADC (section 17)
    case io::ADCSRA:
      {
        uint8_t nv = static_cast<uint8_t>((v & ~0x10) | (old & 0x10 & ~v));  // ADIF: write 1 clears
        if (!(v & 0x80)) { nv &= ~0x40; adc_left_ = 0; adc_first_ = true; }
        else if (old & 0x40) nv |= 0x40;           // ADSC can't be cleared by software
        IO(a) = nv;
        if ((nv & 0xC0) == 0xC0 && !(old & 0x40)) adc_start();
      }
      return;
    case io::ADCL:
    case io::ADCH:
      return;                            // read only
    case io::ADCSRB:
    case io::ADMUX:
      IO(a) = v;
      acomp_update();
      return;

    // ---- analog comparator (section 16)
    case io::ACSR:
      IO(a) = static_cast<uint8_t>((v & 0xCB) | (old & 0x20) | (old & 0x10 & ~v));
      acomp_update();
      return;

    // ---- EEPROM (section 5.5)
    case io::EECR:
      {
        const bool busy = old & 0x02;
        IO(a) = static_cast<uint8_t>((v & 0x3C) | (old & 0x02));
        if (v & 0x04) eempe_left_ = 4;
        const uint16_t addr = (IO(io::EEARL) | (IO(io::EEARH) << 8)) & (EEPROM_BYTES - 1);
        if ((v & 0x02) && !busy && (old & 0x04) && eempe_left_ > 0)
          {
            const int mode = (old >> 4) & 3;
            const uint8_t d = IO(io::EEDR);
            if (mode == 0)      eeprom[addr] = d;                       // erase + write
            else if (mode == 1) eeprom[addr] = 0xFF;                    // erase only
            else                eeprom[addr] &= d;                      // write only
            IO(a) = static_cast<uint8_t>((IO(a) | 0x02) & ~0x04);
            eempe_left_ = 0;
            ee_busy_ps_ = (mode == 0) ? 3400000000ULL : 1800000000ULL;  // 3.4 / 1.8 ms
          }
        if ((v & 0x01) && !busy) IO(io::EEDR) = eeprom[addr];
      }
      return;
    case io::EEARH:
      IO(a) = v & 0x01;
      return;

    case io::SPH:
      IO(a) = v & 0x03;
      return;
    default:
      IO(a) = v;
      return;
    }
}

// ---------------------------------------------------------------- the clock

void ATtiny85::tick(int n)
{
  const uint64_t dt = static_cast<uint64_t>(n) * period_ps_;
  cycles  += static_cast<uint64_t>(n);
  time_ps += dt;

  const int  mode    = (IO(io::MCUCR) >> 3) & 3;
  const bool pdown   = sleeping_ && mode == 2;
  const bool adcnr   = sleeping_ && mode == 1;   // clkI/O stopped
  const uint8_t prr  = IO(io::PRR);

  if (!pdown && !adcnr && !(prr & 0x04)) timer0_clock(n);   // PRTIM0
  if (!pdown && !(prr & 0x08))
    {
      const bool async = (IO(io::PLLCSR) & 0x06) == 0x06;
      if (async || !adcnr) timer1_clock(n, dt);
    }
  if (!pdown && !(prr & 0x01)) adc_clock(n);

  if (ee_busy_ps_)
    {
      if (ee_busy_ps_ <= dt) { ee_busy_ps_ = 0; IO(io::EECR) &= ~0x02; }
      else ee_busy_ps_ -= dt;
    }
  if (eempe_left_ > 0 && (eempe_left_ -= n) <= 0) IO(io::EECR) &= ~0x04;
  if (clkpce_left_ > 0 && (clkpce_left_ -= n) <= 0) IO(io::CLKPR) &= 0x0F;

  wdt_clock(dt);  // may reset the chip

  if (time_ps >= event_ps && on_event) on_event();   // script parts due now
}

// ------------------------------------------------------- Timer/Counter0

void ATtiny85::timer0_clock(int n)
{
  const uint8_t cs = IO(io::TCCR0B) & 7;
  if (cs == 0) return;
  if (cs >= 6)                          // external clock on T0 (PB2)
    {
      while (t0_ext_) { --t0_ext_; timer0_tick(); }
      return;
    }
  static constexpr uint8_t kShift[6] = {0, 0, 3, 6, 8, 10};
  const uint8_t sh = kShift[cs];
  const uint32_t old = psc0_;
  psc0_ = (psc0_ + static_cast<uint32_t>(n)) & 1023;
  uint32_t ticks = ((old & ((1u << sh) - 1)) + static_cast<uint32_t>(n)) >> sh;
  while (ticks--) timer0_tick();
}

// Compare-match action on OC0A (ch 0) / OC0B (ch 1) in non-PWM modes,
// and the toggle option of OC0A in PWM modes with WGM02.
void ATtiny85::timer0_match(int ch)
{
  const uint8_t com = ch == 0 ? (IO(io::TCCR0A) >> 6) : ((IO(io::TCCR0A) >> 4) & 3);
  bool& oc = ch == 0 ? oc0a_ : oc0b_;
  switch (com)
    {
    case 1: oc = !oc; break;
    case 2: oc = false; break;
    case 3: oc = true; break;
    default: break;
    }
}

void ATtiny85::timer0_tick()
{
  const uint8_t wgm = static_cast<uint8_t>((IO(io::TCCR0A) & 3) | ((IO(io::TCCR0B) >> 1) & 4));
  uint8_t t = IO(io::TCNT0);
  const bool pwm = wgm & 1;

  switch (wgm)
    {
    case 2:                                              // CTC, TOP = OCR0A
      if (t == ocr0a_) { if (t == 0xFF) IO(io::TIFR) |= 0x02; t = 0; }
      else if (++t == 0) IO(io::TIFR) |= 0x02;
      break;
    case 3: case 7:                                      // fast PWM
      {
        const uint8_t top = wgm == 7 ? ocr0a_ : 0xFF;
        if (t == top)
          {
            t = 0;
            IO(io::TIFR) |= 0x02;                        // TOV0 at TOP
            ocr0a_ = IO(io::OCR0A);                      // buffers update at BOTTOM
            ocr0b_ = IO(io::OCR0B);
          }
        else ++t;
      }
      break;
    case 1: case 5:                                      // phase correct PWM
      {
        const uint8_t top = wgm == 5 ? ocr0a_ : 0xFF;
        if (t0_up_)
          {
            if (t < top) ++t;
            if (t >= top) { t0_up_ = false; ocr0a_ = IO(io::OCR0A); ocr0b_ = IO(io::OCR0B); }
          }
        else
          {
            if (t > 0) --t;
            if (t == 0) { t0_up_ = true; IO(io::TIFR) |= 0x02; }   // TOV0 at BOTTOM
          }
      }
      break;
    default:                                             // normal (and reserved)
      if (++t == 0) IO(io::TIFR) |= 0x02;
      break;
    }
  IO(io::TCNT0) = t;

  const bool ma = (t == ocr0a_), mb = (t == ocr0b_);
  if (ma) IO(io::TIFR) |= 0x10;
  if (mb) IO(io::TIFR) |= 0x08;

  if (!pwm)
    {
      if (ma) timer0_match(0);
      if (mb) timer0_match(1);
    }
  else
    {
      // Output level from the counter position (datasheet 11.7.3 / 11.7.4):
      // fast PWM is high for TCNT0 = 0..OCR0x, phase correct for TCNT0 < OCR0x.
      const bool fast = (wgm & 2);
      const uint8_t coma = IO(io::TCCR0A) >> 6, comb = (IO(io::TCCR0A) >> 4) & 3;
      if (coma == 1) { if (ma && (wgm & 4)) oc0a_ = !oc0a_; }
      else if (coma)
        {
          const bool base = fast ? (t <= ocr0a_) : (t < ocr0a_);
          oc0a_ = (coma == 2) ? base : !base;
        }
      if (comb >= 2)
        {
          const bool base = fast ? (t <= ocr0b_) : (t < ocr0b_);
          oc0b_ = (comb == 2) ? base : !base;
        }
    }
  update_oc();
}

// ------------------------------------------------------- Timer/Counter1

void ATtiny85::timer1_clock(int n, uint64_t dt_ps)
{
  const uint8_t cs = IO(io::TCCR1) & 0x0F;
  if (cs == 0) return;
  uint32_t src = static_cast<uint32_t>(n);
  if ((IO(io::PLLCSR) & 0x06) == 0x06)  // PCKE + PLLE: asynchronous 64 MHz clock
    {
      pck_acc_ps_ += dt_ps;
      src = static_cast<uint32_t>(pck_acc_ps_ / kPckPs);
      pck_acc_ps_ %= kPckPs;
    }
  const uint32_t sh = cs - 1u;          // CK/1 .. CK/16384
  const uint32_t old = psc1_;
  psc1_ = (psc1_ + src) & 0x3FFF;
  uint32_t ticks = ((old & ((1u << sh) - 1)) + src) >> sh;
  while (ticks--) timer1_tick();
}

void ATtiny85::timer1_tick()
{
  const bool pwma = IO(io::TCCR1) & 0x40;
  const bool pwmb = IO(io::GTCCR) & 0x40;
  const bool ctc  = IO(io::TCCR1) & 0x80;
  const uint8_t top = (pwma || pwmb || ctc) ? IO(io::OCR1C) : 0xFF;
  uint8_t t = IO(io::TCNT1);

  if (t == top || t == 0xFF)
    {
      t = 0;
      IO(io::TIFR) |= 0x04;                       // TOV1
      if (pwma) ocr1a_ = IO(io::OCR1A);           // latch at OCR1C
      if (pwmb) ocr1b_ = IO(io::OCR1B);
    }
  else ++t;
  IO(io::TCNT1) = t;

  const uint8_t com1a = (IO(io::TCCR1) >> 4) & 3;
  const uint8_t com1b = (IO(io::GTCCR) >> 4) & 3;
  auto action = [](bool& oc, uint8_t com) {
    switch (com) { case 1: oc = !oc; break; case 2: oc = false; break; case 3: oc = true; break; default: break; }
  };

  if (t == ocr1a_) { IO(io::TIFR) |= 0x40; if (!pwma) action(oc1a_, com1a); }
  if (t == ocr1b_) { IO(io::TIFR) |= 0x20; if (!pwmb) action(oc1b_, com1b); }

  // PWM: cleared on compare match, set at TCNT1 = 0 (table 12-1 / 12-2).
  if (pwma && com1a)
    {
      const bool base = ocr1a_ >= top ? true : (t < ocr1a_);
      oc1a_ = (com1a == 3) ? !base : base;
    }
  if (pwmb && com1b)
    {
      const bool base = ocr1b_ >= top ? true : (t < ocr1b_);
      oc1b_ = (com1b == 3) ? !base : base;
    }
  update_oc();
}

// Which pins the timers currently override, and with which value.
void ATtiny85::update_oc()
{
  uint8_t mask = 0, val = 0;
  const uint8_t wgm0 = static_cast<uint8_t>((IO(io::TCCR0A) & 3) | ((IO(io::TCCR0B) >> 1) & 4));
  const bool pwm0 = wgm0 & 1;
  const uint8_t coma = IO(io::TCCR0A) >> 6, comb = (IO(io::TCCR0A) >> 4) & 3;
  if (coma && !(pwm0 && coma == 1 && !(wgm0 & 4))) { mask |= 0x01; if (oc0a_) val |= 0x01; }  // OC0A = PB0
  if (comb && !(pwm0 && comb == 1))                { mask |= 0x02; if (oc0b_) val |= 0x02; }  // OC0B = PB1

  const uint8_t com1a = (IO(io::TCCR1) >> 4) & 3, com1b = (IO(io::GTCCR) >> 4) & 3;
  const bool pwm1a = IO(io::TCCR1) & 0x40, pwm1b = IO(io::GTCCR) & 0x40;
  if (com1a)                                                           // OC1A = PB1
    {
      mask |= 0x02; val = static_cast<uint8_t>((val & ~0x02) | (oc1a_ ? 0x02 : 0));
      if (pwm1a && com1a == 1) { mask |= 0x01; val = static_cast<uint8_t>((val & ~0x01) | (oc1a_ ? 0 : 0x01)); } // ~OC1A = PB0
    }
  if (com1b)                                                           // OC1B = PB4
    {
      mask |= 0x10; val = static_cast<uint8_t>((val & ~0x10) | (oc1b_ ? 0x10 : 0));
      if (pwm1b && com1b == 1) { mask |= 0x08; val = static_cast<uint8_t>((val & ~0x08) | (oc1b_ ? 0 : 0x08)); } // ~OC1B = PB3
    }

  if (mask != oc_mask_ || (val & mask) != (oc_val_ & oc_mask_))
    {
      oc_mask_ = mask;
      oc_val_  = val;
      update_pins();
    }
}

// ------------------------------------------------------------------- ADC

void ATtiny85::adc_start()
{
  const int ps = IO(io::ADCSRA) & 7;
  const int div = ps == 0 ? 2 : (1 << ps);
  adc_left_ = static_cast<int64_t>(adc_first_ ? 25 : 13) * div;
  adc_first_ = false;
}

void ATtiny85::adc_clock(int n)
{
  if (!(IO(io::ADCSRA) & 0x40) || adc_left_ <= 0) return;
  adc_left_ -= n;
  if (adc_left_ <= 0) adc_complete();
}

void ATtiny85::adc_complete()
{
  const uint8_t admux = IO(io::ADMUX);
  const int mux  = admux & 0x0F;
  const int refs = ((admux >> 6) & 3) | (((admux >> 4) & 1) << 2);
  double vref;
  if ((refs & 3) == 0)      vref = vcc_;
  else if ((refs & 3) == 1) vref = pin_voltage(0);   // external AREF on PB0
  else                      vref = (refs & 4) ? 2.56 : 1.1;
  if (vref <= 0.0) vref = 1e-6;

  int res = 0;
  if (mux < 4)
    res = static_cast<int>(pin_voltage(kAdcPin[mux]) / vref * 1024.0);
  else if (mux < 12)                                   // differential pairs
    {
      static constexpr int kPos[4] = {4, 4, 5, 5}, kNeg[4] = {4, 3, 5, 2};  // pins
      const int pair = (mux - 4) / 2;
      const double gain = (mux & 1) ? 20.0 : 1.0;
      const double v = (pin_voltage(kPos[pair]) - pin_voltage(kNeg[pair])) * gain;
      if (IO(io::ADCSRB) & 0x80) res = std::clamp(static_cast<int>(v / vref * 512.0), -512, 511) & 0x3FF;
      else res = static_cast<int>(v / vref * 1024.0);
    }
  else if (mux == 12) res = static_cast<int>(1.1 / vref * 1024.0);   // bandgap
  else if (mux == 15) res = 300;                                     // ~25 C (table 17-2)
  res = std::clamp(res, 0, 1023);

  if (admux & 0x20) { IO(io::ADCH) = static_cast<uint8_t>(res >> 2); IO(io::ADCL) = static_cast<uint8_t>((res & 3) << 6); }
  else              { IO(io::ADCL) = static_cast<uint8_t>(res & 0xFF); IO(io::ADCH) = static_cast<uint8_t>(res >> 8); }
  IO(io::ADCSRA) |= 0x10;                              // ADIF

  const bool free_running = (IO(io::ADCSRA) & 0x20) && (IO(io::ADCSRB) & 7) == 0;
  if (free_running) adc_start();
  else IO(io::ADCSRA) &= ~0x40;
}

// ---------------------------------------------------- analog comparator

void ATtiny85::acomp_update()
{
  uint8_t acsr = IO(io::ACSR);
  if (acsr & 0x80) return;                             // ACD: disabled
  const double vp = (acsr & 0x40) ? 1.1 : pin_voltage(0);
  double vn;
  if ((IO(io::ADCSRB) & 0x40) && !(IO(io::ADCSRA) & 0x80)) vn = pin_voltage(kAdcPin[IO(io::ADMUX) & 3]);
  else vn = pin_voltage(1);
  const bool o = vp > vn;
  if (o != aco_)
    {
      const int mode = acsr & 3;
      if (mode == 0 || (mode == 2 && !o) || (mode == 3 && o)) acsr |= 0x10;  // ACI
    }
  aco_ = o;
  IO(io::ACSR) = static_cast<uint8_t>((acsr & ~0x20) | (o ? 0x20 : 0));
}

// -------------------------------------------------------------- watchdog

void ATtiny85::wdt_clock(uint64_t dt_ps)
{
  const uint8_t w = IO(io::WDTCR);
  if (!(w & 0x48)) { wdt_ps_ = 0; return; }           // neither WDE nor WDIE
  wdt_ps_ += dt_ps;
  int wdp = (w & 7) | ((w >> 2) & 8);
  if (wdp > 9) wdp = 9;
  const uint64_t timeout = kPs16ms << wdp;
  if (wdt_ps_ < timeout) return;
  wdt_ps_ = 0;
  if (w & 0x40) IO(io::WDTCR) |= 0x80;                 // interrupt mode: WDIF
  else reset(0x08);                                    // system reset mode
}

// ------------------------------------------------------------------ pins

// Value (0/1) a floating input gets from the net it is wired to: a chip
// output in the same group, else a device output; -1 if nothing drives it.
int ATtiny85::linked_value(int pin, uint8_t ddr, uint8_t outbits) const
{
  if (!links_[pin] || drive_[pin] != Drive::Float) return -1;
  for (int j = 0; j < NPINS; j++)
    if (j != pin && links_[j] == links_[pin] && ((ddr >> j) & 1)) return (outbits >> j) & 1;
  return group_drive_[links_[pin]];
}

void ATtiny85::set_group_drives(const std::array<int8_t, 256>& drives)
{
  group_drive_ = drives;
  update_pins();
}

void ATtiny85::set_links(const std::array<uint8_t, NPINS>& groups)
{
  links_ = groups;
  update_pins();
}

double ATtiny85::pin_voltage(int pin) const
{
  if (is_output(pin)) return level(pin) ? vcc_ : 0.0;
  if (const int v = linked_value(pin, IO(io::DDRB), levels_); v >= 0) return v ? vcc_ : 0.0;
  switch (drive_[pin])
    {
    case Drive::High:   return vcc_;
    case Drive::Low:    return 0.0;
    case Drive::Analog: return volts_[pin];
    default:
      return (((IO(io::PORTB) >> pin) & 1) && !(IO(io::MCUCR) & 0x40)) ? vcc_ : 0.0;
    }
}

void ATtiny85::set_drive(int pin, Drive d, double volts)
{
  if (pin < 0 || pin >= NPINS) return;
  drive_[pin] = d;
  volts_[pin] = d == Drive::Analog ? std::clamp(volts, 0.0, vcc_) : (d == Drive::High ? vcc_ : 0.0);
  update_pins();
}

void ATtiny85::set_vcc(double v)
{
  vcc_ = std::clamp(v, 1.8, 5.5);
  update_pins();
}

void ATtiny85::account_duty()
{
  const uint64_t dt = time_ps - acc_ps_;
  if (!dt) return;
  for (int i = 0; i < NPINS; i++)
    {
      if ((drv_hi_ >> i) & 1) hi_ps_[i] += dt;
      else if ((drv_lo_ >> i) & 1) lo_ps_[i] += dt;
    }
  acc_ps_ = time_ps;
}

void ATtiny85::window_begin()
{
  account_duty();
  window_start_ = acc_ps_ = time_ps;
  hi_ps_.fill(0);
  lo_ps_.fill(0);
  edges_.fill(0);
}

double ATtiny85::duty_high(int pin) const
{
  const uint64_t span = time_ps - window_start_;
  const bool now = (drv_hi_ >> pin) & 1;
  if (span == 0) return now ? 1.0 : 0.0;
  const uint64_t h = hi_ps_[pin] + (now ? time_ps - acc_ps_ : 0);
  return static_cast<double>(h) / static_cast<double>(span);
}

double ATtiny85::duty_low(int pin) const
{
  const uint64_t span = time_ps - window_start_;
  const bool now = (drv_lo_ >> pin) & 1;
  if (span == 0) return now ? 1.0 : 0.0;
  const uint64_t l = lo_ps_[pin] + (now ? time_ps - acc_ps_ : 0);
  return static_cast<double>(l) / static_cast<double>(span);
}

// Recomputes pin levels after anything that can change them, and raises
// pin-change / INT0 flags and the T0 external clock on input edges.
void ATtiny85::update_pins()
{
  if (in_update_) return;
  in_update_ = true;
  account_duty();

  const uint8_t ddr  = IO(io::DDRB) & 0x3F;
  const uint8_t port = IO(io::PORTB) & 0x3F;
  const uint8_t out  = static_cast<uint8_t>((port & ~oc_mask_) | (oc_val_ & oc_mask_));
  const bool    pud  = IO(io::MCUCR) & 0x40;

  uint8_t lv = 0;
  for (int i = 0; i < NPINS; i++)
    {
      bool b;
      if ((ddr >> i) & 1) b = (out >> i) & 1;
      else if (const int v = linked_value(i, ddr, out); v >= 0) b = v;   // wired to an output or a device
      else
        switch (drive_[i])
          {
          case Drive::High: b = true; break;
          case Drive::Low:  b = false; break;
          case Drive::Analog:                          // Schmitt trigger
            b = volts_[i] > 0.6 * vcc_ ? true : volts_[i] < 0.3 * vcc_ ? false : ((levels_ >> i) & 1);
            break;
          default: b = ((port >> i) & 1) && !pud; break;  // pull-up or floating (reads 0)
          }
      if (b) lv |= static_cast<uint8_t>(1 << i);
    }

  drv_hi_ = ddr & out;
  drv_lo_ = ddr & static_cast<uint8_t>(~out) & 0x3F;

  const uint8_t changed = lv ^ levels_;
  levels_ = lv;

  const uint8_t din = lv & static_cast<uint8_t>(~IO(io::DIDR0)) & 0x3F;
  const uint8_t dch = din ^ din_;
  din_ = din;
  IO(io::PINB) = din;

  if (dch)
    {
      if (dch & IO(io::PCMSK)) IO(io::GIFR) |= 0x20;           // PCIF
      if (dch & 0x04)
        {
          const bool rising = din & 0x04;
          const int isc = IO(io::MCUCR) & 3;
          if (isc == 1 || (isc == 2 && !rising) || (isc == 3 && rising)) IO(io::GIFR) |= 0x40;  // INTF0
          const int cs = IO(io::TCCR0B) & 7;
          if ((cs == 6 && !rising) || (cs == 7 && rising)) ++t0_ext_;
        }
    }

  if (changed)
    for (int i = 0; i < NPINS; i++)
      if ((changed >> i) & 1)
        {
          ++edges_[i];
          if (on_pin_change) on_pin_change(i, (lv >> i) & 1, time_ps);
        }

  acomp_update();
  in_update_ = false;
}

std::string ATtiny85::pin_function(int pin) const
{
  std::string f;
  auto add = [&](const char* s) { if (!f.empty()) f += '/'; f += s; };
  if ((oc_mask_ >> pin) & 1)
    {
      const uint8_t com1a = (IO(io::TCCR1) >> 4) & 3, com1b = (IO(io::GTCCR) >> 4) & 3;
      switch (pin)
        {
        case 0: add(com1a == 1 && (IO(io::TCCR1) & 0x40) ? "~OC1A" : "OC0A"); break;
        case 1: add(com1a ? "OC1A" : "OC0B"); break;
        case 3: add("~OC1B"); break;
        case 4: (void)com1b; add("OC1B"); break;
        default: break;
        }
    }
  if (IO(io::ADCSRA) & 0x80)
    {
      const int mux = IO(io::ADMUX) & 0x0F;
      static const char* kAdc[4] = {"ADC0", "ADC1", "ADC2", "ADC3"};
      if (mux < 4 && kAdcPin[mux] == pin) add(kAdc[mux]);
    }
  if (pin == 2 && (IO(io::GIMSK) & 0x40)) add("INT0");
  if (pin == 2 && (IO(io::TCCR0B) & 7) >= 6) add("T0");
  if ((IO(io::GIMSK) & 0x20) && ((IO(io::PCMSK) >> pin) & 1))
    {
      static const char* kPc[6] = {"PCINT0", "PCINT1", "PCINT2", "PCINT3", "PCINT4", "PCINT5"};
      add(kPc[pin]);
    }
  if (pin == 0 && ((IO(io::ADMUX) >> 6) & 3) == 1 && (IO(io::ADCSRA) & 0x80)) add("AREF");
  return f;
}

// ------------------------------------------------------------ debugger API

uint8_t ATtiny85::peek(uint16_t addr) const
{
  return addr < DATA_END ? data[addr] : 0;
}

void ATtiny85::poke(uint16_t addr, uint8_t v)
{
  write_data(addr, v);
}

uint16_t ATtiny85::flash_word(uint16_t word_addr) const
{
  return fetch(word_addr);
}

}  // namespace t85
