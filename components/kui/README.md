kui
===

The UI kit of the Kode Dot, in C on LVGL 9.6: design tokens, shared styles, fonts, line glyphs, six components and Kody's player. One folder per module.

`text/` lays a text in lines with no font: where it breaks, where it is cut with dots, where each line sits and which bytes a mark covers, fed a width per character. Its `kui_text` writes a text into one A8 mask, or two for a mark in a second colour, in any of the kit's faces (body, name, title, caption, the 40 px display face and the 64, 80 and 160 px number faces, the 64 px one falling back to the title face), from the faces' own plain bitmaps: the only LVGL it calls is the faces'. It also hands out a kit glyph image's A8 pixels.

`core/` holds the critical battery notice's words and glyph in `kui_notice.h`, with no LVGL: kscreen's notice, drawn in LVGL on the kit's sheet, and kode_screen's, drawn as nodes, both read them.

`drag/` holds the touch maths. Its `kui_scroll` scrolls one axis between two ends with no LVGL: it follows a finger, throws, and springs back from past an end, as LVGL's scroller does.

Depends on: LVGL, kbsp, kdefs, khal, klog

License: the code is GPL-3.0-or-later, like the rest of the SDK. The Outfit and DM Sans fonts are under the SIL Open Font License 1.1 (fonts/assets/OFL-Outfit.txt, fonts/assets/OFL-DMSans.txt). Kody is Kode's own character.

Docs: https://docs.kode.diy/sdk/kui
