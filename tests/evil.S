/* Security test applications: each variant attempts one forbidden action.
   The kernel must stop the program and keep running. */
.text
.globl _start
_start:
#ifdef EVIL_WRITE_CODE
    leaq _start(%rip), %rax
    movb $0x90, (%rax)      /* write to read-only code page -> #PF */
    ud2
#elif defined(EVIL_EXEC_STACK)
    leaq 0(%rsp), %rax
    movb $0xc3, (%rax)      /* ret opcode on the stack */
    jmp *%rax               /* execute NX stack page -> #PF */
    ud2
#elif defined(EVIL_KERNEL_READ)
    movq 0x100000, %rax     /* supervisor-only kernel memory -> #PF */
    ud2
#elif defined(EVIL_PORT)
    inb $0x60, %al          /* I/O port from CPL3 -> #GP */
    ud2
#elif defined(EVIL_CLI)
    cli                     /* privileged instruction -> #GP */
    ud2
#elif defined(EVIL_SYSCALL)
    syscall                 /* EFER.SCE=0 -> #UD */
    ud2
#elif defined(EVIL_SYSOP)
    movl $10, %eax          /* sleep/event is not in the console allowlist */
    int $0x80
    cmpq $-1, %rax
    jne 1f
    xorl %eax, %eax
    xorl %ecx, %ecx
    int $0x80
1:  movl $1, %ecx
    xorl %eax, %eax
    int $0x80
#elif defined(EVIL_BADPTR)
    movl $1, %eax
    movq $0x100000, %rcx    /* kernel pointer passed to print */
    movl $16, %edx
    int $0x80
    cmpq $-1, %rax
    jne 1f
    xorl %eax, %eax
    xorl %ecx, %ecx
    int $0x80
1:  movl $1, %ecx
    xorl %eax, %eax
    int $0x80
#elif defined(EVIL_BADARGS)
    leaq _start(%rip), %rcx
    movl $4, %edx
    leaq _start(%rip), %r8
    movl $100000, %r9d      /* note content longer than the kernel buffer */
    movl $2, %eax
    int $0x80
    cmpq $-1, %rax
    jne 1f
    xorl %eax, %eax
    xorl %ecx, %ecx
    int $0x80
1:  movl $1, %ecx
    xorl %eax, %eax
    int $0x80
#elif defined(EVIL_BADLEN)
    leaq _start(%rip), %rcx /* valid code pointer */
    movl $1, %eax
    movl $1000, %edx        /* longer than the kernel text buffer */
    int $0x80
    cmpq $-1, %rax
    jne 1f
    xorl %eax, %eax
    xorl %ecx, %ecx
    int $0x80
1:  movl $1, %ecx
    xorl %eax, %eax
    int $0x80
#else
    ud2
#endif
