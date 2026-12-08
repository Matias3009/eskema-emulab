// Instruction-set self test. The same code is compiled for the host (to get
// the expected checksum) and for the ATtiny85 with -DEXPECTED=<checksum>.
// On the chip: PB0 goes high on PASS, PB1 goes high on FAIL.
// It exercises 8/16/32/64-bit arithmetic (libgcc mul/div), shifts, signed
// compares, float, recursion, function pointers, a jump table, sorting,
// CRC32 and printf formatting.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __AVR__
#include <avr/io.h>
#endif

volatile uint32_t selftest_result;
volatile uint8_t  selftest_done;

static uint32_t crc32(const uint8_t* p, uint16_t n)
{
  uint32_t c = 0xFFFFFFFFu;
  while (n--)
    {
      c ^= *p++;
      for (uint8_t k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1)));
    }
  return ~c;
}

static uint16_t fib(uint8_t n) { return n < 2 ? n : (uint16_t)(fib((uint8_t)(n - 1)) + fib((uint8_t)(n - 2))); }

static int16_t op_add(int16_t a, int16_t b) { return (int16_t)(a + b); }
static int16_t op_sub(int16_t a, int16_t b) { return (int16_t)(a - b); }
static int16_t op_xor(int16_t a, int16_t b) { return (int16_t)(a ^ b); }
static int16_t op_div(int16_t a, int16_t b) { return b ? (int16_t)(a / b) : 0; }
static int16_t (*const ops[4])(int16_t, int16_t) = {op_add, op_sub, op_xor, op_div};

static __attribute__((noinline)) uint8_t classify(uint8_t x)
{
  switch (x % 9)   // dense switch -> jump table
    {
    case 0: return 11; case 1: return 23; case 2: return 5;  case 3: return 77;
    case 4: return 41; case 5: return 2;  case 6: return 99; case 7: return 61;
    default: return 13;
    }
}

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

int main(void)
{
  uint32_t h = 2166136261u;
  uint8_t buf[256];

  // 1) CRC32
  for (uint16_t i = 0; i < 256; i++) buf[i] = (uint8_t)(i * 7 + 3);
  h = mix(h, crc32(buf, 256));

  // 2) 32-bit LCG with mul / div / mod
  uint32_t x = 12345;
  for (uint8_t i = 0; i < 50; i++)
    {
      x = x * 1103515245u + 12345u;
      h = mix(h, x / 7u);
      h = mix(h, x % 1000u);
    }

  // 3) signed 16-bit and 8-bit arithmetic
  int16_t s = -1234;
  for (int8_t i = -20; i < 20; i++)
    {
      s = (int16_t)(s * 3 + i);
      s = (int16_t)(s / 5);
      h = mix(h, (uint16_t)s);
      h = mix(h, (uint8_t)((int8_t)i >> 2));
      h = mix(h, (uint32_t)(i < (int8_t)(s & 0x7F)));
    }

  // 4) 64-bit
  uint64_t big = 0x0123456789ABCDEFull;
  for (uint8_t i = 0; i < 10; i++)
    {
      big = big * 6364136223846793005ull + 1442695040888963407ull;
      h = mix(h, (uint32_t)(big >> 29));
      h = mix(h, (uint32_t)(big % 1000003ull));
    }

  // 5) float (single precision on both)
  float f = 1.0f;
  for (uint8_t i = 0; i < 40; i++) f = f * 1.0625f + 0.5f / (float)(i + 1);
  h = mix(h, (uint32_t)(int32_t)(f * 1000.0f));

  // 6) recursion, function pointers, jump table
  h = mix(h, fib(15));
  for (uint8_t i = 0; i < 16; i++) h = mix(h, (uint16_t)ops[i & 3]((int16_t)(i * 100 - 700), (int16_t)(i - 7)));
  for (uint8_t i = 0; i < 30; i++) h = mix(h, classify((uint8_t)(i * 13)));

  // 7) bubble sort
  for (uint8_t i = 0; i < 64; i++) buf[i] = (uint8_t)((i * 37 + 11) ^ 0x5A);
  for (uint8_t i = 0; i < 63; i++)
    for (uint8_t j = 0; j < 63 - i; j++)
      if (buf[j] > buf[j + 1]) { uint8_t t = buf[j]; buf[j] = buf[j + 1]; buf[j + 1] = t; }
  for (uint8_t i = 0; i < 64; i += 7) h = mix(h, buf[i]);

  // 8) printf formatting
  char txt[48];
  snprintf(txt, sizeof txt, "%" PRId32 ":%u:%x:%d", (int32_t)-123456, 54321u, 0xBEEFu, -77);
  for (char* p = txt; *p; p++) h = mix(h, (uint8_t)*p);
  h = mix(h, (uint32_t)strlen(txt));

  selftest_result = h;
  selftest_done = 1;

#ifdef __AVR__
  DDRB |= _BV(PB0) | _BV(PB1);
  if (h == (uint32_t)EXPECTED) PORTB |= _BV(PB0);
  else PORTB |= _BV(PB1);
  for (;;) {}
#else
  printf("%" PRIu32 "\n", h);
  return 0;
#endif
}
