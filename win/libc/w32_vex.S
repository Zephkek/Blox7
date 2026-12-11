// ms_abi exception filter for the syscall sites published by w32_vex.cpp
    .text
    .globl vex_handler
    .hidden vex_handler
    .type vex_handler, @function
vex_handler:
    movq    (%rcx), %rax                // ExceptionRecord
    cmpl    $0xc000001d, (%rax)         // STATUS_ILLEGAL_INSTRUCTION?
    jne     .Lsearch

    movq    8(%rcx), %rdx               // ContextRecord
    movq    0xf8(%rdx), %r8             // Context.Rip
    movl    g_vex_site_count(%rip), %eax
    leaq    g_vex_site_addr(%rip), %r9
    xorl    %edx, %edx
.Lnext:
    cmpl    %eax, %edx
    jae     .Lsearch
    cmpq    (%r9,%rdx,8), %r8
    je      w32_vex_hit
    incl    %edx
    jmp     .Lnext

.Lsearch:
    xorl    %eax, %eax                  // EXCEPTION_CONTINUE_SEARCH
    ret

    .size vex_handler, . - vex_handler

    .data
    .globl g_vex_site_count
    .hidden g_vex_site_count
    .type g_vex_site_count, @object
    .size g_vex_site_count, 4
g_vex_site_count:
    .long 0

    .globl g_vex_site_addr
    .hidden g_vex_site_addr
    .type g_vex_site_addr, @object
    .size g_vex_site_addr, 512
g_vex_site_addr:
    .zero 512

    .section .note.GNU-stack,"",@progbits
