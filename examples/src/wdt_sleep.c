// Low power blink: sleeps in power-down and wakes up every 0.5 s with the
// watchdog interrupt to toggle PB1.
#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/sleep.h>

volatile uint16_t wakeups;

ISR(WDT_vect) { wakeups++; }

int main(void)
{
  DDRB |= _BV(PB1);
  WDTCR = _BV(WDIE) | _BV(WDP2) | _BV(WDP0);     // interrupt mode, 0.5 s
  set_sleep_mode(SLEEP_MODE_PWR_DOWN);
  sei();
  for (;;)
    {
      sleep_mode();
      PORTB ^= _BV(PB1);
    }
}
