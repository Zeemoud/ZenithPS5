# A shared library with a constructor and a destructor (.init_array / .fini_array), which print by calling
# the function zenith_write of the host. zenith_ctor_demo does nothing: it exists so that a program can call
# into the library.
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
    .ascii "library constructor\n"
    .set constructor_length, . - constructor_message
destructor_message:
    .ascii "library destructor\n"
    .set destructor_length, . - destructor_message

    .text
    .type constructor, @function
constructor:
    print constructor_message, constructor_length
    ret

    .type destructor, @function
destructor:
    print destructor_message, destructor_length
    ret

    .globl zenith_ctor_demo
    .type zenith_ctor_demo, @function
zenith_ctor_demo:
    ret

    .section .init_array, "aw"
    .quad constructor
    .section .fini_array, "aw"
    .quad destructor
