#ifdef _WIN32
.section .rdata,"dr"
#else
.section .rodata
#endif
.balign 16
.globl blower_bank
blower_bank:
#if __has_include("bank.pcm")
.incbin "bank.pcm"
#else
#warning "src/bank.pcm is not here: the shop karts have no engine sounds of their own in this build"
.zero 23808000
#endif
#ifndef _WIN32
.section .note.GNU-stack,"",@progbits
#endif
