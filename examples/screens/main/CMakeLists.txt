# kode_screen carries the screen calls of kode.h; an app that draws names it,
# and it brings the display, the UI kit and LVGL with it.
idf_component_register(
    SRCS "screens_main.c"
    INCLUDE_DIRS "."
    REQUIRES kode kode_screen
)
