%ifdef CONFIG
{
  "RegData": {
    "RAX": "0x10101010"
  }
}
%endif

; Indirect branches to targets that share an L1 lookup cache slot must still reach the right block.
; At the 8K-entry L1, t0/t1 share a slot when the index is the low address bits, t0/t2 share one with the (rip ^ (rip >> 4)) hash.
; t2/t3 are in the same 16 bytes.

mov rsp, 0xe8000000

xor eax, eax
mov ecx, 16
lea r9, [rel t0]
lea r10, [rel t1]
lea r11, [rel t2]
lea r12, [rel t3]

loop:
lea r15, [rel back0]
jmp r9
back0:
lea r15, [rel back1]
jmp r10
back1:
lea r15, [rel back2]
jmp r11
back2:
lea r15, [rel back3]
jmp r12
back3:
dec ecx
jnz loop

hlt

times (0x30000 - ($ - $$)) db 0x90
t0:
add rax, 0x1
jmp r15

times (0x32000 - ($ - $$)) db 0x90
t1:
add rax, 0x100
jmp r15

times (0x41111 - ($ - $$)) db 0x90
t2:
add rax, 0x10000
jmp r15

t3:
add rax, 0x1000000
jmp r15
