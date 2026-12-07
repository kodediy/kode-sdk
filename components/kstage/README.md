kstage
======

The stage of the graphics engine, in pure C over blocks of PSRAM: the textures it draws from and the loops that draw them into an RGB565 picture. No LVGL, no ESP-IDF and no Active Object, so the host suite runs all of it.

Textures. A texture table belongs to its caller (`kstage_tex.h`). It holds blocks of pixels, RGB565, BGRA8888 or A8 for a label's mask, each under the file's path as the app gave it, so two nodes that show one file share one texture. A texture is freed with its last reference. The table never opens a file, and a texture with no key is never shared. BGRA8888 is memory blue, green, red, alpha, the order the P4's pixel accelerator reads with no swap: neither of its two input swaps, nor both, reads red, green, blue, alpha. A decoded PNG (red, green, blue, alpha) is turned into it once, in place, by `kstage_tex_from_rgba()`.

Pixel loops. `kstage_px.h` draws into an RGB565 picture through a clip rectangle: a filled box, a filled ellipse (a circle when its radii are equal) and a line in one colour with an opacity, and a blit that copies an RGB565 source, blends a BGRA8888 one by its alpha or an A8 mask in one colour, scaled nearest neighbour into a box in 16.16, mirrored and turned by quarter turns. Every write is clipped to the picture. The same ellipse and line mark an A8 mask, and `kstage_px_turn()` draws a texture stretched by a scale on each of its own axes, mirrored, then turned by any angle and fitted to a landing, into a block that holds the landing or a part of it. The file builds at -O2 whatever the app is built for.

The walk. `kstage_item.h` hands what a stage draws, back to front, one draw item at a time: the background's colour and texture, then every shown node with its box in whole pixels (its own size times its scale across and its scale down, then turned), cut to the stage, and the source pixels that show. It decides the order, what shows and the clipping for every consumer: the compositor (`kstage_compose.h`) draws the items with the pixel loops, and a frame of accelerator passes is built from the same items.

The hit. `kstage_hit()` finds the front-most shown node whose box holds a stage point, in the same order; `kstage_to_stage()` brings a glass pixel back to that point through a smaller stage's fit. A finger landing on a node is found this way.

Depends on: kdefs, khal
