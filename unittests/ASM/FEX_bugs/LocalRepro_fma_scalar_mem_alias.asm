%ifdef CONFIG
{
  "HostFeatures": ["AVX"],
  "RegData": {
    "XMM0": ["0x40400000c0e00000", "0x40a0000040800000", "0", "0"],
    "XMM1": ["0xc0e00000c0c00000", "0xc1100000c1000000", "0", "0"],
    "XMM3": ["0x4040000040000000", "0x40a0000040800000", "0", "0"],
    "XMM4": ["0x40c0000040800000", "0x4120000041000000", "0", "0"]
  }
}
%endif

; Repro for review finding: VFScalarFMAOperation clobbers a source when Dst is not tied to Upper.
vmovups xmm0, [rel .a]
vmovups xmm1, [rel .b]
vmovaps xmm3, xmm0
vfmadd231ss xmm0, xmm1, dword [rel .c]
vaddps xmm4, xmm3, xmm3

hlt

align 32
.a:
dd 2.0, 3.0, 4.0, 5.0
.b:
dd -6.0, -7.0, -8.0, -9.0
.c:
dd 1.5, 0.0, 0.0, 0.0
