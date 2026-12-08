// Reads a voltage on PB2 (ADC1) and shows it as a 4-LED bar graph on
// PB0, PB1, PB3, PB4. Set the voltage with the PB2 slider in the UI.
#include <avr/io.h>

volatile uint16_t adc_value;
volatile uint8_t  bar;

int main(void)
{
  DDRB  |= _BV(PB0) | _BV(PB1) | _BV(PB3) | _BV(PB4);
  DIDR0 |= _BV(ADC1D);                           // analog input: no digital buffer
  ADMUX  = _BV(MUX0);                            // ADC1, Vcc reference
  ADCSRA = _BV(ADEN) | _BV(ADPS2) | _BV(ADPS1);  // enable, clk/64

  static const uint8_t leds[4] = {_BV(PB0), _BV(PB1), _BV(PB3), _BV(PB4)};
  for (;;)
    {
      ADCSRA |= _BV(ADSC);
      while (ADCSRA & _BV(ADSC)) {}
      adc_value = ADC;
      bar = (uint8_t)((adc_value + 102) / 205);  // 0..5 -> 0..4 LEDs
      uint8_t out = 0;
      for (uint8_t i = 0; i < 4; i++)
        if (i < bar) out |= leds[i];
      PORTB = (PORTB & ~(_BV(PB0) | _BV(PB1) | _BV(PB3) | _BV(PB4))) | out;
    }
}
