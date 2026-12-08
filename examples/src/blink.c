// Blink an LED on PB0 every 500 ms.
#include <avr/io.h>
#include <util/delay.h>

int main(void)
{
  DDRB |= _BV(PB0);            // PB0 as output
  for (;;)
    {
      PORTB ^= _BV(PB0);       // toggle
      _delay_ms(500);
    }
}
