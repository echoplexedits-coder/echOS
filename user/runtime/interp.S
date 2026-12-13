.text
.global _start
.type _start,@function
_start:
    mov %rsp,%rdi
    call link_program
    test %rax,%rax
    jz 1f
    xor %ebp,%ebp
    xor %edx,%edx
    jmp *%rax
1:
    mov $126,%edi
    call exit
.size _start,.-_start
.section .note.GNU-stack,"",@progbits
