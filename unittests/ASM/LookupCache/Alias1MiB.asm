%ifdef CONFIG
{
  "RegData": {
    "R8": "0xBB8",
    "R10": "0xBB8"
  },
  "MemoryRegions": {
    "0x10000000": "4096",
    "0x10100000": "4096"
  }
}
%endif

; Two indirect call targets 1 MiB apart share an L1 slot at every L1 size, so each call misses L1.
; The second pass runs after L1 and the hashed table are warm and must give the same sum.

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
alias_loop r10

hlt
