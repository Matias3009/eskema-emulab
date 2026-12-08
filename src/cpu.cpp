// AVR25 CPU core of the ATtiny85: fetch, decode, execute, interrupts.
// Opcode encodings and cycle counts follow the AVR Instruction Set Manual
// and the instruction set summary of the ATtiny25/45/85 datasheet.
// The ATtiny85 has no MUL/JMP/CALL hardware multiplier; MUL* are illegal,
// JMP/CALL are accepted (avr-gcc never emits them for this part).

#include "attiny85.hpp"

#include <algorithm>
#include <cstdio>

namespace t85 {

// ---------------------------------------------------------------- helpers

bool ATtiny85::is_two_word(uint16_t op)
{
  return (op & 0xFC0F) == 0x9000   // LDS / STS
      || (op & 0xFE0C) == 0x940C;  // JMP / CALL
}

uint8_t ATtiny85::read_data(uint16_t a)
{
  if (a < IO_BASE)  return data[a];
  if (a < SRAM_BASE) return io_read(static_cast<uint8_t>(a - IO_BASE));
  if (a < DATA_END) return data[a];
  return 0;  // unmapped
}

void ATtiny85::write_data(uint16_t a, uint8_t v)
{
  if (a < IO_BASE)        data[a] = v;
  else if (a < SRAM_BASE) io_write(static_cast<uint8_t>(a - IO_BASE), v);
  else if (a < DATA_END)  data[a] = v;
}

uint16_t ATtiny85::sp() const
{
  return static_cast<uint16_t>(IO(io::SPL) | ((IO(io::SPH) & 0x03) << 8));
}

void ATtiny85::set_sp(uint16_t v)
{
  IO(io::SPL) = static_cast<uint8_t>(v);
  IO(io::SPH) = static_cast<uint8_t>((v >> 8) & 0x03);
}

void ATtiny85::push(uint8_t v)
{
  uint16_t s = sp();
  write_data(s, v);
  set_sp(static_cast<uint16_t>(s - 1));
}

uint8_t ATtiny85::pop()
{
  uint16_t s = static_cast<uint16_t>(sp() + 1);
  set_sp(s);
  return read_data(s & 0x3FF);
}

// Rd + Rr + c, sets H S V N Z C.
uint8_t ATtiny85::alu_add(uint8_t a, uint8_t b, uint8_t c)
{
  const unsigned r16 = a + b + c;
  const uint8_t  r   = static_cast<uint8_t>(r16);
  uint8_t s = SR() & 0xC0;
  if (r16 & 0x100) s |= 1 << SREG_C;
  if (r == 0) s |= 1 << SREG_Z;
  if (r & 0x80) s |= 1 << SREG_N;
  if ((a ^ r) & (b ^ r) & 0x80) s |= 1 << SREG_V;
  if (((s >> SREG_N) ^ (s >> SREG_V)) & 1) s |= 1 << SREG_S;
  if (((a & 0xF) + (b & 0xF) + c) & 0x10) s |= 1 << SREG_H;
  SR() = s;
  return r;
}

// Rd - Rr - c, sets H S V N Z C. keep_z: Z is only cleared (SBC/CPC/SBCI).
uint8_t ATtiny85::alu_sub(uint8_t a, uint8_t b, uint8_t c, bool keep_z)
{
  const uint8_t r = static_cast<uint8_t>(a - b - c);
  const uint8_t old = SR();
  uint8_t s = old & 0xC0;
  if (static_cast<int>(a) - b - c < 0) s |= 1 << SREG_C;
  bool z = (r == 0);
  if (keep_z) z = z && (old & (1 << SREG_Z));
  if (z) s |= 1 << SREG_Z;
  if (r & 0x80) s |= 1 << SREG_N;
  if ((a ^ b) & (a ^ r) & 0x80) s |= 1 << SREG_V;
  if (((s >> SREG_N) ^ (s >> SREG_V)) & 1) s |= 1 << SREG_S;
  if (static_cast<int>(a & 0xF) - (b & 0xF) - c < 0) s |= 1 << SREG_H;
  SR() = s;
  return r;
}

// AND/OR/EOR/...: V=0, N, Z, S.
void ATtiny85::alu_logic(uint8_t r)
{
  uint8_t s = SR() & 0xE1;  // keep I T H C
  if (r == 0) s |= 1 << SREG_Z;
  if (r & 0x80) s |= (1 << SREG_N) | (1 << SREG_S);
  SR() = s;
}

// LSR/ASR/ROR: C = shifted-out bit, N, Z, V = N^C, S = N^V.
void ATtiny85::alu_shift(uint8_t r, bool carry)
{
  uint8_t s = SR() & 0xE0;  // keep I T H
  const bool n = r & 0x80;
  if (carry) s |= 1 << SREG_C;
  if (r == 0) s |= 1 << SREG_Z;
  if (n) s |= 1 << SREG_N;
  const bool v = n != carry;
  if (v) s |= 1 << SREG_V;
  if (n != v) s |= 1 << SREG_S;
  SR() = s;
}

int ATtiny85::illegal(uint16_t op)
{
  char buf[96];
  std::snprintf(buf, sizeof buf, "illegal instruction 0x%04X at 0x%04X (word 0x%03X)",
                op, pc * 2, pc);
  error_  = buf;
  halted_ = true;
  return 0;
}

// --------------------------------------------------------------- interrupts

// Highest-priority pending interrupt (vector number 1..14) or 0.
int ATtiny85::pending_vector() const
{
  const uint8_t gimsk = IO(io::GIMSK), gifr = IO(io::GIFR);
  const uint8_t timsk = IO(io::TIMSK), tifr = IO(io::TIFR);
  if (gimsk & 0x40)
    {
      const bool low_level = (IO(io::MCUCR) & 0x03) == 0 && !((din_ >> 2) & 1);
      if ((gifr & 0x40) || low_level) return 1;               // INT0
    }
  if ((gimsk & 0x20) && (gifr & 0x20)) return 2;              // PCINT0
  if (timsk & tifr & 0x40) return 3;                          // TIMER1_COMPA
  if (timsk & tifr & 0x04) return 4;                          // TIMER1_OVF
  if (timsk & tifr & 0x02) return 5;                          // TIMER0_OVF
  if ((IO(io::EECR) & 0x08) && !(IO(io::EECR) & 0x02)) return 6;  // EE_RDY
  if ((IO(io::ACSR) & 0x18) == 0x18) return 7;                // ANA_COMP
  if ((IO(io::ADCSRA) & 0x18) == 0x18) return 8;              // ADC
  if (timsk & tifr & 0x20) return 9;                          // TIMER1_COMPB
  if (timsk & tifr & 0x10) return 10;                         // TIMER0_COMPA
  if (timsk & tifr & 0x08) return 11;                         // TIMER0_COMPB
  if ((IO(io::WDTCR) & 0xC0) == 0xC0) return 12;              // WDT
  return 0;                                                   // (USI not modelled)
}

int ATtiny85::enter_interrupt(int vec)
{
  // Hardware clears the flag of the interrupt being served.
  switch (vec)
    {
    case 1:  IO(io::GIFR) &= ~0x40; break;
    case 2:  IO(io::GIFR) &= ~0x20; break;
    case 3:  IO(io::TIFR) &= ~0x40; break;
    case 4:  IO(io::TIFR) &= ~0x04; break;
    case 5:  IO(io::TIFR) &= ~0x02; break;
    case 7:  IO(io::ACSR) &= ~0x10; break;
    case 8:  IO(io::ADCSRA) &= ~0x10; break;
    case 9:  IO(io::TIFR) &= ~0x20; break;
    case 10: IO(io::TIFR) &= ~0x10; break;
    case 11: IO(io::TIFR) &= ~0x08; break;
    case 12:
      IO(io::WDTCR) &= ~0x80;
      if (IO(io::WDTCR) & 0x08) IO(io::WDTCR) &= ~0x40;  // WDE set: next timeout resets
      break;
    default: break;
    }
  int cyc = 4;
  if (sleeping_) { sleeping_ = false; cyc += 4; }    // wake-up time
  push(static_cast<uint8_t>(pc));
  push(static_cast<uint8_t>(pc >> 8));
  SR() &= ~(1 << SREG_I);
  pc = static_cast<uint16_t>(vec);
  return cyc;
}

// --------------------------------------------------------------------- step

int ATtiny85::step()
{
  if (halted_) return 0;

  if (!sei_delay_ && (SR() & (1 << SREG_I)))
    {
      if (int v = pending_vector())
        {
          const int c = enter_interrupt(v);
          tick(c);
          return c;
        }
    }
  sei_delay_ = false;

  if (sleeping_)
    {
      // Advance in small slices; in power-down only the watchdog and pin
      // events can wake the CPU, so bigger slices are fine there.
      const int mode = (IO(io::MCUCR) >> 3) & 3;
      const int slice = (mode == 2) ? 64 : 4;
      tick(slice);
      return slice;
    }

  if (any_breakpoint_ && breakpoints_[pc] && !break_hit_)
    {
      break_hit_ = true;
      return 0;
    }

  const int c = execute();
  if (c > 0)
    {
      ++instructions;
      tick(c);
    }
  return c;
}

void ATtiny85::run_cycles(uint64_t n)
{
  break_hit_ = false;
  const uint64_t end = cycles + n;
  // A breakpoint at the current PC is stepped over.
  if (any_breakpoint_ && breakpoints_[pc] && !halted_ && !sleeping_)
    {
      if (const int c = execute(); c > 0) { ++instructions; tick(c); }
    }
  while (cycles < end && !halted_ && !break_hit_)
    if (step() == 0 && !halted_ && !break_hit_) break;
}

void ATtiny85::run_ps(uint64_t ps)
{
  break_hit_ = false;
  const uint64_t end = time_ps + ps;
  if (any_breakpoint_ && breakpoints_[pc] && !halted_ && !sleeping_)
    {
      if (const int c = execute(); c > 0) { ++instructions; tick(c); }
    }
  while (time_ps < end && !halted_ && !break_hit_)
    if (step() == 0 && !halted_ && !break_hit_) break;
  if (halted_) idle_until(end);
}

// The CPU is halted but time goes on for the devices around it.
void ATtiny85::idle_until(uint64_t end_ps)
{
  while (time_ps < end_ps)
    {
      time_ps = std::min(end_ps, event_ps);
      if (time_ps >= event_ps && on_event) on_event();
      else break;
    }
  time_ps = std::max(time_ps, end_ps);
}

void ATtiny85::set_breakpoint(uint16_t word_addr, bool on)
{
  breakpoints_[word_addr & PC_MASK] = on;
  any_breakpoint_ = false;
  for (bool b : breakpoints_) any_breakpoint_ |= b;
}

void ATtiny85::clear_breakpoints()
{
  breakpoints_.assign(FLASH_WORDS, false);
  any_breakpoint_ = false;
}

// ------------------------------------------------------------------ execute

int ATtiny85::execute()
{
  const uint16_t op  = fetch(pc);
  uint16_t       npc = (pc + 1) & PC_MASK;
  int            cyc = 1;

  // Common operand fields.
  const int d5  = (op >> 4) & 0x1F;                       // Rd (0..31)
  const int r5  = (op & 0x0F) | ((op >> 5) & 0x10);       // Rr (0..31)
  const int d16 = 16 + ((op >> 4) & 0x0F);                // Rd (16..31)
  const uint8_t K8 = static_cast<uint8_t>((op & 0x0F) | ((op >> 4) & 0xF0));
  uint8_t* R = data.data();

  auto skip_next = [&]() {
    const uint16_t next = fetch(npc);
    const int w = is_two_word(next) ? 2 : 1;
    npc = (npc + w) & PC_MASK;
    cyc += w;
  };
  auto X = [&]() -> uint16_t { return R[26] | (R[27] << 8); };
  auto Y = [&]() -> uint16_t { return R[28] | (R[29] << 8); };
  auto Z = [&]() -> uint16_t { return R[30] | (R[31] << 8); };
  auto setp = [&](int lo, uint16_t v) { R[lo] = static_cast<uint8_t>(v); R[lo + 1] = static_cast<uint8_t>(v >> 8); };

  switch (op >> 12)
    {
    // ---------------------------------------------------------------- 0000
    case 0x0:
      if (op == 0x0000) break;                                   // NOP
      switch ((op >> 10) & 3)
        {
        case 0:
          if ((op & 0xFF00) == 0x0100)                           // MOVW
            {
              const int d = ((op >> 4) & 0xF) * 2, r = (op & 0xF) * 2;
              R[d] = R[r]; R[d + 1] = R[r + 1];
            }
          else return illegal(op);                               // MULS/MULSU/FMUL*
          break;
        case 1: alu_sub(R[d5], R[r5], SR() & 1, true); break;           // CPC
        case 2: R[d5] = alu_sub(R[d5], R[r5], SR() & 1, true); break;   // SBC
        case 3: R[d5] = alu_add(R[d5], R[r5], 0); break;                // ADD / LSL
        }
      break;

    // ---------------------------------------------------------------- 0001
    case 0x1:
      switch ((op >> 10) & 3)
        {
        case 0: if (R[d5] == R[r5]) skip_next(); break;                  // CPSE
        case 1: alu_sub(R[d5], R[r5], 0, false); break;                  // CP
        case 2: R[d5] = alu_sub(R[d5], R[r5], 0, false); break;          // SUB
        case 3: R[d5] = alu_add(R[d5], R[r5], SR() & 1); break;          // ADC / ROL
        }
      break;

    // ---------------------------------------------------------------- 0010
    case 0x2:
      switch ((op >> 10) & 3)
        {
        case 0: R[d5] &= R[r5]; alu_logic(R[d5]); break;                 // AND / TST
        case 1: R[d5] ^= R[r5]; alu_logic(R[d5]); break;                 // EOR / CLR
        case 2: R[d5] |= R[r5]; alu_logic(R[d5]); break;                 // OR
        case 3: R[d5] = R[r5]; break;                                    // MOV
        }
      break;

    case 0x3: alu_sub(R[d16], K8, 0, false); break;                      // CPI
    case 0x4: R[d16] = alu_sub(R[d16], K8, SR() & 1, true); break;       // SBCI
    case 0x5: R[d16] = alu_sub(R[d16], K8, 0, false); break;             // SUBI
    case 0x6: R[d16] |= K8; alu_logic(R[d16]); break;                    // ORI / SBR
    case 0x7: R[d16] &= K8; alu_logic(R[d16]); break;                    // ANDI / CBR

    // --------------------------------------------------- LDD / STD (Y+q, Z+q)
    case 0x8:
    case 0xA:
      {
        const int q = (op & 7) | ((op >> 7) & 0x18) | ((op >> 8) & 0x20);
        const uint16_t base = (op & 0x08) ? Y() : Z();
        const uint16_t a = static_cast<uint16_t>(base + q);
        if (op & 0x0200) write_data(a, R[d5]);
        else R[d5] = read_data(a);
        cyc = 2;
      }
      break;

    // ---------------------------------------------------------------- 1001
    case 0x9:
      switch ((op >> 8) & 0xF)
        {
        case 0x0: case 0x1:                                       // loads
          cyc = 2;
          switch (op & 0xF)
            {
            case 0x0: R[d5] = read_data(fetch(npc)); npc = (npc + 1) & PC_MASK; break;  // LDS
            case 0x1: { uint16_t z = Z(); R[d5] = read_data(z); setp(30, z + 1); } break;  // LD Z+
            case 0x2: { uint16_t z = Z() - 1; setp(30, z); R[d5] = read_data(z); } break; // LD -Z
            case 0x4: R[d5] = flash[Z() & (FLASH_BYTES - 1)]; cyc = 3; break;            // LPM Rd,Z
            case 0x5: { uint16_t z = Z(); R[d5] = flash[z & (FLASH_BYTES - 1)]; setp(30, z + 1); cyc = 3; } break;
            case 0x9: { uint16_t y = Y(); R[d5] = read_data(y); setp(28, y + 1); } break;  // LD Y+
            case 0xA: { uint16_t y = Y() - 1; setp(28, y); R[d5] = read_data(y); } break; // LD -Y
            case 0xC: R[d5] = read_data(X()); break;                                     // LD X
            case 0xD: { uint16_t x = X(); R[d5] = read_data(x); setp(26, x + 1); } break;  // LD X+
            case 0xE: { uint16_t x = X() - 1; setp(26, x); R[d5] = read_data(x); } break; // LD -X
            case 0xF: R[d5] = pop(); break;                                              // POP
            default:  return illegal(op);
            }
          break;

        case 0x2: case 0x3:                                       // stores
          cyc = 2;
          switch (op & 0xF)
            {
            case 0x0: write_data(fetch(npc), R[d5]); npc = (npc + 1) & PC_MASK; break;   // STS
            case 0x1: { uint16_t z = Z(); write_data(z, R[d5]); setp(30, z + 1); } break;
            case 0x2: { uint16_t z = Z() - 1; setp(30, z); write_data(z, R[d5]); } break;
            case 0x9: { uint16_t y = Y(); write_data(y, R[d5]); setp(28, y + 1); } break;
            case 0xA: { uint16_t y = Y() - 1; setp(28, y); write_data(y, R[d5]); } break;
            case 0xC: write_data(X(), R[d5]); break;
            case 0xD: { uint16_t x = X(); write_data(x, R[d5]); setp(26, x + 1); } break;
            case 0xE: { uint16_t x = X() - 1; setp(26, x); write_data(x, R[d5]); } break;
            case 0xF: push(R[d5]); break;                                                // PUSH
            default:  return illegal(op);
            }
          break;

        case 0x4: case 0x5:                                       // one-operand & misc
          switch (op & 0xF)
            {
            case 0x0: R[d5] = static_cast<uint8_t>(~R[d5]); alu_logic(R[d5]); SR() |= 1 << SREG_C; break; // COM
            case 0x1:                                                                                   // NEG
              {
                const uint8_t a = R[d5];
                R[d5] = alu_sub(0, a, 0, false);
              }
              break;
            case 0x2: R[d5] = static_cast<uint8_t>((R[d5] << 4) | (R[d5] >> 4)); break;    // SWAP
            case 0x3:                                                                     // INC
              {
                const uint8_t r = ++R[d5];
                uint8_t s = SR() & 0xE1;
                if (r == 0) s |= 1 << SREG_Z;
                if (r & 0x80) s |= 1 << SREG_N;
                if (r == 0x80) s |= 1 << SREG_V;
                if (((s >> SREG_N) ^ (s >> SREG_V)) & 1) s |= 1 << SREG_S;
                SR() = s;
              }
              break;
            case 0x5: { const uint8_t a = R[d5]; R[d5] = static_cast<uint8_t>((a >> 1) | (a & 0x80)); alu_shift(R[d5], a & 1); } break; // ASR
            case 0x6: { const uint8_t a = R[d5]; R[d5] = a >> 1; alu_shift(R[d5], a & 1); } break;                                    // LSR
            case 0x7: { const uint8_t a = R[d5]; R[d5] = static_cast<uint8_t>((a >> 1) | ((SR() & 1) << 7)); alu_shift(R[d5], a & 1); } break; // ROR
            case 0xA:                                                                     // DEC
              {
                const uint8_t r = --R[d5];
                uint8_t s = SR() & 0xE1;
                if (r == 0) s |= 1 << SREG_Z;
                if (r & 0x80) s |= 1 << SREG_N;
                if (r == 0x7F) s |= 1 << SREG_V;
                if (((s >> SREG_N) ^ (s >> SREG_V)) & 1) s |= 1 << SREG_S;
                SR() = s;
              }
              break;
            case 0xC: case 0xD:                                                           // JMP
              npc = fetch(npc) & PC_MASK;  // upper address bits are always 0 here
              cyc = 3;
              break;
            case 0xE: case 0xF:                                                           // CALL
              {
                const uint16_t target = fetch(npc) & PC_MASK;
                const uint16_t ret = (npc + 1) & PC_MASK;
                push(static_cast<uint8_t>(ret));
                push(static_cast<uint8_t>(ret >> 8));
                npc = target;
                cyc = 4;
              }
              break;
            case 0x8:
              if (!(op & 0x0100))                                                         // BSET / BCLR
                {
                  const int b = (op >> 4) & 7;
                  if (op & 0x80) SR() &= static_cast<uint8_t>(~(1 << b));
                  else
                    {
                      if (b == SREG_I && !(SR() & (1 << SREG_I))) sei_delay_ = true;
                      SR() |= static_cast<uint8_t>(1 << b);
                    }
                  break;
                }
              switch ((op >> 4) & 0xF)
                {
                case 0x0:                                                                 // RET
                case 0x1:                                                                 // RETI
                  {
                    const uint8_t hi = pop(), lo = pop();
                    npc = static_cast<uint16_t>(((hi << 8) | lo) & PC_MASK);
                    cyc = 4;
                    if (op & 0x10) { SR() |= 1 << SREG_I; sei_delay_ = true; }
                  }
                  break;
                case 0x8:                                                                 // SLEEP
                  if (IO(io::MCUCR) & 0x20)
                    {
                      sleeping_ = true;
                      // ADC noise reduction mode starts a conversion.
                      if (((IO(io::MCUCR) >> 3) & 3) == 1 && (IO(io::ADCSRA) & 0x80)
                          && !(IO(io::ADCSRA) & 0x40))
                        { IO(io::ADCSRA) |= 0x40; adc_start(); }
                    }
                  break;
                case 0x9: break_hit_ = true; break;                                      // BREAK
                case 0xA: wdt_ps_ = 0; break;                                             // WDR
                case 0xC: R[0] = flash[Z() & (FLASH_BYTES - 1)]; cyc = 3; break;          // LPM
                case 0xE: IO(io::SPMCSR) = 0; cyc = 4; break;                             // SPM (no-op)
                default:  return illegal(op);
                }
              break;
            case 0x9:
              if (op == 0x9409) { npc = Z() & PC_MASK; cyc = 2; }                         // IJMP
              else if (op == 0x9509)                                                      // ICALL
                {
                  push(static_cast<uint8_t>(npc));
                  push(static_cast<uint8_t>(npc >> 8));
                  npc = Z() & PC_MASK;
                  cyc = 3;
                }
              else return illegal(op);
              break;
            default: return illegal(op);
            }
          break;

        case 0x6: case 0x7:                                       // ADIW / SBIW
          {
            const int d = 24 + ((op >> 4) & 3) * 2;
            const uint8_t K = static_cast<uint8_t>((op & 0xF) | ((op >> 2) & 0x30));
            const uint16_t a = R[d] | (R[d + 1] << 8);
            const bool sub = op & 0x0100;
            const uint16_t r = sub ? static_cast<uint16_t>(a - K) : static_cast<uint16_t>(a + K);
            const bool ah7 = a & 0x8000, r15 = r & 0x8000;
            uint8_t s = SR() & 0xE0;
            if (sub)
              {
                if (r15 && !ah7) s |= 1 << SREG_C;
                if (ah7 && !r15) s |= 1 << SREG_V;
              }
            else
              {
                if (!r15 && ah7) s |= 1 << SREG_C;
                if (!ah7 && r15) s |= 1 << SREG_V;
              }
            if (r == 0) s |= 1 << SREG_Z;
            if (r15) s |= 1 << SREG_N;
            if (((s >> SREG_N) ^ (s >> SREG_V)) & 1) s |= 1 << SREG_S;
            SR() = s;
            setp(d, r);
            cyc = 2;
          }
          break;

        case 0x8: case 0x9: case 0xA: case 0xB:                   // CBI SBIC SBI SBIS
          {
            const uint8_t A = (op >> 3) & 0x1F;
            const uint8_t mask = static_cast<uint8_t>(1 << (op & 7));
            switch ((op >> 8) & 3)
              {
              case 0:                                                     // CBI
                if (A != io::PINB) io_write(A, io_read(A) & ~mask);       // 0 to PINB: no effect
                cyc = 2;
                break;
              case 1: if (!(io_read(A) & mask)) skip_next(); break;       // SBIC
              case 2:                                                     // SBI
                if (A == io::PINB) io_write(A, mask);  // only toggles that bit
                else io_write(A, io_read(A) | mask);
                cyc = 2;
                break;
              case 3: if (io_read(A) & mask) skip_next(); break;          // SBIS
              }
          }
          break;

        default: return illegal(op);                               // MUL
        }
      break;

    // ---------------------------------------------------------- IN / OUT
    case 0xB:
      {
        const uint8_t A = static_cast<uint8_t>((op & 0xF) | ((op >> 5) & 0x30));
        if (op & 0x0800) io_write(A, R[d5]);
        else R[d5] = io_read(A);
      }
      break;

    // ---------------------------------------------------------- RJMP / RCALL
    case 0xC:
    case 0xD:
      {
        int k = op & 0x0FFF;
        if (k & 0x0800) k -= 0x1000;
        if (op & 0x1000)
          {
            push(static_cast<uint8_t>(npc));
            push(static_cast<uint8_t>(npc >> 8));
            cyc = 3;
          }
        else cyc = 2;
        npc = static_cast<uint16_t>((pc + 1 + k) & PC_MASK);
      }
      break;

    case 0xE: R[d16] = K8; break;                                          // LDI / SER

    // ---------------------------------------------------------------- 1111
    case 0xF:
      if (!(op & 0x0800))                                                  // BRBS / BRBC
        {
          const bool set = (SR() >> (op & 7)) & 1;
          const bool want = !(op & 0x0400);
          if (set == want)
            {
              int k = (op >> 3) & 0x7F;
              if (k & 0x40) k -= 0x80;
              npc = static_cast<uint16_t>((pc + 1 + k) & PC_MASK);
              cyc = 2;
            }
        }
      else
        {
          const int b = op & 7;
          if (op & 0x0008) return illegal(op);
          switch ((op >> 9) & 3)
            {
            case 0:                                                        // BLD
              if (SR() & (1 << SREG_T)) R[d5] |= static_cast<uint8_t>(1 << b);
              else R[d5] &= static_cast<uint8_t>(~(1 << b));
              break;
            case 1:                                                        // BST
              if ((R[d5] >> b) & 1) SR() |= 1 << SREG_T;
              else SR() &= ~(1 << SREG_T);
              break;
            case 2: if (!((R[d5] >> b) & 1)) skip_next(); break;           // SBRC
            case 3: if ((R[d5] >> b) & 1) skip_next(); break;              // SBRS
            }
        }
      break;
    }

  pc = npc;
  return cyc;
}

}  // namespace t85
