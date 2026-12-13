/* Same PIE runs with the Linux system linker and the echOS interpreter. */
.text
.global _start
_start:
    call module_pid@PLT
    mov %rax,%r12
    mov $39,%eax
    syscall
    cmp %rax,%r12
    jne failed
    test %rax,%rax
    jle failed
    /* Read our own ELF header through three independent paths.
     * argv[0] is an absolute path on both systems. */
    mov 8(%rsp),%rsi
    mov $-100,%rdi
    xor %edx,%edx
    mov $257,%eax
    syscall
    test %rax,%rax
    js failed
    mov %rax,%r12

    sub $16,%rsp
    mov %r12,%rdi
    mov %rsp,%rsi
    mov $4,%edx
    xor %r10d,%r10d
    mov $17,%eax
    syscall
    cmp $4,%rax
    jne failed
    cmpl $0x464c457f,(%rsp)
    jne failed

    xor %edi,%edi
    mov $4096,%esi
    mov $1,%edx
    mov $2,%r10d
    mov %r12,%r8
    xor %r9d,%r9d
    mov $9,%eax
    syscall
    test %rax,%rax
    js failed
    mov %rax,%r13

    /* Neither pread64 nor mmap may advance the descriptor. */
    mov %r12,%rdi
    lea 8(%rsp),%rsi
    mov $4,%edx
    xor %eax,%eax
    syscall
    cmp $4,%rax
    jne failed
    mov $3,%eax
    syscall
    test %rax,%rax
    jne failed
    mov 8(%rsp),%eax
    cmp (%rsp),%eax
    jne failed
    cmp (%r13),%eax
    jne failed
    mov %r13,%rdi
    mov $4096,%esi
    mov $11,%eax
    syscall
    test %rax,%rax
    jne failed
    add $16,%rsp

    mov $1,%eax
    mov $1,%edi
    lea message(%rip),%rsi
    mov $length,%edx
    syscall
    cmp $length,%rax
    jne failed
    xor %edi,%edi
    jmp finish
failed:
    mov $1,%edi
finish:
    mov $60,%eax
    syscall
.section .rodata
message: .ascii "Linux PIE: shared function, pread64 and private mmap passed\n"
.set length,.-message
.section .note.GNU-stack,"",@progbits
