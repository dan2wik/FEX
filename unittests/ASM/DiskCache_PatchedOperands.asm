%ifdef CONFIG
{
  "RegData": {
    "R8": "0x54142525486be204",
    "R9": "0x060646078605f4d2",
    "R10": "0x4c0c0c0c8c0a0d6e"
  }
}
%endif

; Three copies of one function that differ only in immediates, displacements and branch offsets.
; With the disk cache enabled, the later copies reuse the host code of the first copy, patched with their own values.

; Arguments: imm64, imm32, disp32, data label, mov imm32, cmp imm8
%macro PATCHED_BODY 6
  mov rax, strict qword %1
  add rax, strict dword %2
  mov rdx, [rsi + %3]
  add rax, rdx
  mov rdx, [rsi + rdi * 8 + %3]
  add rax, rdx
  mov rdx, [rel %4]
  add rax, rdx
  ; The test code is loaded at 0x10000.
  mov rdx, [abs 0x10000 + %4]
  add rax, rdx
  mov edx, %5
  add rax, rdx
  call helper
  cmp rbx, strict byte %6
  setl cl
  movzx ecx, cl
  shl rcx, 62
  xor rax, rcx
  ret
%endmacro

mov rsp, 0xe8000000

mov rcx, 0xe0000000
mov rax, 0x0101010101010101
mov [rcx], rax
mov rax, 0x0202020202020202
mov [rcx + 8], rax
mov rax, 0x0404040404040404
mov [rcx + 16], rax
mov rax, 0x0808080808080808
mov [rcx + 24], rax

mov rdi, 1
mov rbx, 4

mov rsi, 0xe0000000 - 0x12340
call func_a
mov r8, rax

mov rsi, 0xe0000008 + 0x20000
call func_b
mov r9, rax

mov rsi, 0xe0000010 - 0x7fff0010
call func_c
mov r10, rax

hlt

helper:
  add rax, 0x100
  ret

align 16
func_a:
  PATCHED_BODY 0x1111222233334444, 0x12345678, 0x12340, data_a, 0x00012345, 5

align 16
func_b:
  PATCHED_BODY 0x0000000100000000, -0x1235, -0x20000, data_b, 0x80000001, -3

align 16
func_c:
  PATCHED_BODY 0xfffffffffffe0000, -0x7ffefffe, 0x7fff0010, data_c, 0xffff0000, 0x7f

align 8
data_a:
  dq 0x1000
data_b:
  dq 0x200000000000
data_c:
  dq 0x30
