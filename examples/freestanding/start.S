.text
.globl _start
.type _start,@function
_start:
    cld
    andq $-16, %rsp
    pushq $14
    pushq $7
    movl $1, %edi
    movl $2, %esi
    movl $3, %edx
    movl $4, %ecx
    movl $5, %r8d
    movl $6, %r9d
    call wind_sum8
    addq $16, %rsp
    cmpl $42, %eax
    jne .Lfail

    call wind_demo
    cmpl $42, %eax
    jne .Lfail

    movl $1, %eax
    movl $1, %edi
    leaq .Lmessage(%rip), %rsi
    movl $(.Lmessage_end - .Lmessage), %edx
    syscall
    movl $(.Lmessage_end - .Lmessage), %edx
    cmpq %rdx, %rax
    jne .Lfail
    xorl %edi, %edi
    jmp .Lexit
.Lfail:
    movl $1, %edi
.Lexit:
    movl $60, %eax
    syscall
    ud2
.size _start, .-_start

.globl platform_store
.type platform_store,@function
platform_store:
    movl %edi, %eax
    addl %esi, %eax
    addl %edx, %eax
    addl %ecx, %eax
    addl %r8d, %eax
    addl %r9d, %eax
    movq 8(%rsp), %r10
    addl (%r10), %eax
    movq 16(%rsp), %r10
    movl %eax, (%r10)
    ret
.size platform_store, .-platform_store

.section .rodata
.Lmessage:
    .ascii "Wind Freestanding: 42\n"
.Lmessage_end:

.section .note.GNU-stack,"",@progbits
