# Testbench for timer1_pwm.elf: OC1A (PB1) duty follows "ramp".
# OCR1A = ramp - 1 (post-increment), duty = OCR1A / 256.
res r 100
res d 101
mov [arg0] $400
cll wait_ms
mov [arg0] $4
cll wait_ms                 # window: ~8 PWM periods at 1.95 kHz
mov [arg0] [&ramp]
cll peek
mov [r] [arg0]
mov [arg0] $1
cll duty
mov [d] [arg0]
cll print                   # measured duty (per-mille)
mov [arg0] [r]
sub [arg0] $1
mul [arg0] $1000
div [arg0] $256
cll print                   # expected duty
sub [arg0] [d]
mov [arg1] $1
cmp [arg0] $-40
jl bad
cmp [arg0] $40
jg bad
mov [arg0] $1
jmp chk
tag bad
mov [arg0] $0
tag chk
cll expect                  # within 4 %
mov [arg0] $4
cll pin_dir
mov [arg1] $1
cll expect                  # PB4 is an output (OC1B)
