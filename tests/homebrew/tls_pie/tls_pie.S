# Thread-local storage of a position-independent program (-static-pie), through the local-exec model: the linker bakes the offsets of the
# variables (%fs:variable@tpoff, negative: below the thread pointer) into the code, so this checks our layout of the
# block against what a real linker computed. A call into the host (the bridge) happens between two reads: the guest's
# FS register must be put back after it.
    .set BRIDGE_WRITE, 0x100000
    .set BRIDGE_EXIT,  0x100010

    .section .rodata
first_message:
    .ascii "PIE TLS "
    .set first_length, . - first_message
success_message:
    .ascii "works\n"
    .set success_length, . - success_message
failure_message:
    .ascii "TLS failed\n"
    .set failure_length, . - failure_message

    .section .tdata, "awT", @progbits
    .balign 8
initialized_value:
    .quad 40

    .section .tbss, "awT", @nobits
    .balign 8
zero_value:
    .zero 8

    .text
    .globl _start
_start:
    sub $8, %rsp
    mov %fs:0, %rbx                         # the thread pointer, kept across the host call (callee-saved)
    cmp %fs:0x10, %rbx                      # the TCB points at itself in both places
    jne failure
    cmpq $40, %fs:initialized_value@tpoff   # .tdata is copied
    jne failure
    cmpq $0, %fs:zero_value@tpoff           # .tbss starts at zero
    jne failure
    movq $2, %fs:zero_value@tpoff
    mov %fs:initialized_value@tpoff, %rax
    add %rax, %fs:zero_value@tpoff          # 2 + 40

    mov $1, %edi                            # a call into the host: it runs with its own FS
    lea first_message(%rip), %rsi
    mov $first_length, %edx
    mov $BRIDGE_WRITE, %eax
    call *%rax

    cmp %fs:0, %rbx                         # the guest's FS is back
    jne failure
    cmpq $42, %fs:zero_value@tpoff          # and so are its variables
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
