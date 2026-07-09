.intel_syntax noprefix
.global _start

_start:
  mov eax, 1
  cpuid
  bt ecx, 26
  jnc fail
  bt ecx, 27
  jnc fail
  bt ecx, 28
  jnc fail
  xor ecx, ecx
  xgetbv
  cmp eax, 7
  jne fail
  test edx, edx
  jne fail
  mov eax, 7
  xor ecx, ecx
  cpuid
  bt ebx, 5
  jnc fail

  mov rax, 123
  vmovd xmm0, eax
  vmovq xmm1, rax
  vmovq rbx, xmm1
  cmp rbx, 123
  jne fail

  vmovups ymm0, [rip + float_a]
  vmovaps ymm1, [rip + float_b]
  vandnps ymm2, ymm0, ymm1
  vxorps ymm2, ymm2, ymm2

  vmovdqu ymm0, [rip + data_a]
  vmovdqu ymm1, [rip + data_b]
  vpxor ymm2, ymm0, ymm1
  vpand ymm3, ymm0, ymm1
  vpor ymm4, ymm2, ymm3
  vpcmpeqd ymm5, ymm4, [rip + data_or]
  vpmovmskb eax, ymm5
  cmp eax, -1
  jne fail

  vpaddd ymm2, ymm0, ymm1
  vpsubd ymm3, ymm2, ymm1
  vpaddq ymm4, ymm0, ymm1
  vpsubq ymm5, ymm4, ymm1
  vpcmpeqb ymm6, ymm3, ymm0
  vpmovmskb eax, ymm6
  cmp eax, -1
  jne fail
  vpcmpeqq ymm6, ymm5, ymm0
  vpmovmskb eax, ymm6
  cmp eax, -1
  jne fail
  vpcmpgtq ymm6, ymm1, ymm0

  vpunpcklbw ymm2, ymm0, ymm1
  vpunpckhqdq ymm3, ymm0, ymm1
  vpshufb ymm2, ymm0, [rip + shuffle_mask]
  vpshufd ymm3, ymm0, 0x1b
  vpbroadcastb ymm4, byte ptr [rip + scalar_b]
  vpbroadcastd ymm4, dword ptr [rip + scalar_d]
  vpbroadcastq ymm4, qword ptr [rip + scalar_q]
  vbroadcastss ymm4, dword ptr [rip + scalar_f]
  vbroadcastf128 ymm4, xmmword ptr [rip + vector128]
  vbroadcasti128 ymm4, xmmword ptr [rip + vector128]
  vpmovsxbw ymm5, xmmword ptr [rip + bytes16]
  vpmovsxbd ymm5, qword ptr [rip + bytes16]
  vpmovsxbq ymm5, dword ptr [rip + bytes16]
  vpmovsxwd ymm5, xmmword ptr [rip + words8]
  vpmovsxwq ymm5, qword ptr [rip + words8]
  vpmovsxdq ymm5, xmmword ptr [rip + dwords4]
  vpmovzxbw ymm5, xmmword ptr [rip + bytes16]
  vpmovzxbd ymm5, qword ptr [rip + bytes16]
  vpmovzxbq ymm5, dword ptr [rip + bytes16]
  vpmovzxwd ymm5, xmmword ptr [rip + words8]
  vpmovzxwq ymm5, qword ptr [rip + words8]
  vpmovzxdq ymm5, xmmword ptr [rip + dwords4]
  vpcmpeqd ymm6, ymm6, ymm6
  vpmaskmovd ymm5, ymm6, ymmword ptr [rip + data_a]
  vpmaskmovq ymm5, ymm6, ymmword ptr [rip + data_a]
  vpmaskmovd ymmword ptr [rip + mask_store], ymm6, ymm5
  vpermq ymm5, ymm0, 0xd8
  vpermd ymm5, ymm4, [rip + perm_idx]
  vpsrlvd ymm5, ymm0, ymm1
  vpsllvd ymm5, ymm0, ymm1
  vpsravd ymm5, ymm0, ymm1
  vpsrlvq ymm5, ymm0, ymm1
  vpsllvq ymm5, ymm0, ymm1
  vpsrlw ymm5, ymm0, 8
  vpsraw ymm5, ymm0, 8
  vpsllw ymm5, ymm0, 8
  vpsrld ymm5, ymm0, 16
  vpsrad ymm5, ymm0, 16
  vpslld ymm5, ymm0, 16
  vpsrlq ymm5, ymm0, 32
  vpsllq ymm5, ymm0, 32
  vpsrldq ymm5, ymm0, 4
  vpslldq ymm5, ymm0, 4
  vpblendd ymm5, ymm0, ymm1, 0x5a
  vblendvps ymm5, ymm0, ymm1, ymm2
  vblendvpd ymm5, ymm0, ymm1, ymm2
  vpblendvb ymm5, ymm0, ymm1, ymm2
  vinserti128 ymm6, ymm0, xmm1, 1
  vextracti128 xmm7, ymm6, 1
  vperm2i128 ymm7, ymm0, ymm1, 0x31
  vinsertf128 ymm6, ymm0, xmm1, 1
  vextractf128 xmm7, ymm6, 1
  vperm2f128 ymm7, ymm0, ymm1, 0x31
  vptest ymm0, ymm0

  vcvtdq2ps ymm2, ymm0
  vcvtps2dq ymm3, ymm2
  vcvtps2pd ymm4, xmm2
  vcvtpd2ps xmm5, ymm4
  vcvtsi2ss xmm5, xmm2, rax
  vcvtsi2sd xmm6, xmm2, rax
  vcvtss2sd xmm7, xmm2, xmm5
  vcvtsd2ss xmm7, xmm2, xmm6
  vaddps ymm4, ymm2, ymm2
  vsubps ymm4, ymm4, ymm2
  vmulps ymm4, ymm4, ymm2
  vdivps ymm4, ymm4, ymm2
  vmovapd ymm0, [rip + double_a]
  vmovapd ymm1, [rip + double_b]
  vaddpd ymm2, ymm0, ymm1
  vsubpd ymm2, ymm2, ymm1
  vmulpd ymm2, ymm2, ymm1
  vdivpd ymm2, ymm2, ymm1
  vfmadd132ps ymm4, ymm2, ymm2
  vfmadd213pd ymm2, ymm0, ymm1
  vfmadd132ss xmm4, xmm2, xmm2
  vfmadd132sd xmm2, xmm0, xmm1
  vfmsub231sd xmm2, xmm0, xmm1
  vfnmadd231sd xmm2, xmm0, xmm1
  vfnmsub231sd xmm2, xmm0, xmm1

  vxorps xmm0, xmm0, xmm0
  vzeroupper
  vzeroall
  xor edi, edi
  mov eax, 60
  syscall

