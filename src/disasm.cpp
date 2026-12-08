// Disassembler, symbol lookup and the JSON state snapshot.

#include "attiny85.hpp"

#include <cstdarg>
#include <cstdio>
#include <string>

namespace t85 {

const char* io_name(uint8_t a)
{
  static const char* const kNames[64] = {
    nullptr, nullptr, nullptr, "ADCSRB", "ADCL", "ADCH", "ADCSRA", "ADMUX",
    "ACSR", nullptr, nullptr, nullptr, nullptr, "USICR", "USISR", "USIDR",
    "USIBR", "GPIOR0", "GPIOR1", "GPIOR2", "DIDR0", "PCMSK", "PINB", "DDRB",
    "PORTB", nullptr, nullptr, nullptr, "EECR", "EEDR", "EEARL", "EEARH",
    "PRR", "WDTCR", "DWDR", "DTPS1", "DT1B", "DT1A", "CLKPR", "PLLCSR",
    "OCR0B", "OCR0A", "TCCR0A", "OCR1B", "GTCCR", "OCR1C", "OCR1A", "TCNT1",
    "TCCR1", "OSCCAL", "TCNT0", "TCCR0B", "MCUSR", "MCUCR", nullptr, "SPMCSR",
    "TIFR", "TIMSK", "GIFR", "GIMSK", nullptr, "SPL", "SPH", "SREG",
  };
  return kNames[a & 0x3F];
}

namespace {

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...)
{
  char buf[128];
  va_list ap;
  va_start(ap, f);
  std::vsnprintf(buf, sizeof buf, f, ap);
  va_end(ap);
  return buf;
}

std::string ioa(uint8_t a)
{
  if (const char* n = io_name(a)) return n;
  return fmt("0x%02X", a);
}

std::string json_escape(const std::string& s)
{
  std::string o;
  o.reserve(s.size() + 2);
  for (char c : s)
    {
      switch (c)
        {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\t': o += "\\t"; break;
        default:
          if (static_cast<unsigned char>(c) < 0x20) o += fmt("\\u%04x", c);
          else o += c;
        }
    }
  return o;
}

}  // namespace

std::string ATtiny85::symbol_for(uint16_t word_addr) const
{
  const uint32_t b = static_cast<uint32_t>(word_addr) * 2;
  const Symbol* best = nullptr;
  for (const auto& s : funcs_)
    {
      if (s.addr > b) break;
      best = &s;
    }
  if (!best) return "";
  if (best->size && b >= best->addr + best->size) return "";
  if (b == best->addr) return best->name;
  return fmt("%s+0x%x", best->name.c_str(), b - best->addr);
}

