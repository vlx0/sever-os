/* x86-64 entry points. C calls use the Microsoft x64 ABI used by UEFI. */
.text
.globl kernel_main
kernel_main:
    cli
    cld
    leaq stack_top(%rip), %rsp
    lgdt gdt_pointer(%rip)
    pushq $8
    leaq kernel_segments(%rip), %rax
    pushq %rax
    lretq
kernel_segments:
    movw $16, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    subq $32, %rsp
    callq kernel_run
1:  cli
    hlt
    jmp 1b

/* KPTI trampoline: the only kernel code mapped in user page tables. Entry
   from CPL3 saves the user CR3 and switches to the kernel CR3; exit switches
   back to the user CR3 before iretq. */
.section .tramp,"xr"
.p2align 12
.globl trampoline_code_start
trampoline_code_start:
.macro gate number
vector\number:
    /* These exceptions already have a CPU-supplied error word. */
    .if !(\number == 8 || (\number >= 10 && \number <= 14) || \number == 17 || \number == 21 || \number == 29 || \number == 30)
        pushq $0
    .endif
    pushq $\number
    jmp interrupt_entry
.endm
.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,255
    gate \n
.endr
    gate 256   /* Unexpected vector outside the installed PIC range */
.globl user_call_gate
user_call_gate:
    pushq $0
    pushq $128
    jmp interrupt_entry

interrupt_entry:
    cld
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %rbx
    movq %rsp, %rcx
    movq %rsp, %rbx
    andq $-16, %rsp
    subq $32, %rsp
    movq %cr3, %rax
    cmpq trampoline_kernel_cr3(%rip), %rax
    je 1f
    movq %rax, trampoline_user_cr3(%rip)
    movq trampoline_kernel_cr3(%rip), %rax
    movq %rax, %cr3
1:  callq interrupt_dispatch
    movq %rbx, %rsp
    testq $3, 88(%rsp)
    jz 2f
    movq trampoline_user_cr3(%rip), %rax
    movq %rax, %cr3
2:  popq %rbx
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdx
    popq %rcx
    popq %rax
    addq $16, %rsp
    iretq

/* Switch between the foreground timer handler and the clock worker with IF
   clear. Volatile registers of the interrupted code are already on its stack. */
.globl switch_stack
switch_stack:
    pushq %rbp
    pushq %rbx
    pushq %rsi
    pushq %rdi
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rcx)
    movq %rdx, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rdi
    popq %rsi
    popq %rbx
    popq %rbp
    retq

.globl clock_entry
clock_entry:
    subq $32, %rsp
    callq clock_worker
2:  cli
    hlt
    jmp 2b

/* The console is the sole foreground owner. It returns from this call when
   its user program exits, faults, or is cancelled. */
.globl enter_program
enter_program:
    pushfq
    cli
    pushq %rbx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, console_rsp(%rip)
    movq %cr3, %rax
    movq %rax, console_cr3(%rip)
    movq %cr4, %rax
    movq %rax, console_cr4(%rip)
    btrq $7, %rax                 /* Flush any firmware global translations. */
    btrq $16, %rax                /* No user FS/GS base interface in ABI 1. */
    movq %rax, %cr4
    movq %cr0, %rax
    movq %rax, console_cr0(%rip)
    orq $8, %rax                  /* ABI 1 uses general registers only. */
    movq %rax, %cr0
    movq trampoline_console_rsp(%rip), %rsp
    pushq $0x23
    pushq %r8
    pushq $0x202
    pushq $0x1b
    pushq %rdx
    movw $0x23, %ax
    movw %ax, %ds
    movw %ax, %es
    movq %rcx, trampoline_user_cr3(%rip)
    movq %rcx, %cr3
    xorl %eax, %eax
    xorl %ebx, %ebx
    movq %r9, %rcx                /* Read-only-by-convention command tail on user stack */
    xorl %edx, %edx
    xorl %ebp, %ebp
    xorl %esi, %esi
    xorl %edi, %edi
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    xorl %r10d, %r10d
    xorl %r11d, %r11d
    xorl %r12d, %r12d
    xorl %r13d, %r13d
    xorl %r14d, %r14d
    xorl %r15d, %r15d
    iretq

/* First entry into a windowed user process. switch_stack restores RDI with
   the user base and RSI with the command tail pointer. */
.globl process_start
process_start:
    movq %cr4, %rax
    btrq $7, %rax
    btrq $16, %rax
    movq %rax, %cr4
    movq %cr0, %rax
    orq $8, %rax
    movq %rax, %cr0
    subq $8, %rsp
    callq security_random
    addq $8, %rsp
    andq $0xf0, %rax
    leaq 12288(%rdi), %rcx
    subq %rax, %rcx
    pushq $0x23
    pushq %rcx
    pushq $0x202
    pushq $0x1b
    pushq %rdi
    movw $0x23, %ax
    movw %ax, %ds
    movw %ax, %es
    movq %rsi, %rcx
    xorl %eax, %eax
    xorl %ebx, %ebx
    xorl %edx, %edx
    xorl %ebp, %ebp
    xorl %esi, %esi
    xorl %edi, %edi
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    xorl %r10d, %r10d
    xorl %r11d, %r11d
    xorl %r12d, %r12d
    xorl %r13d, %r13d
    xorl %r14d, %r14d
    xorl %r15d, %r15d
    movq trampoline_user_cr3(%rip), %rax
    movq %rax, %cr3
    xorl %eax, %eax
    iretq
.p2align 12
.globl trampoline_code_end
trampoline_code_end:

.section .rdata,"dr"
.p2align 3
.globl interrupt_vectors
interrupt_vectors:
.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,255
    .quad vector\n
.endr
    .quad vector256
.data
.p2align 3
.globl gdt
gdt:
    .quad 0, 0x00af9b000000ffff, 0x00cf93000000ffff
    .quad 0x00affb000000ffff, 0x00cff3000000ffff
.globl tss_descriptor
tss_descriptor:
    .quad 0, 0
.globl gdt_end
gdt_end:
gdt_pointer:
    .short gdt_pointer-gdt-1
    .quad gdt

.section .trampd,"dw"
.p2align 12
.globl trampoline_data_start
trampoline_data_start:
.globl trampoline_kernel_cr3
trampoline_kernel_cr3: .quad 0
.globl trampoline_user_cr3
trampoline_user_cr3: .quad 0
.globl trampoline_console_rsp
trampoline_console_rsp: .quad 0
.p2align 12
.globl trampoline_data_end
trampoline_data_end:

.bss
.p2align 4
    .space 32768
stack_top:

.text
.globl leave_program
leave_program:
    cli
    cld
    movq console_cr3(%rip), %rax
    movq %rax, %cr3
    movq console_cr4(%rip), %rax
    movq %rax, %cr4
    movq console_cr0(%rip), %rax
    movq %rax, %cr0
    movw $16, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movq console_rsp(%rip), %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    movl %ecx, %eax
    popfq
    retq

.section .sig,"dr"
.p2align 4
.globl kernel_signature
kernel_signature:
    .ascii "SEVERKERNELSIG\0\0"
    .space 64, 0

.bss
.p2align 3
console_rsp: .space 8
console_cr3: .space 8
console_cr4: .space 8
console_cr0: .space 8
