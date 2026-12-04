# kstage: the stage of the graphics engine - textures, the stage's nodes, the
# pixel loops and the compositor - pure C over blocks of PSRAM, with no LVGL,
# no ESP-IDF and no Active Object, so the host suite runs all of it.
#
# kdefs is public because the headers speak kode_status_t. khal is private:
# every pixel block is khal_alloc_psram()'s, and khal_free() gives it back.
idf_component_register(
    SRCS "src/kstage_tex.c"
    INCLUDE_DIRS "include"
    REQUIRES kdefs
    PRIV_REQUIRES khal
)