std::string ATtiny85::disasm(uint16_t pcw, int* words) const
{
  const uint16_t op = fetch(pcw);
  if (words) *words = is_two_word(op) ? 2 : 1;

  const int d5  = (op >> 4) & 0x1F;
  const int r5  = (op & 0x0F) | ((op >> 5) & 0x10);
  const int d16 = 16 + ((op >> 4) & 0x0F);
  const int K8  = (op & 0x0F) | ((op >> 4) & 0xF0);
  auto target = [&](int k) {
    const uint16_t t = static_cast<uint16_t>((pcw + 1 + k) & PC_MASK);
    std::string s = fmt("0x%04x", t * 2);
    const std::string sym = symbol_for(t);
    if (!sym.empty()) s += " <" + sym + ">";
    return s;
  };

  switch (op >> 12)
    {
    case 0x0:
      if (op == 0) return "nop";
      switch ((op >> 10) & 3)
        {
        case 0:
          if ((op & 0xFF00) == 0x0100) return fmt("movw r%d, r%d", ((op >> 4) & 0xF) * 2, (op & 0xF) * 2);
          return fmt(".word 0x%04x", op);
        case 1: return fmt("cpc r%d, r%d", d5, r5);
        case 2: return fmt("sbc r%d, r%d", d5, r5);
        default: return d5 == r5 ? fmt("lsl r%d", d5) : fmt("add r%d, r%d", d5, r5);
        }
    case 0x1:
      switch ((op >> 10) & 3)
        {
        case 0: return fmt("cpse r%d, r%d", d5, r5);
        case 1: return fmt("cp r%d, r%d", d5, r5);
        case 2: return fmt("sub r%d, r%d", d5, r5);
        default: return d5 == r5 ? fmt("rol r%d", d5) : fmt("adc r%d, r%d", d5, r5);
        }
    case 0x2:
      switch ((op >> 10) & 3)
        {
        case 0: return d5 == r5 ? fmt("tst r%d", d5) : fmt("and r%d, r%d", d5, r5);
        case 1: return d5 == r5 ? fmt("clr r%d", d5) : fmt("eor r%d, r%d", d5, r5);
        case 2: return fmt("or r%d, r%d", d5, r5);
        default: return fmt("mov r%d, r%d", d5, r5);
        }
    case 0x3: return fmt("cpi r%d, 0x%02X", d16, K8);
    case 0x4: return fmt("sbci r%d, 0x%02X", d16, K8);
    case 0x5: return fmt("subi r%d, 0x%02X", d16, K8);
    case 0x6: return fmt("ori r%d, 0x%02X", d16, K8);
    case 0x7: return fmt("andi r%d, 0x%02X", d16, K8);
    case 0x8:
    case 0xA:
      {
        const int q = (op & 7) | ((op >> 7) & 0x18) | ((op >> 8) & 0x20);
        const char p = (op & 0x08) ? 'Y' : 'Z';
        if (op & 0x0200) return q ? fmt("std %c+%d, r%d", p, q, d5) : fmt("st %c, r%d", p, d5);
        return q ? fmt("ldd r%d, %c+%d", d5, p, q) : fmt("ld r%d, %c", d5, p);
      }
    case 0x9:
      switch ((op >> 8) & 0xF)
        {
        case 0x0: case 0x1:
          switch (op & 0xF)
            {
            case 0x0: return fmt("lds r%d, 0x%04X", d5, fetch(pcw + 1));
            case 0x1: return fmt("ld r%d, Z+", d5);
            case 0x2: return fmt("ld r%d, -Z", d5);
            case 0x4: return fmt("lpm r%d, Z", d5);
            case 0x5: return fmt("lpm r%d, Z+", d5);
            case 0x9: return fmt("ld r%d, Y+", d5);
            case 0xA: return fmt("ld r%d, -Y", d5);
            case 0xC: return fmt("ld r%d, X", d5);
            case 0xD: return fmt("ld r%d, X+", d5);
            case 0xE: return fmt("ld r%d, -X", d5);
            case 0xF: return fmt("pop r%d", d5);
            default: break;
            }
          break;
        case 0x2: case 0x3:
          switch (op & 0xF)
            {
            case 0x0: return fmt("sts 0x%04X, r%d", fetch(pcw + 1), d5);
            case 0x1: return fmt("st Z+, r%d", d5);
            case 0x2: return fmt("st -Z, r%d", d5);
            case 0x9: return fmt("st Y+, r%d", d5);
            case 0xA: return fmt("st -Y, r%d", d5);
            case 0xC: return fmt("st X, r%d", d5);
            case 0xD: return fmt("st X+, r%d", d5);
            case 0xE: return fmt("st -X, r%d", d5);
            case 0xF: return fmt("push r%d", d5);
            default: break;
            }
          break;
        case 0x4: case 0x5:
          switch (op & 0xF)
            {
            case 0x0: return fmt("com r%d", d5);
            case 0x1: return fmt("neg r%d", d5);
            case 0x2: return fmt("swap r%d", d5);
            case 0x3: return fmt("inc r%d", d5);
            case 0x5: return fmt("asr r%d", d5);
            case 0x6: return fmt("lsr r%d", d5);
            case 0x7: return fmt("ror r%d", d5);
            case 0xA: return fmt("dec r%d", d5);
            case 0xC: case 0xD: return "jmp " + target(static_cast<int>(fetch(pcw + 1) & PC_MASK) - pcw - 1);
            case 0xE: case 0xF: return "call " + target(static_cast<int>(fetch(pcw + 1) & PC_MASK) - pcw - 1);
            case 0x8:
              if (!(op & 0x0100))
                {
                  static const char* const kSet[8] = {"sec", "sez", "sen", "sev", "ses", "seh", "set", "sei"};
                  static const char* const kClr[8] = {"clc", "clz", "cln", "clv", "cls", "clh", "clt", "cli"};
                  return (op & 0x80) ? kClr[(op >> 4) & 7] : kSet[(op >> 4) & 7];
                }
              switch ((op >> 4) & 0xF)
                {
                case 0x0: return "ret";
                case 0x1: return "reti";
                case 0x8: return "sleep";
                case 0x9: return "break";
                case 0xA: return "wdr";
                case 0xC: return "lpm";
                case 0xE: return "spm";
                default: break;
                }
              break;
            case 0x9:
              if (op == 0x9409) return "ijmp";
              if (op == 0x9509) return "icall";
              break;
            default: break;
            }
          break;
        case 0x6: return fmt("adiw r%d, 0x%02X", 24 + ((op >> 4) & 3) * 2, (op & 0xF) | ((op >> 2) & 0x30));
        case 0x7: return fmt("sbiw r%d, 0x%02X", 24 + ((op >> 4) & 3) * 2, (op & 0xF) | ((op >> 2) & 0x30));
        case 0x8: return "cbi "  + ioa((op >> 3) & 0x1F) + fmt(", %d", op & 7);
        case 0x9: return "sbic " + ioa((op >> 3) & 0x1F) + fmt(", %d", op & 7);
        case 0xA: return "sbi "  + ioa((op >> 3) & 0x1F) + fmt(", %d", op & 7);
        case 0xB: return "sbis " + ioa((op >> 3) & 0x1F) + fmt(", %d", op & 7);
        default: return fmt(".word 0x%04x  ; illegal (mul)", op);
        }
      break;
    case 0xB:
      {
        const uint8_t A = static_cast<uint8_t>((op & 0xF) | ((op >> 5) & 0x30));
        if (op & 0x0800) return "out " + ioa(A) + fmt(", r%d", d5);
        return fmt("in r%d, ", d5) + ioa(A);
      }
    case 0xC:
    case 0xD:
      {
        int k = op & 0x0FFF;
        if (k & 0x0800) k -= 0x1000;
        return std::string((op & 0x1000) ? "rcall " : "rjmp ") + target(k);
      }
    case 0xE: return K8 == 0xFF ? fmt("ser r%d", d16) : fmt("ldi r%d, 0x%02X", d16, K8);
    case 0xF:
      if (!(op & 0x0800))
        {
          static const char* const kBrs[8] = {"brcs", "breq", "brmi", "brvs", "brlt", "brhs", "brts", "brie"};
          static const char* const kBrc[8] = {"brcc", "brne", "brpl", "brvc", "brge", "brhc", "brtc", "brid"};
          int k = (op >> 3) & 0x7F;
          if (k & 0x40) k -= 0x80;
          return std::string((op & 0x0400) ? kBrc[op & 7] : kBrs[op & 7]) + " " + target(k);
        }
      if (op & 0x0008) break;
      switch ((op >> 9) & 3)
        {
        case 0: return fmt("bld r%d, %d", d5, op & 7);
        case 1: return fmt("bst r%d, %d", d5, op & 7);
        case 2: return fmt("sbrc r%d, %d", d5, op & 7);
        default: return fmt("sbrs r%d, %d", d5, op & 7);
        }
    }
  return fmt(".word 0x%04x", op);
}

