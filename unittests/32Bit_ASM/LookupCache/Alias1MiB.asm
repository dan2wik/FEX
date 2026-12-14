%ifdef CONFIG
{
  "RegData": {
    "RAX": "0xBB8",
    "RBX": "0x1388",
    "RCX": "0x1770",
    "RDX": "0x1B58",
    "RSI": "0x2328"
  },
  "MemoryRegions": {
    "0x10000000": "4096",
    "0x10100000": "4096",
    "0x10200000": "4096"
  },
  "Mode": "32BIT"
}
%endif

; Two indirect call targets 1 MiB apart miss L1 on every call and are served by the hashed lookup table.
; The first target is then rewritten by a store, by mprotect and a store, and by munmap and mmap2, and each pass must run the new code.
; Pass sums are kept at 0x10200000 because the syscalls use most registers.

mov esp, 0xe000_1000

%macro set_code 2
  mov dword [%1], (%2 << 8) | 0xB8
  mov dword [%1 + 4], 0xC300
%endmacro

%macro alias_loop 1
  mov dword [0x10200000 + %1 * 4], 0
  mov ecx, 1000
%%loop:
  mov ebx, 0x10000000
  call ebx
  add [0x10200000 + %1 * 4], eax
  mov ebx, 0x10100000
  call ebx
  add [0x10200000 + %1 * 4], eax
  dec ecx
  jnz %%loop
%endmacro

%macro do_mprotect 1
  mov eax, 125
  mov ebx, 0x10000000
  mov ecx, 4096
  mov edx, %1
  int 0x80
%endmacro

set_code 0x10000000, 1
set_code 0x10100000, 2
alias_loop 0

; Store: first target becomes mov eax, 3.
mov byte [0x10000001], 3
alias_loop 1

; mprotect: first target becomes mov eax, 4.
do_mprotect 3
mov byte [0x10000001], 4
do_mprotect 5
alias_loop 2

; munmap and mmap2 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED with PROT_READ | PROT_WRITE | PROT_EXEC: first target becomes mov eax, 5.
mov eax, 91
mov ebx, 0x10000000
mov ecx, 4096
int 0x80
mov eax, 192
mov ebx, 0x10000000
mov ecx, 4096
mov edx, 7
mov esi, 0x32
mov edi, -1
xor ebp, ebp
int 0x80
set_code 0x10000000, 5
alias_loop 3

; Store to the second target: mov eax, 4.
mov byte [0x10100001], 4
alias_loop 4

mov eax, [0x10200000]
mov ebx, [0x10200004]
mov ecx, [0x10200008]
mov edx, [0x1020000C]
mov esi, [0x10200010]
hlt
