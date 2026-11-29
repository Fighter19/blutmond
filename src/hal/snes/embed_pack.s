; SPDX-License-Identifier: BSD-2-Clause OR MIT
; Embeds a pack in a SNES image; the build puts pack.bmpk into the include path. It goes into
; the ROM's data banks (snes-genld), from the start of a bank: the pack is larger than a bank,
; and the cooker keeps each chunk within one (profile snes).

	.section .bankdata.bm_embedded_pack,"a",@progbits
	.globl	bm_embedded_pack
bm_embedded_pack:
	.incbin	"pack.bmpk"
	.globl	bm_embedded_pack_end
bm_embedded_pack_end:
