# Testbench for eeprom_counter.elf: the boot count survives resets.
mov [arg0] $1
cll wait_ms
mov [arg0] [&boot_count]
cll peek
mov [arg1] $1
cll expect
cll reset
mov [arg0] $1
cll wait_ms
cll reset
mov [arg0] $1
cll wait_ms
mov [arg0] [&boot_count]
cll peek
mov [arg1] $3
cll expect                  # third boot
mov [arg0] $0
cll pin_get
mov [arg1] $1
cll expect                  # 3 = 0b0011: PB0 on
mov [arg0] $2
cll pin_get
mov [arg1] $0
cll expect                  # PB2 off
