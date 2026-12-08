# Testbench for knight_rider.elf: one LED at a time, moving every 90 ms.
res p 100
res i 101
mov [arg0] $135
cll wait_ms                 # first step at t = 90 ms; check mid-step (t = 135 ms): LED 0
mov [i] $0
tag loop
  mov [arg0] [i]
  cll pin_get
  mov [arg1] $1
  cll expect                # LED i is on
  mov [arg0] $90
  cll wait_ms
  add [i] $1
  cmp [i] $5
  jl loop
mov [arg0] $3               # t = 585 ms: bouncing back -> LED 3
cll pin_get
mov [arg1] $1
cll expect
mov [arg0] [&millis_count]
cll peek16
cll print                   # ~585
