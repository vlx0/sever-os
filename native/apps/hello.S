/* Sever application ABI 1, x86-64. Position-independent, general registers.
   INT 0x80: RAX=1 prints one ASCII line (RCX=address, RDX=length);
   RAX=0 exits with the low byte of RCX. */
.text
.globl _start
_start:
    leaq message(%rip), %rcx
    movl $(end_message-message), %edx
    movl $1, %eax
    int $0x80
    cmpq $(end_message-message), %rax
    jne failed
    xorl %ecx, %ecx
    jmp done
failed:
    movl $1, %ecx
done:
    xorl %eax, %eax
    int $0x80
    ud2
message: .ascii "Hello from Sever"
end_message:
