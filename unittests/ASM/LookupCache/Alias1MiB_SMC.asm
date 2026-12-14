%ifdef CONFIG
{
  "RegData": {
    "R8": "0xBB8",
    "R10": "0x1388",
    "R12": "0x1770"
  },
  "MemoryRegions": {
    "0x10000000": "4096",
    "0x10100000": "4096"
  }
}
%endif

; Two indirect call targets 1 MiB apart miss L1 on every call and are served by the hashed lookup table.
; Each target is then rewritten by a store to its code, and the next calls must run the new code.

mov rsp, 0xe8000000

; mov eax, 1; ret
mov rcx, 0x0000C300000001B8
mov [abs 0x10000000], rcx
; mov eax, 2; ret
mov rcx, 0x0000C300000002B8
mov [abs 0x10100000], rcx

%macro alias_loop 1
  xor %1, %1
  mov r9, 1000
%%loop:
  mov rbx, 0x10000000
  call rbx
  add %1, rax
  mov rbx, 0x10100000
  call rbx
  add %1, rax
  dec r9
  jnz %%loop
%endmacro

alias_loop r8

; Rewrite the first target to mov eax, 3.
mov byte [abs 0x10000001], 3
alias_loop r10

; Rewrite the second target to mov eax, 3.
mov byte [abs 0x10100001], 3
alias_loop r12

hlt
