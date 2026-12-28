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
/* Crossworld's portal, a loop: 48 kHz, 16 bits, stereo (runtime_crossworld.c) */
.balign 16
.globl crossworld_portal
.globl crossworld_portal_end
crossworld_portal:
#if __has_include("portal.pcm")
.incbin "portal.pcm"
#else
#warning "src/portal.pcm is not here: Crossworld's portals have no sound in this build"
#endif
crossworld_portal_end:
.balign 16
#ifndef _WIN32
.section .note.GNU-stack,"",@progbits
#endif
