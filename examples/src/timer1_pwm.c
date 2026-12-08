// Timer1 PWM clocked by the 64 MHz PLL: OC1A (PB1) ramps up slowly,
// OC1B (PB4) "beats" like a heart. PWM frequency: 64 MHz / 128 / 256 = 1.95 kHz.
#include <avr/io.h>
#include <util/delay.h>

volatile uint8_t ramp, beat;

int main(void)
{
  DDRB |= _BV(PB1) | _BV(PB4);
  PLLCSR = _BV(PLLE);                       // start the PLL
  while (!(PLLCSR & _BV(PLOCK))) {}
  PLLCSR |= _BV(PCKE);                      // Timer1 runs from PCK (64 MHz)

  OCR1C = 255;
  TCCR1 = _BV(PWM1A) | _BV(COM1A1) | _BV(CS13);   // PWM A, clear on match, PCK/128
  GTCCR = _BV(PWM1B) | _BV(COM1B1);               // PWM B

  static const uint8_t heart[16] = {0, 40, 160, 255, 160, 60, 20, 90, 180, 90, 30, 10, 0, 0, 0, 0};
  uint8_t step = 0;
  for (;;)
    {
      OCR1A = ramp++;
      beat = heart[(step++ >> 3) & 15];
      OCR1B = beat;
      _delay_ms(5);
    }
}
