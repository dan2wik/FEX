%ifdef CONFIG
{
  "RegData": {
    "R15": "50",
    "R14": "4"
  },
  "Env": { "FEX_DISABLEL2CACHE": "0" }
}
%endif

; Stale L2 entry after a map overwrite: R is a call-return entry of the unit at A, then of the unit at B.
mov rsp, 0xe8000000
xor r15, r15
xor r14, r14
lea rax, [rel A]
jmp rax

align 8
tab:
dq P1 - tab, P2 - tab, P3 - tab, P4 - tab

g:
ret

A:
nop
B:
call g
R:
inc r14
lea rcx, [rel tab]
mov rdx, [rcx + r14*8 - 8]
add rdx, rcx
jmp rdx

; Lookup R through the dispatcher so the L2 entry is filled with the first copy.
P1:
lea rbx, [rel P1b]
lea rax, [rel Rev]
jmp rax
P1b:
lea rax, [rel R]
jmp rax

; Compile a unit at B, which republishes R with a second copy.
P2:
lea rax, [rel B]
jmp rax

; Evict R from L1 again, then take a direct exit to R.
P3:
lea rbx, [rel C]
lea rax, [rel Rev]
jmp rax

P4:
cmp r15, 50
jae done
inc r15
mov r14, 3
C:
jmp R

; Rev collides with R in an 8192 entry L1.
times 0x2000 - ($ - R) nop
Rev:
jmp rbx

done:
hlt
