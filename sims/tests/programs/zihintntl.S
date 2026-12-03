// Checks translated Zihintntl loads and dirty-data preservation.
// SPDX-License-Identifier: Apache-2.0
.option norvc
#include "pmp.h"

.macro prime_conflict_set
  // Exercise the resident alongside other lines at the same page offset.
  ld t0, 0(s0)
  li t2, 0x1000
  mv t1, t3
  ld t0, 0(t1)
  add t1, t1, t2
  ld t0, 0(t1)
  add t1, t1, t2
  ld t0, 0(t1)
  fence rw, rw
.endm

.section .text
.globl _start
_start:
  la t0, trap
  csrw mtvec, t0
  allow_test_memory
  li s11, 2
  // M-mode executes the test, while MPRV selects S-mode Sv39 data accesses.
  // Identity mapping covers control data; a separate virtual gigapage aliases
  // the tested physical RAM. Bypassing translation would hit unmapped memory.
  la t0, root_page_table
  srli t0, t0, 12
  li t1, 8
  slli t1, t1, 60
  or t0, t0, t1
  csrw satp, t0
  sfence.vma
  // MPP may already be M; clear both bits before selecting S for MPRV.
  li t0, 0x1800
  csrc mstatus, t0
  li t0, 0x20800
  csrs mstatus, t0
  la s0, resident
  la s1, stream
  la t3, conflict0
  li t0, 0x40000000
  sub s0, s0, t0
  sub s1, s1, t0
  sub t3, t3, t0
  li s2, 0x123456789abcdef0
  la s7, begin_signature

  la s6, hint_functions
  li s10, 4
  csrr t0, misa
  andi t0, t0, 4
  beqz t0, 3f
  li s10, 8
3:
  sd s10, 8(s7)
  li s11, 16
hint_loop:
  ld a3, 0(s6)
  // Establish authoritative dirty data before exercising each encoding.
  sd s2, 0(s0)
  fence rw, rw
  prime_conflict_set
  mv a0, s1
  jalr a3
  li t0, 0x8877665544332211
  bne a2, t0, fail
  // Both reads must return the same value regardless of cache allocation.
  jalr a3
  li t0, 0x8877665544332211
  bne a2, t0, fail
  ld a2, 0(s0)
  bne a2, s2, fail
  addi s6, s6, 8
  addi s11, s11, 1
  addi s10, s10, -1
  bnez s10, hint_loop

  // Exercise a hinted FP load through the same translated LSU when D is available.
  csrr t0, misa
  andi t0, t0, 8
  beqz t0, finish
  li s11, 32
  li t0, 0x6000
  csrs mstatus, t0
  .word 0x00500033 // ntl.all
  .word 0x0004b007 // fld f0, 0(s1)
  .word 0xe2000553 // fmv.x.d a0, f0
  li t0, 0x8877665544332211
  bne a0, t0, fail
  li t0, 1
  sd t0, 56(s7)
finish:
  li t0, 0x123456789abcdef0
  sd t0, 0(s7)
  fence rw, rw
  li a0, 1
  j exit
trap:
  li t0, 0x20000
  csrc mstatus, t0
  la t3, begin_signature
  csrr t0, mcause
  sd t0, 40(t3)
  csrr t0, mepc
  sd t0, 48(t3)
  csrr t0, mtval
  sd t0, 56(t3)
  li s11, 63
fail:
  slli a0, s11, 1
  ori a0, a0, 1
exit:
  li t0, 0x20000
  csrc mstatus, t0
  la t0, tohost
  sd a0, 0(t0)
6:
  j 6b

// Keep each hint adjacent to the load it modifies.
.macro hinted_load name, encoding, compressed=0
  .balign 4
\name:
  .if \compressed
    .hword \encoding
  .else
    .word \encoding
  .endif
  ld a2, 0(a0)
  ret
.endm
hinted_load ntl_p1, 0x00200033
hinted_load ntl_pall, 0x00300033
hinted_load ntl_s1, 0x00400033
hinted_load ntl_all, 0x00500033
hinted_load ntl_cp1, 0x900a, 1
hinted_load ntl_cpall, 0x900e, 1
hinted_load ntl_cs1, 0x9012, 1
hinted_load ntl_call, 0x9016, 1

.section .rodata
.balign 64
hint_functions:
  .dword ntl_p1, ntl_pall, ntl_s1, ntl_all
  .dword ntl_cp1, ntl_cpall, ntl_cs1, ntl_call

.section .page_table,"aw",@progbits
.balign 4096
root_page_table:
  .dword 0, 0x200000cf, 0x200000cf
  .zero 509 * 8
.section .resident,"aw",@progbits
resident:
  .dword 0
.section .stream,"aw",@progbits
stream:
  .dword 0x8877665544332211
.section .conflict,"aw",@progbits
.balign 4096
conflict0:
  .dword 0x0101010101010101
.balign 4096
conflict1:
  .dword 0x0202020202020202
.balign 4096
conflict2:
  .dword 0x0303030303030303
.section .signature,"aw",@progbits
.globl begin_signature, end_signature
begin_signature:
  .zero 64
end_signature:
.section .tohost,"aw",@progbits
.globl tohost, fromhost
tohost:
  .dword 0
fromhost:
  .dword 0
