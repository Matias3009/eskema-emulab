// Program loaders: Intel HEX, ELF (with symbols for functions and variables)
// and raw binary images.

#include "attiny85.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>

namespace t85 {

namespace {

bool read_file(const std::string& path, std::vector<uint8_t>& out)
{
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

int hexval(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

template <typename T>
bool get(const std::vector<uint8_t>& f, size_t off, T& v)
{
  if (off + sizeof(T) > f.size()) return false;
  std::memcpy(&v, f.data() + off, sizeof(T));  // ELF32 little endian (AVR)
  return true;
}

}  // namespace

bool ATtiny85::load_file(const std::string& path, std::string& err)
{
  std::vector<uint8_t> file;
  if (!read_file(path, file)) { err = "cannot read " + path; return false; }
  funcs_.clear();
  vars_.clear();
  bool ok;
  if (file.size() >= 4 && std::memcmp(file.data(), "\x7F" "ELF", 4) == 0)
    ok = load_elf(file, err);
  else if (!file.empty() && file[0] == ':')
    ok = load_hex(std::string(file.begin(), file.end()), err);
  else if (file.size() > FLASH_BYTES)
    { err = "binary image larger than 8 KB"; ok = false; }
  else
    { load_bin(file); ok = true; }
  if (ok) reset(0x01);
  return ok;
}

bool ATtiny85::load_hex(const std::string& text, std::string& err)
{
  flash.fill(0xFF);
  program_bytes = 0;
  uint32_t base = 0;
  std::istringstream in(text);
  std::string line;
  int lineno = 0;
  while (std::getline(in, line))
    {
      ++lineno;
      while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
      if (line.empty()) continue;
      if (line[0] != ':' || line.size() < 11 || (line.size() - 1) % 2)
        { err = "bad HEX record at line " + std::to_string(lineno); return false; }
      std::vector<uint8_t> b;
      for (size_t i = 1; i + 1 < line.size(); i += 2)
        {
          const int h = hexval(line[i]), l = hexval(line[i + 1]);
          if (h < 0 || l < 0) { err = "bad hex digit at line " + std::to_string(lineno); return false; }
          b.push_back(static_cast<uint8_t>(h * 16 + l));
        }
      uint8_t sum = 0;
      for (uint8_t x : b) sum = static_cast<uint8_t>(sum + x);
      if (sum != 0 || b.size() < 5u + b[0])
        { err = "HEX checksum/length error at line " + std::to_string(lineno); return false; }
      const uint8_t  n    = b[0];
      const uint32_t addr = static_cast<uint32_t>((b[1] << 8) | b[2]);
      switch (b[3])
        {
        case 0x00:
          for (uint8_t i = 0; i < n; i++)
            {
              const uint32_t a = base + addr + i;
              if (a >= FLASH_BYTES) { err = "HEX data beyond 8 KB flash"; return false; }
              flash[a] = b[4 + i];
              program_bytes = std::max(program_bytes, a + 1);
            }
          break;
        case 0x01: return true;                                        // EOF
        case 0x02: base = static_cast<uint32_t>(((b[4] << 8) | b[5]) << 4); break;
        case 0x04: base = static_cast<uint32_t>(((b[4] << 8) | b[5]) << 16); break;
        default: break;                                                // 03/05: start address
        }
    }
  return true;
}

void ATtiny85::load_bin(const std::vector<uint8_t>& file)
{
  flash.fill(0xFF);
  std::copy(file.begin(), file.end(), flash.begin());
  program_bytes = static_cast<uint32_t>(file.size());
}

bool ATtiny85::load_elf(const std::vector<uint8_t>& f, std::string& err)
{
  // ELF32 header fields we need.
  uint16_t machine = 0, phentsize = 0, phnum = 0, shentsize = 0, shnum = 0;
  uint32_t phoff = 0, shoff = 0;
  if (f.size() < 52 || f[4] != 1 || f[5] != 1) { err = "not a 32-bit little-endian ELF"; return false; }
  get(f, 18, machine);
  get(f, 28, phoff);
  get(f, 32, shoff);
  get(f, 42, phentsize);
  get(f, 44, phnum);
  get(f, 46, shentsize);
  get(f, 48, shnum);
  if (machine != 83) { err = "ELF is not for AVR (e_machine != 83)"; return false; }

  flash.fill(0xFF);
  program_bytes = 0;
  for (uint16_t i = 0; i < phnum; i++)
    {
      const size_t ph = phoff + static_cast<size_t>(i) * phentsize;
      uint32_t type = 0, offset = 0, paddr = 0, filesz = 0;
      if (!get(f, ph, type) || !get(f, ph + 4, offset) || !get(f, ph + 12, paddr) || !get(f, ph + 16, filesz))
        { err = "truncated program header"; return false; }
      if (type != 1 || filesz == 0) continue;                       // PT_LOAD only
      if (offset + static_cast<size_t>(filesz) > f.size()) { err = "truncated segment"; return false; }
      if (paddr < 0x800000)                                         // flash
        {
          if (paddr + filesz > FLASH_BYTES) { err = "program larger than 8 KB flash"; return false; }
          std::memcpy(flash.data() + paddr, f.data() + offset, filesz);
          program_bytes = std::max(program_bytes, paddr + filesz);
        }
      else if (paddr >= 0x810000 && paddr < 0x810000 + EEPROM_BYTES) // .eeprom
        {
          const uint32_t a = paddr - 0x810000;
          std::memcpy(eeprom.data() + a, f.data() + offset, std::min<uint32_t>(filesz, EEPROM_BYTES - a));
        }
    }

  // Symbols (optional): functions and data objects.
  for (uint16_t i = 0; i < shnum; i++)
    {
      const size_t sh = shoff + static_cast<size_t>(i) * shentsize;
      uint32_t type = 0, offset = 0, size = 0, link = 0, entsize = 0;
      if (!get(f, sh + 4, type) || type != 2) continue;            // SHT_SYMTAB
      get(f, sh + 16, offset);
      get(f, sh + 20, size);
      get(f, sh + 24, link);
      get(f, sh + 36, entsize);
      uint32_t str_off = 0, str_size = 0;
      const size_t ssh = shoff + static_cast<size_t>(link) * shentsize;
      get(f, ssh + 16, str_off);
      get(f, ssh + 20, str_size);
      if (entsize < 16) entsize = 16;
      for (uint32_t s = 0; s + entsize <= size; s += entsize)
        {
          uint32_t name = 0, value = 0, ssize = 0;
          uint8_t info = 0;
          get(f, offset + s, name);
          get(f, offset + s + 4, value);
          get(f, offset + s + 8, ssize);
          get(f, offset + s + 12, info);
          if (name >= str_size || str_off + name >= f.size()) continue;
          const char* p = reinterpret_cast<const char*>(f.data() + str_off + name);
          const size_t maxlen = f.size() - (str_off + name);
          std::string nm(p, strnlen(p, maxlen));
          if (nm.empty() || nm.rfind("__", 0) == 0 || nm[0] == '.') continue;
          const int stype = info & 0xF;
          if (stype == 2 && value < FLASH_BYTES)                    // STT_FUNC
            funcs_.push_back({nm, value, ssize});
          else if (stype == 1 && value >= 0x800000 + SRAM_BASE && value < 0x800000 + DATA_END && ssize > 0)
            vars_.push_back({nm, value - 0x800000, ssize});         // STT_OBJECT in SRAM
        }
    }
  std::sort(funcs_.begin(), funcs_.end(), [](const Symbol& a, const Symbol& b) { return a.addr < b.addr; });
  std::sort(vars_.begin(), vars_.end(), [](const Symbol& a, const Symbol& b) { return a.addr < b.addr; });
  return true;
}

const Symbol* ATtiny85::find_variable(const std::string& name) const
{
  for (const auto& v : vars_)
    if (v.name == name) return &v;
  return nullptr;
}

}  // namespace t85
