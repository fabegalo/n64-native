# SPDX-License-Identifier: BSD-3-Clause
# Freestanding VR4300 payload. Enter at _start after loading .text in RDRAM.
.set noreorder
.set noat
.text
.globl _start
.type _start,@function
_start:
    lui     $s0, 0xa010
    ori     $s1, $zero, 320
    ori     $s2, $zero, 240
    addu    $a0, $s0, $zero
    jal     fill
    addu    $a1, $s2, $zero
    lui     $t0, 0xa440
    lui     $t1, 0x0010
    sw      $t1, 4($t0)
    sw      $s1, 8($t0)
    ori     $t2, $zero, 2
    sw      $t2, 0($t0)
    break   0
.size _start, .-_start

# Unreachable data must never be compiled.
.word 0xffffffff, 0xfeedbeef, 0xdeadbeef
.type fill,@function
fill:
    addu    $v0, $zero, $zero
row:
    addu    $t3, $s1, $zero
pixel:
    srl     $t4, $t3, 2
    andi    $t4, $t4, 31
    sll     $t4, $t4, 11
    andi    $t5, $a1, 31
    sll     $t5, $t5, 6
    or      $t4, $t4, $t5
    ori     $t4, $t4, 0x1f
    sh      $t4, 0($a0)
    addiu   $t3, $t3, -1
    addiu   $v0, $v0, 1
    bne     $t3, $zero, pixel
    addiu   $a0, $a0, 2
    addiu   $a1, $a1, -1
    bne     $a1, $zero, row
    nop
    jr      $ra
    lhu     $v1, -2($a0)
.size fill, .-fill
