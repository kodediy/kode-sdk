kstage
======

The stage of the graphics engine: sprites, shapes and labels composed into an RGB565 picture, in pure C over blocks of PSRAM. No LVGL, no ESP-IDF and no Active Object, so the host suite runs all of it.

Textures. A texture table belongs to its caller (`kstage_tex.h`). It holds blocks of pixels, RGB565, RGBA8888 as a decoded PNG leaves them, or A8 for a label's mask, each under the file's path as the app gave it, so two nodes that show one file share one texture. A texture is freed with its last reference. The table never opens a file, and a texture with no key is never shared.

Depends on: kdefs, khal

Docs: https://docs.kode.diy/sdk/kstage
