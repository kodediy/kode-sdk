# kstage: the stage of the graphics engine - its textures, its nodes, the walk
# that turns them into draw items, the pixel loops that bake masks and turned
# pictures, the hit test, the fit on the glass, and a game's bodies, sparks
# and shake -
# pure C over blocks of PSRAM, with
# no LVGL, no ESP-IDF and no Active Object, so the host suite runs all of it.
#
# kdefs is public because the headers speak kode_status_t. khal is private:
# every pixel block is khal_alloc_psram()'s, and khal_free() gives it back.
idf_component_register(
    SRCS "src/kstage_num.c" "src/kstage_tex.c" "src/kstage_px.c"
         "src/kstage_node.c" "src/kstage_item.c" "src/kstage_fit.c"
         "src/kstage_body.c" "src/kstage_spark.c"
    INCLUDE_DIRS "include"
    REQUIRES kdefs
    PRIV_REQUIRES khal
)

# The pixel loops at -O2, whatever the firmware is optimised for: an app
# builds at -Og by default and kodeOS at -Os, and these loops bake the
# textures a frame draws. The option comes after the project's own, and the
# last -O wins.
set_source_files_properties("src/kstage_px.c" PROPERTIES COMPILE_OPTIONS "-O2")
