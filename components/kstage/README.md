kstage
======

The stage of the graphics engine, in pure C over blocks of PSRAM: its textures, its nodes, the walk that hands what it draws, and the loops that bake masks and turned pictures. No LVGL, no ESP-IDF and no Active Object, so the host suite runs all of it.

Textures. A texture table belongs to its caller (`kstage_tex.h`). It holds blocks of pixels, RGB565, BGRA8888 or A8 for a label's mask, each under the file's path as the app gave it, so two nodes that show one file share one texture. A texture is freed with its last reference. The table never opens a file, and a texture with no key is never shared. BGRA8888 is memory blue, green, red, alpha, the order the P4's pixel accelerator reads with no swap: neither of its two input swaps, nor both, reads red, green, blue, alpha. A decoded PNG (red, green, blue, alpha) is turned into it once, in place, by `kstage_tex_from_rgba()`.

Pixel loops. `kstage_px.h` marks a filled ellipse (a circle when its radii are equal) and a line one pixel wide in an A8 mask, a pixel marked when its centre lies inside the shape, and `kstage_px_turn()` draws a texture stretched by a scale on each of its own axes, mirrored, then turned by any angle and fitted to a landing, into a block that holds the landing or a part of it. These loops bake the textures a frame of accelerator passes draws; the file builds at -O2 whatever the app is built for.

Held pixels. A label draws a mask its owner holds (`kstage_node_set_mask()`), as a canvas draws pixels its owner holds: the stage keeps the reference, not the coverage, and neither costs a texture of the table. A label holds a texture or a mask, never both. Every mask given raises the label's mask generation, the same one given again included, so what a consumer keeps of a drawn mask is keyed by it. A canvas's pixels are RGB565 or BGRA8888 (`kstage_canvas_t`'s `fmt`), so a picture is a canvas over the pixels its buffer already holds.

The walk. `kstage_item.h` hands what a stage draws, back to front, one draw item at a time: the background's colour and texture, then every shown node with its box in whole pixels (its own size times its scale across and its scale down, then turned), cut to the stage, and the source pixels that show. A label with a held mask is a texture item that names no texture and carries the mask's view and generation; a texture's and a canvas's item carry their format. It decides the order, what shows and the clipping for a frame of accelerator passes, which is built from its items.

A group may clip (`kstage_node_set_clip()`): its size (`kstage_node_set_size()`) from its position on the stage, unscaled, is a box every node under it is cut to. Clips nest; an item cut to nothing is left out of the walk, so a list's rows outside its view cost nothing to draw. A stage drawn over another paints no background (`kstage_set_bg_shown()`): the walk then hands neither the background's colour nor its texture.

A rectangle takes a radius as a circle does (`kstage_node_set_radius()`): its item carries it scaled by the smaller scale and clamped to half the shorter side of where it lands, 0 for a plain fill, and `kstage_px_rrect_mask()` writes a rounded rectangle's coverage, each corner a quarter of the circle the ellipse loop marks with that radius.

The hit. `kstage_hit()` (`kstage_item.h`) finds the front-most node the walk draws in the whole pixel that holds a stage point, a node at opacity 0 included where the walk would draw it (an invisible touch area); a line, like a group, is never found. `kstage_fit()` places a stage's picture on the glass and `kstage_to_stage()` (`kstage_fit.h`) brings a glass pixel back to that point through a smaller stage's fit. A node that takes no touch (`kstage_node_set_touch()`), such as a widget's words over its button, is passed over to what lies under it, and a point outside a clipping group finds none of its children. A finger landing on a node is found this way.

Depends on: kdefs, khal
