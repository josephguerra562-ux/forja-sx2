// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (665): the shortcut's program inside Forja's own, so that it reaches the packaging step (build-package.ps1 takes it
// out by its mark and puts it in the shortcuts' template) without a file more in the workflow. FORJA_LANZADOR: its eboot.bin.
	.section .rodata.forja_lanzador, "a", @progbits
	.balign 16
	.globl g_forja_lanzador
g_forja_lanzador:
	.ascii "FORJA-LANZADOR-1"
	.quad 1f - 0f
	.quad 0
0:	.incbin FORJA_LANZADOR
1:	.balign 16
	.section .note.GNU-stack, "", @progbits
