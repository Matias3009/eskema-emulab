# Testbench for button_toggle.elf
# Presses the button on PB3 five times and checks that the LED on PB4
# toggles each time and that the firmware's "presses" variable counts.
res i     100
res want  101

mov [arg0] $10
cll wait_ms                 # let the firmware boot
mov [arg0] $4
cll pin_get
mov [arg1] $0
cll expect                  # LED starts off

mov [i] $0
mov [want] $0
tag press
  mov [arg0] $3
  mov [arg1] $0
  cll pin_set               # press: PB3 to GND
  mov [arg0] $20
  cll wait_ms
  mov [arg0] $3
  mov [arg1] $-1
  cll pin_set               # release: the pull-up brings it high
  mov [arg0] $20
  cll wait_ms
  xor [want] $1             # the LED should have toggled
  mov [arg0] $4
  cll pin_get
  mov [arg1] [want]
  cll expect
  add [i] $1
  cmp [i] $5
  jl press

mov [arg0] [&presses]       # address of the C variable "presses"
cll peek
mov [arg1] $5
cll expect
