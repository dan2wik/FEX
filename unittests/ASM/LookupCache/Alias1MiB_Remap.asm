%ifdef CONFIG
{
  "RegData": {
    "R13": "0xBB8",
    "R14": "0x1B58",
    "R15": "0x2710"
  },
  "MemoryRegions": {
    "0x10000000": "4096",
    "0x10100000": "4096"
  }
}
%endif

; Two indirect call targets 1 MiB apart miss L1 on every call and are served by the hashed lookup table.
; Each target page is unmapped and mapped again at the same address with new code, and the next calls must run it.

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

; munmap then mmap MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED with PROT_READ | PROT_WRITE | PROT_EXEC, then store new code.
%macro do_remap 2
  mov rax, 11
  mov rdi, %1
  mov rsi, 4096
  syscall
  mov rax, 9
  mov rdi, %1
  mov rsi, 4096
  mov rdx, 7
  mov r10, 0x32
  mov r8, -1
  xor r9, r9
  syscall
  mov rcx, %2
  mov [abs %1], rcx
%endmacro

alias_loop r13

; First target becomes mov eax, 5.
do_remap 0x10000000, 0x0000C300000005B8
alias_loop r14

; Second target becomes mov eax, 5.
do_remap 0x10100000, 0x0000C300000005B8
alias_loop r15

hlt
