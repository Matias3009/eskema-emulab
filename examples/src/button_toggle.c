// A push button on PB3 (to GND, internal pull-up) toggles the LED on PB4.
// Uses the pin-change interrupt and sleeps (idle) between presses.
#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/sleep.h>

volatile uint8_t presses;

ISR(PCINT0_vect)
{
  if (!(PINB & _BV(PB3)))      // falling edge = pressed
    {
      presses++;
      PORTB ^= _BV(PB4);
    }
}

int main(void)
{
  DDRB  |= _BV(PB4);
  PORTB |= _BV(PB3);           // pull-up on the button pin
  GIMSK |= _BV(PCIE);
  PCMSK |= _BV(PCINT3);
  set_sleep_mode(SLEEP_MODE_IDLE);
  sei();
  for (;;) sleep_mode();
}
