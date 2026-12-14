/* Minimal ARM EABI crt1 for uClibc 0.9.33.2 (MMU, non-PIC).
 * Equivalent to uClibc libc/sysdeps/linux/arm/crt1.S ARM path:
 *   __uClibc_main(main, argc, argv, _init=NULL, _fini=NULL, rtld_fini, stack_end)
 * For dynamically linked programs ld-uClibc runs DT_INIT_ARRAY of the
 * executable via _dl_app_init_array(), so _init/_fini are not needed. */
	.syntax unified
	.arm
	.text
	.globl	_start
	.type	_start,%function
_start:
	mov	fp, #0
	mov	lr, #0
	ldr	a2, [sp], #4		@ argc
	mov	a3, sp			@ argv
	str	a3, [sp, #-4]!		@ push stack_end
	str	a1, [sp, #-4]!		@ push rtld_fini
	mov	r4, #0
	str	r4, [sp, #-4]!		@ push app_fini = NULL
	ldr	a1, =main
	mov	a4, #0			@ app_init = NULL
	bl	__uClibc_main
	bl	abort
	.pool
	.size	_start, .-_start
	.section .note.GNU-stack,"",%progbits
