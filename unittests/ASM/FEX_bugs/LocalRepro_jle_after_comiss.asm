%ifdef CONFIG
{
  "RegData": {
    "RAX": "0x0",
    "RBX": "0x1",
    "RCX": "0x0",
    "RDX": "0x1"
  }
}
%endif

; Repro for review finding: FoldBranch maps JLE after comiss to Arm LE on raw fcmp flags.
; After comiss with a < b, x86 sets CF=1 and ZF=SF=OF=0, so JLE (ZF=1 or SF!=OF) is not taken.
mov rsp, 0xe8000000
xor eax, eax
xor ebx, ebx
xor ecx, ecx
xor edx, edx
movss xmm0, [rel .one]
movss xmm1, [rel .two]

comiss xmm0, xmm1
jle .taken1
mov ebx, 1
jmp .next1
.taken1:
mov eax, 1
.next1:

ucomiss xmm0, xmm1
jle .taken2
mov edx, 1
jmp .next2
.taken2:
mov ecx, 1
.next2:

hlt

align 16
.one: dd 1.0
.two: dd 2.0