std::string ATtiny85::state_json() const
{
  std::string j;
  j.reserve(4096);
  j += fmt("{\"ok\":true,\"cycles\":%llu,\"instructions\":%llu,\"time_us\":%.3f,\"cpu_hz\":%.0f,",
           static_cast<unsigned long long>(cycles), static_cast<unsigned long long>(instructions),
           static_cast<double>(time_ps) / 1e6, cpu_hz());
  j += fmt("\"pc\":%u,\"sp\":%u,\"sreg\":%u,\"sleeping\":%s,\"halted\":%s,\"break\":%s,\"vcc\":%.2f,",
           pc, sp(), sreg(), sleeping_ ? "true" : "false", halted_ ? "true" : "false",
           break_hit_ ? "true" : "false", vcc_);
  j += "\"func\":\"" + json_escape(symbol_for(pc)) + "\",";
  j += "\"insn\":\"" + json_escape(disasm(pc)) + "\",";
  j += "\"error\":\"" + json_escape(error_) + "\",";
  j += fmt("\"program_bytes\":%u,", program_bytes);

  j += "\"pins\":[";
  for (int i = 0; i < NPINS; i++)
    {
      if (i) j += ',';
      j += fmt("{\"n\":%d,\"ddr\":%d,\"port\":%d,\"level\":%d,\"link\":%u,\"drive\":\"%s\",\"volts\":%.3f,"
               "\"hi\":%.4f,\"lo\":%.4f,\"edges\":%u,\"fn\":\"%s\"}",
               i, is_output(i) ? 1 : 0, (IO(io::PORTB) >> i) & 1, level(i) ? 1 : 0, links_[i],
               drive_name(drive_[i]), pin_voltage(i), duty_high(i), duty_low(i), edges_[i],
               json_escape(pin_function(i)).c_str());
    }
  j += "],\"regs\":[";
  for (int i = 0; i < 32; i++) j += fmt(i ? ",%u" : "%u", data[i]);
  j += "],\"io\":{";
  bool first = true;
  for (int a = 0; a < 64; a++)
    if (const char* n = io_name(static_cast<uint8_t>(a)))
      {
        j += fmt("%s\"%s\":%u", first ? "" : ",", n, IO(static_cast<uint8_t>(a)));
        first = false;
      }
  j += "},\"vars\":[";
  int nv = 0;
  for (const auto& v : vars_)
    {
      if (nv == 64) break;
      j += fmt("%s{\"name\":\"%s\",\"addr\":%u,\"size\":%u,\"bytes\":[", nv ? "," : "",
               json_escape(v.name).c_str(), v.addr, v.size);
      const uint32_t n = v.size > 16 ? 16 : v.size;
      for (uint32_t k = 0; k < n; k++) j += fmt(k ? ",%u" : "%u", peek(static_cast<uint16_t>(v.addr + k)));
      j += "]}";
      ++nv;
    }
  j += "]}";
  return j;
}

}  // namespace t85
