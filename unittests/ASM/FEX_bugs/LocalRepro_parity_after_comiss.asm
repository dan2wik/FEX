%ifdef CONFIG
{
  "RegData": {
    "RAX": "0x44",
    "RDX": "0x44",
    "RSI": "0x45",
    "RDI": "0x44",
    "RCX": "0x1",
    "RBX": "0x0",
    "R8":  "0x0",
    "R9":  "0x1",
    "R10": "0x0",
    "R11": "0x1",
    "R12": "0x7",
    "R13": "0x7",
    "R14": "0x0",
    "R15": "0x45"
  }
}
%endif

; Repro for review finding: OptimizeParity uses a stale PARTIAL PF state after comiss.
mov rsp, 0xe8000000
xor ebx, ebx
xor ecx, ecx
xor r8, r8
xor r9, r9
xor r10, r10
xor r11, r11
xor r12, r12
xor r14, r14
mov r13, 7
movss xmm0, [rel .one]
movss xmm1, [rel .two]

; Same block: comiss, then a flushing push, then an integer parity read.
mov eax, 0x44
comiss xmm0, xmm1
push rax
pop rdx
test eax, eax
setp cl
setnp bl
cmovp r12, r13

mov esi, 0x45
comiss xmm0, xmm1
push rsi
pop r15
test esi, esi
setp r8b
setnp r9b
cmovp r14, r13

; Across a block boundary: comiss ends the block, successor reads integer parity.
comiss xmm0, xmm1
jbe .next
nop
.next:
mov edi, 0x44
test edi, edi
setnp r10b
setp r11b

hlt

align 16
.one: dd 1.0
.two: dd 2.0
