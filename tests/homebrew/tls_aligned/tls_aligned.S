# Thread-local variables with alignment: a byte, then a variable aligned to 64 and zero-initialized data aligned to 32,
# so the segment is aligned to 64 and its size is not a multiple of it. The linker decides where each variable sits
# below the thread pointer; our block must match, for the values and for the alignment.
    .set BRIDGE_WRITE, 0x100000
    .set BRIDGE_EXIT,  0x100010

    .section .rodata
success_message:
    .ascii "aligned TLS works\n"
    .set success_length, . - success_message
failure_message:
    .ascii "aligned TLS failed\n"
    .set failure_length, . - failure_message

    .section .tdata, "awT", @progbits
small_value:
    .byte 7
    .balign 64
big_value:
    .quad 0x0102030405060708

    .section .tbss, "awT", @nobits
    .balign 32
padding:
    .zero 40

    .text
    .globl _start
_start:
    sub $8, %rsp
    cmpb $7, %fs:small_value@tpoff
    jne failure
    movabs $0x0102030405060708, %rax
    cmp %fs:big_value@tpoff, %rax
    jne failure
    mov %fs:0, %rax                         # the variable itself is aligned to 64 in memory
    lea big_value@tpoff(%rax), %rcx
    test $63, %cl
    jnz failure
    lea padding@tpoff(%rax), %rcx           # and the zero-initialized one to 32
    test $31, %cl
    jnz failure
    cmpq $0, %fs:padding@tpoff
    jne failure
    cmpq $0, %fs:padding@tpoff + 32
    jne failure

    mov $1, %edi
    lea success_message(%rip), %rsi
    mov $success_length, %edx
    mov $BRIDGE_WRITE, %eax
    call *%rax
    xor %edi, %edi
    mov $BRIDGE_EXIT, %eax
    call *%rax

failure:
    mov $2, %edi
    lea failure_message(%rip), %rsi
    mov $failure_length, %edx
    mov $BRIDGE_WRITE, %eax
    call *%rax
    mov $1, %edi
    mov $BRIDGE_EXIT, %eax
    call *%rax
