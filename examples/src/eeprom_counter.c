// Counts resets in EEPROM and shows the count in binary on PB0..PB3.
// Press "Reset" in the UI: the EEPROM keeps its contents across resets.
#include <avr/eeprom.h>
#include <avr/io.h>

uint8_t EEMEM ee_boots;
volatile uint8_t boot_count;

int main(void)
{
  boot_count = eeprom_read_byte(&ee_boots) + 1;  // erased EEPROM reads 0xFF -> 0
  eeprom_update_byte(&ee_boots, boot_count);
  DDRB  |= 0x0F;
  PORTB  = (PORTB & ~0x0F) | (boot_count & 0x0F);
  for (;;) {}
}
