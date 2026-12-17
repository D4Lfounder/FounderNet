    .text
    .globl target_rip
# int target_rip(int x): starts with a RIP-relative load, like a lib checking its "initialized" flag
target_rip:
    mov g_flag(%rip), %eax
    test %eax, %eax
    je 1f
    lea 100(%rdi), %eax
    ret
1:  mov $-1, %eax
    ret
    .globl target_jcc
# starts with a short conditional jump inside the patched range
target_jcc:
    test %edi, %edi
    jz 2f
    lea 1(%rdi), %eax
    ret
2:  mov $42, %eax
    ret
    .data
    .globl g_flag
g_flag: .long 1
