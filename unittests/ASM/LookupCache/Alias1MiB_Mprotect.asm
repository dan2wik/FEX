%ifdef CONFIG
{
  "RegData": {
    "R8": "0xBB8",
    "R10": "0x1770",
    "R12": "0xFA0"
  },
  "MemoryRegions": {
    "0x10000000": "4096",
    "0x10100000": "4096"
  }
}
%endif

; Two indirect call targets 1 MiB apart miss L1 on every call and are served by the hashed lookup table.
; The first target is made non-executable, rewritten and made executable again, and the next calls must run the new code.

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

%macro do_mprotect 1
  mov rax, 10
  mov rdi, 0x10000000
  mov rsi, 4096
  mov rdx, %1
  syscall
%endmacro

alias_loop r8

; PROT_READ | PROT_WRITE, then mov eax, 4, then PROT_READ | PROT_EXEC.
do_mprotect 3
mov byte [abs 0x10000001], 4
do_mprotect 5
alias_loop r10

; Same again with PROT_NONE in between and mov eax, 2.
do_mprotect 0
do_mprotect 3
mov byte [abs 0x10000001], 2
do_mprotect 7
alias_loop r12

hlt
