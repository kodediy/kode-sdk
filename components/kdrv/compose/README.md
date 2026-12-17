kdrv/compose
============

The P4's pixel accelerator (PPA): fill, copy (scaled, turned, mirrored) and blend, RGB565 at one opacity, BGRA8888 (memory blue, green, red, alpha: the order the accelerator reads with no swap) by each pixel's alpha and A8 in one colour. A frame is a list of passes into one destination and up to eight scratch pictures of its asker's, each pass naming the one it writes, so a sprite scaled into a scratch picture is blended by its alpha in the same frame; it is checked whole before any runs (`kdrv_compose_frame.h`, arithmetic in every build). AO_Display's thread only; its clients are kscreen and kode_screen's glass, which compose through it.

A frame block is 56,736 bytes of PSRAM (1,088 passes of 52 bytes and a header, pinned by a static assert in `kdrv_compose.c`). Its asker holds one: kscreen's renderer, kode_screen's glass, and AO_Display's own row test while it runs.

The accelerator does not end a copy whose last unit holds exactly its FIFO's 1,536 bits and is not its only unit: ESP-IDF v6.1 bypasses the units' order only below that, and the copy's wait never returns. Such a copy runs as two passes that write the same pixels, the second cut where a source pixel lands on a whole output pixel (`kdrv_compose_pieces()`, arithmetic in every build); a block under 32 source pixels a side with no such pixel is cut anyway, its second piece at most one source pixel off.

Docs: https://docs.kode.diy/sdk/kdrv/compose
