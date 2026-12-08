# Testbench for fade_pwm.elf: the PWM duty on PB0 follows "brightness",
# and PB1 is its complement.
res b    100
res d    101
res sum  102

mov [arg0] $300
cll wait_ms
mov [arg0] $2               # 2 ms window: four PWM periods at 488 Hz
cll wait_ms
mov [arg0] [&brightness]
cll peek
mov [b] [arg0]
cll print                   # current brightness (0..255)
mov [arg0] $0
cll duty
mov [d] [arg0]
cll print                   # duty of PB0 in per-mille

# expected duty = (b + 1) * 1000 / 256, allow +-25 per-mille
mov [arg0] [b]
add [arg0] $1
mul [arg0] $1000
div [arg0] $256
sub [arg0] [d]
cmp [arg0] $-25
jl bad
cmp [arg0] $25
jg bad
mov [arg0] $1
jmp check
tag bad
mov [arg0] $0
tag check
mov [arg1] $1
cll expect                  # PB0 duty matches brightness

mov [arg0] $1
cll duty
mov [sum] [arg0]
add [sum] [d]
mov [arg0] $0
cmp [sum] $980
jl done
cmp [sum] $1020
jg done
mov [arg0] $1
tag done
mov [arg1] $1
cll expect                  # PB0 + PB1 duties ~ 100 %
