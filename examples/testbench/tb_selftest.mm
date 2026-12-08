# Testbench for selftest.elf: PB0 high = PASS, PB1 high = FAIL.
mov [arg0] $150
cll wait_ms
mov [arg0] [&selftest_done]
cll peek
mov [arg1] $1
cll expect
mov [arg0] $0
cll pin_get
mov [arg1] $1
cll expect
mov [arg0] $1
cll pin_get
mov [arg1] $0
cll expect
