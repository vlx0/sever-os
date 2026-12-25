/* Test-only applications for cancellation and a deliberately unsupported instruction. */
.text
.globl _start
_start:
#ifdef FULL_PAGE_APP
    /* The message occupies the final bytes of a maximum-size executable.
       Copy it onto the user stack to exercise the second valid write source. */
    subq $16, %rsp
    leaq message(%rip), %rsi
    movq %rsp, %rdi
    movl $12, %ecx
    rep movsb
    movq %rsp, %rcx
    movl $12, %edx
    movl $1, %eax
    int $0x80
    movl $7, %ecx
    cmpq $12, %rax
    je 1f
    movl $1, %ecx
1:  xorl %eax, %eax
    int $0x80
    ud2
    .org 4096-12
message: .ascii "Sever starts"
#elif defined(WAIT_FOR_ESCAPE)
1:  pause
    jmp 1b
#else
    ud2
#endif
