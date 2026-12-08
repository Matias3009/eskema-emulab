# Testbench for adc_bargraph.elf: voltage on PB2 -> LEDs on PB0 PB1 PB3 PB4.
mov [arg0] $2
mov [arg1] $0
cll pin_mv                  # 0 V
mov [arg0] $5
cll wait_ms
mov [arg0] [&adc_value]
cll peek16
mov [arg1] $0
cll expect
mov [arg0] $0
cll pin_get
mov [arg1] $0
cll expect                  # no LEDs

mov [arg0] $2
mov [arg1] $2500
cll pin_mv                  # 2.5 V -> 512 -> 2 LEDs
mov [arg0] $5
cll wait_ms
mov [arg0] [&adc_value]
cll peek16
mov [arg1] $512
cll expect
mov [arg0] $1
cll pin_get
mov [arg1] $1
cll expect                  # PB1 on
mov [arg0] $3
cll pin_get
mov [arg1] $0
cll expect                  # PB3 off

mov [arg0] $2
mov [arg1] $5000
cll pin_mv                  # 5 V -> 1023 -> all 4 LEDs
mov [arg0] $5
cll wait_ms
mov [arg0] [&bar]
cll peek
mov [arg1] $5
cll expect
mov [arg0] $4
cll pin_get
mov [arg1] $1
cll expect                  # PB4 on
