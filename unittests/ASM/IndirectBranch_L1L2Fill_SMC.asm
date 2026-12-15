%ifdef CONFIG
{
  "RegData": {
    "RAX": "0x20",
    "RBX": "0x1"
  },
  "Env": { "FEX_DISABLEL2CACHE" : "0" }
}
%endif

; An SMC write must drop an L1 entry that the dispatcher filled after an L2 hit.
; This fails if the JIT and LookupCache::L1Index compute different L1 slots.
; t0 and t1 are 0x20000 apart, so they share an L1 slot at the 8K-entry size.
; Address bits 4-16 of t0 are not zero, so the folded and the plain index give different slots.

mov rsp, 0xe0001000

; Load the target offsets from memory and add the load address, so the calls stay indirect.
lea rax, [rel $$]
mov r9, [rel ptr_t0]
add r9, rax
mov r10, [rel ptr_t1]
add r10, rax

; L2 is filled on the first C++ lookup miss, so evict t0 from L1 with t1 twice before the dispatcher L2 lookup fills L1.
call r9
call r10
call r9
call r10
call r9
mov ebx, eax

; Change the immediate of t0 from 1 to 0x20.
mov dword [rel t0 + 1], 0x20

call r9

hlt

align 8
ptr_t0: dq t0 - $$
ptr_t1: dq t1 - $$

times (0x30110 - ($ - $$)) db 0x90
t0:
mov eax, 1
ret

times (0x50110 - ($ - $$)) db 0x90
t1:
mov eax, 2
ret
