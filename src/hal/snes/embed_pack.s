; SPDX-License-Identifier: BSD-2-Clause OR MIT
; Embeds a pack in a SNES image; the build puts pack.bmpk into the include path.

	.section .rodata.bm_embedded_pack,"a",@progbits
	.globl	bm_embedded_pack
bm_embedded_pack:
	.incbin	"pack.bmpk"
	.globl	bm_embedded_pack_end
bm_embedded_pack_end:
