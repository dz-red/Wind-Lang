// SPDX-License-Identifier: GPL-3.0-only
.text
.globl _start
_start:
    call wind_oop_example
    xorl %edi, %edi
    cmpl $42, %eax
    setne %dil
    movl $60, %eax
    syscall
    ud2

.bss
.balign 64
.globl wind_example_storage
wind_example_storage:
    .skip 256

.section .note.GNU-stack,"",@progbits
