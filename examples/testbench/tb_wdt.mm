# Testbench for wdt_sleep.elf: watchdog wake-up every 0.5 s in power-down.
mov [arg0] $2100
cll wait_ms
mov [arg0] [&wakeups]
cll peek16
mov [arg1] $4
cll expect                  # 4 wake-ups in 2.1 s
mov [arg0] $1
cll pin_get
mov [arg1] $0
cll expect                  # PB1 toggled 4 times -> low
