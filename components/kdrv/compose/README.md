kdrv/compose
============

The P4's pixel accelerator (PPA): fill, copy (scaled, turned, mirrored) and blend, RGB565 at one opacity, RGBA8888 by each pixel's alpha and A8 in one colour. A frame is a list of passes into one destination, checked whole before any runs (`kdrv_compose_frame.h`, arithmetic in every build). AO_Display's thread only; a renderer asks through kscreen.

Docs: https://docs.kode.diy/sdk/kdrv/compose
