// Scanning light on PB0..PB4, timed by a 1 ms Timer0 CTC interrupt.
#include <avr/interrupt.h>
#include <avr/io.h>
#include <util/atomic.h>

volatile uint32_t millis_count;
uint8_t position;
int8_t  direction = 1;

ISR(TIM0_COMPA_vect) { millis_count++; }

static uint32_t millis(void)
{
  uint32_t m;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { m = millis_count; }
  return m;
}

int main(void)
{
  DDRB  |= 0x1F;                      // PB0..PB4 outputs
  TCCR0A = _BV(WGM01);                // CTC
  TCCR0B = _BV(CS01) | _BV(CS00);     // 8 MHz / 64 = 125 kHz
  OCR0A  = 124;                       // 125 ticks = 1 ms
  TIMSK |= _BV(OCIE0A);
  sei();

  uint32_t last = 0;
  for (;;)
    {
      if (millis() - last >= 90)
        {
          last += 90;
          PORTB = (PORTB & ~0x1F) | (1 << position);
          if (position == 4) direction = -1;
          else if (position == 0) direction = 1;
          position += direction;
        }
    }
}