fail:
  mov edi, 1
  mov eax, 60
  syscall

.align 32
float_a:
  .float 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0
float_b:
  .float 8.0, 7.0, 6.0, 5.0, 4.0, 3.0, 2.0, 1.0
double_a:
  .double 1.0, 2.0, 3.0, 4.0
double_b:
  .double 4.0, 3.0, 2.0, 1.0
data_a:
  .long 1, 2, 3, 4, 5, 6, 7, 8
data_b:
  .long 8, 7, 6, 5, 4, 3, 2, 1
data_or:
  .long 9, 7, 7, 5, 5, 7, 7, 9
shuffle_mask:
  .byte 15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0
  .byte 15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0
scalar_d:
  .long 42
scalar_f:
  .float 42.0
scalar_b:
  .byte 42
.align 8
scalar_q:
  .quad 42
.align 32
vector128:
  .long 1, 2, 3, 4
.align 32
bytes16:
  .byte -1, 2, -3, 4, -5, 6, -7, 8, -9, 10, -11, 12, -13, 14, -15, 16
words8:
  .short -1, 2, -3, 4, -5, 6, -7, 8
dwords4:
  .long -1, 2, -3, 4
.align 32
perm_idx:
  .long 0, 1, 2, 3, 4, 5, 6, 7

.data
.align 32
mask_store:
  .zero 32
