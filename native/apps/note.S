/* run note.app NAME TEXT. The initial RCX points at the command tail. */
.text
.globl _start
_start:
    xorl %edx, %edx
name_loop:
    movb (%rcx,%rdx), %al
    testb %al, %al
    jz have_name
    cmpb $32, %al
    je have_name
    incq %rdx
    jmp name_loop
have_name:
    testq %rdx, %rdx
    jz usage
    leaq (%rcx,%rdx), %r8
skip_space:
    cmpb $32, (%r8)
    jne text_start
    incq %r8
    jmp skip_space
text_start:
    cmpb $0, (%r8)
    je usage                     /* An omitted argument must not erase a note. */
    xorl %r9d, %r9d
text_loop:
    cmpb $0, (%r8,%r9)
    je save
    incq %r9
    jmp text_loop
save:
    cmpq $2, %r9
    jne save_text
    cmpw $0x2222, (%r8)          /* An explicit "" creates an empty note. */
    jne save_text
    xorl %r9d, %r9d
save_text:
    movl $2, %eax
    int $0x80
    testq %rax, %rax
    jnz error
    leaq saved(%rip), %rcx
    movl $(error_msg-saved), %edx
    xorl %ebx, %ebx
    jmp report
usage:
    leaq usage_msg(%rip), %rcx
    movl $(end_msg-usage_msg), %edx
    movl $2, %ebx
    jmp report
error:
    leaq error_msg(%rip), %rcx
    movl $(usage_msg-error_msg), %edx
    movl $1, %ebx
report:
    movl $1, %eax
    int $0x80
    movl %ebx, %ecx
    xorl %eax, %eax
    int $0x80
    ud2
saved: .ascii "Saved in /home"
error_msg: .ascii "Save not confirmed. Check disk, filename and free slots."
usage_msg: .ascii "Usage: run note.app NAME TEXT"
end_msg:
