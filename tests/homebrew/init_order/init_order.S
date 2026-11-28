# Checks the order of constructors and destructors against real linker output. Expected output:
#   library constructor     (the library is a dependency: it initializes first)
#   program constructor
#   main
#   program destructor      (reverse order)
#   library destructor
    .macro print label, length
    sub $8, %rsp
    mov $1, %edi
    lea \label(%rip), %rsi
    mov $\length, %edx
    call zenith_write@PLT
    add $8, %rsp
    .endm

    .section .rodata
constructor_message:
    .ascii "program constructor\n"
    .set constructor_length, . - constructor_message
main_message:
    .ascii "main\n"
    .set main_length, . - main_message
destructor_message:
    .ascii "program destructor\n"
    .set destructor_length, . - destructor_message

    .text
    .globl _start
_start:
    sub $8, %rsp
    print main_message, main_length
    call zenith_ctor_demo@PLT
    xor %edi, %edi
    call zenith_exit@PLT

    .type constructor, @function
constructor:
    print constructor_message, constructor_length
    ret

    .type destructor, @function
destructor:
    print destructor_message, destructor_length
    ret

    .section .init_array, "aw"
    .quad constructor
    .section .fini_array, "aw"
    .quad destructor
