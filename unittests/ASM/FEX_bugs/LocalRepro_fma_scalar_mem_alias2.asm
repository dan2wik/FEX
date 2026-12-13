%ifdef CONFIG
{
  "HostFeatures": ["AVX"],
  "RegData": {
    "XMM0": ["0x40400000c0400000", "0x40a0000040800000", "0", "0"],
    "XMM5": ["0x40400000c1280000", "0x40a0000040800000", "0", "0"],
    "XMM7": ["0x40400000c0f00000", "0x40a0000040800000", "0", "0"],
    "XMM4": ["0x40c0000040800000", "0x4120000041000000", "0", "0"]
  }
}
%endif

; 132 and 213 memory forms plus a 231 form whose upper source is also a multiplicand.
vmovups xmm0, [rel .a]
vmovups xmm1, [rel .b]
vmovaps xmm3, xmm0
vfmadd132ss xmm0, xmm1, dword [rel .c]
vmovups xmm5, [rel .a]
vmovaps xmm6, xmm5
vfmadd213ss xmm5, xmm1, dword [rel .c]
vmovups xmm7, [rel .a]
vfmadd231ss xmm7, xmm7, dword [rel .d]
vaddps xmm4, xmm3, xmm6

hlt

align 32
.a:
dd 2.0, 3.0, 4.0, 5.0
.b:
dd -6.0, -7.0, -8.0, -9.0
.c:
dd 1.5, 0.0, 0.0, 0.0
.d:
dd -4.75, 0.0, 0.0, 0.0
