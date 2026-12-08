# Testbench for blink.hex / blink.elf: PB0 toggles every 500 ms.
mov [arg0] $250
cll wait_ms
mov [arg0] $0
cll pin_get
mov [arg1] $1
cll expect                  # t = 250 ms: on
mov [arg0] $500
cll wait_ms
mov [arg0] $0
cll pin_get
mov [arg1] $0
cll expect                  # t = 750 ms: off
mov [arg0] $1000
cll wait_ms                 # t = 1750 ms
mov [arg0] $0
cll edges
mov [arg1] $2
cll expect                  # two edges in that second
mov [arg0] $0
cll duty
mov [arg1] $500
cll expect                  # 50 % duty (per-mille, rounded)
