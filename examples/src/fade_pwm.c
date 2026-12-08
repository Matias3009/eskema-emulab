// "Breathing" LEDs with Timer0 fast PWM: OC0A (PB0) fades in while
// OC0B (PB1) fades out. PWM frequency: 8 MHz / 64 / 256 = 488 Hz.
#include <avr/io.h>
#include <util/delay.h>

volatile uint8_t brightness;   // watch it change in the "Variables" panel

int main(void)
{
  DDRB  |= _BV(PB0) | _BV(PB1);
  TCCR0A = _BV(COM0A1) | _BV(COM0B1) | _BV(WGM01) | _BV(WGM00);  // fast PWM, non-inverting
  TCCR0B = _BV(CS01) | _BV(CS00);                                // clk/64

  int8_t dir = 1;
  for (;;)
    {
      OCR0A = brightness;
      OCR0B = 255 - brightness;
      brightness += dir;
      if (brightness == 255 || brightness == 0) dir = -dir;
      _delay_ms(6);
    }
}
