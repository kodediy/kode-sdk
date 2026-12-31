# kode_screen: the standard layer's screen calls (kode_screen_new() and the rest,
# declared in kode.h). An app that draws names it; kode does not.
#
# Two halves. kode_widget.c, kode_canvas.c, kode_png.c, kode_compass.c,
# kode_stage_app.c and kode_stage_nodes.c run in the app's tasks: they post,
# draw, read PNG files, guide the compass and keep the stage's nodes.
# kode_screen.c runs on the standard layer's Active Object: it keeps the
# screens the requests describe and draws each frame through the glass.
# kode_look.c holds what is decided about a screen's look. They meet kode
# through kode_internal.h, the table the Active Object takes, the post it
# offers and the call prologue. No file here calls LVGL.
#
# engine/ is the frame builder and the glass: kode_stage.c a screen's stage,
# kode_stage_frame.c its frame of accelerator passes, kode_glass_rule.c the
# glass's decisions and kode_glass.c its calls into AO_Display and the panel,
# with no header of src/ or kode.h. engine/include holds their two headers;
# engine/src keeps kode_stage_int.h for the builder's two sources.
# src/kode_wstage.c is the widget stage: a kept screen's widgets as stage
# nodes. src/kode_system_stage.c is the system stage: the critical battery
# notice and the compass card as nodes over an app's screen; src/kode_card.c
# holds the cards' words, buttons and drawings.
# src/kode_press.c is the touch: one hit test over the system stage, the
# widgets and the app's stage, and one press per contact.
#
# kode is public because an app that names this component writes against
# kode.h. kui is private: the faces, glyphs and tokens the stages draw with.
idf_component_register(
    SRCS "src/kode_widget.c" "src/kode_canvas.c" "src/kode_png.c" "src/kode_compass.c" "src/kode_look.c"
         "engine/src/kode_stage.c" "engine/src/kode_stage_frame.c" "engine/src/kode_glass_rule.c"
         "engine/src/kode_glass.c" "src/kode_wstage.c" "src/kode_stage_screen.c"
         "src/kode_stage_app.c" "src/kode_stage_nodes.c" "src/kode_system_stage.c" "src/kode_card.c"
         "src/kode_press.c" "src/kode_screen.c"
    PRIV_INCLUDE_DIRS "src" "engine/include"
    REQUIRES kode
    PRIV_REQUIRES kstage kui kbsp kdrv kaos khal klog kqp
)

# kode_internal.h compiles only where this is defined: here, privately.
target_compile_definitions(${COMPONENT_LIB} PRIVATE KODE_INTERNAL_ALLOWED)
