kode_screen
===========

The screen of the standard layer: kode_screen_new(), its widgets, canvases and PNG files. Every screen is drawn by the pixel accelerator; the app never touches LVGL. The less a screen holds, the bigger it is drawn: one widget as big as the glass allows, two or three as big lines, four or more as rows.

Screens. A screen is built by the app and put on the glass. kode_screen_new() makes one and shows it; kode_screen_make() keeps it as a handle, up to KODE_SCREENS_MAX at once, and kode_screen_edit() chooses the one the next calls build, shown or not. kode_screen_show() puts a kept screen on the glass and kode_screen_remove() drops one that is not on it. A screen has a background, a colour or a picture (kode_screen_set_background(), kode_screen_set_background_image()).

Nodes. Every widget and every kept screen is a node, named by a handle. A node's properties are set by its handle: kode_node_set_visible(), kode_node_set_layer(), kode_node_remove(), and for a widget its value (kode_widget_set_value()), its text and its colour.

Placement. A widget stays in the layout until it is placed: kode_node_set_position(), kode_node_move() and kode_node_set_size() put it at glass pixels, as a float, within KODE_NODE_POSITION_MAX of the corner. The others are laid out as if it were not there, and a placed widget draws over the laid-out ones, ordered among the placed ones by its layer.

The stage. Sprites (a PNG file, decoded in the caller's task, one texture per file however many sprites show it), rectangles, circles, lines, labels, canvases and groups stand on a screen's stage, under its widgets, drawn by the pixel accelerator: kode_screen_add_sprite(), kode_screen_add_rect(), kode_screen_add_circle(), kode_screen_add_line(), kode_screen_add_group(), up to KODE_STAGE_NODES_MAX on a screen. Positions are in stage pixels, as floats, through the same node calls as a widget's; a stage node also takes kode_node_set_parent(), kode_node_set_scale(), kode_node_set_mirror(), kode_node_set_turn(), kode_node_set_opacity() and, for a shape or a label, kode_node_set_color(). kode_screen_set_stage_size() gives a smaller stage, drawn scaled up to the glass. The screen's background colour is the stage's first layer, and its picture (kode_screen_set_background_image()) the stage's texture over it. Each call refuses at the call what the stage cannot draw. The accelerator's passes are CONFIG_KODE_COMPOSE, which this component's Kconfig selects, so an app that names kode_screen writes no line for them.

Labels. kode_screen_add_label() puts a text in the kit's body face on the stage, in the kit's text colour; kode_label_set_text() changes it, printf-style, formatted in the caller's task, and a text the label shows already posts nothing. A new-line starts a line; nothing wraps. The screen's Active Object writes the text into a coverage mask with the kit's text writer (kui_text), from the face's own bitmaps; a text of more than KUI_TEXT_LINES_MAX lines ends in dots on the last; the mask is a block of PSRAM the label holds itself, counted by none of the screens' 64 textures, that the accelerator tints; the old one is taken off and freed before the new one is set, and the last goes with the label or its screen. A label takes a colour, a scale, a turn by any angle, a mirror and an opacity. A text wider or taller than the accelerator reads (KDRV_COMPOSE_SIDE_MAX) is refused at the frame and the label keeps what it showed.

Stage canvases. kode_screen_add_stage_canvas() puts RGB565 pixels in PSRAM on the stage, 1 to 410 by 1 to 502. The kode_draw_*() calls take its handle as a widget canvas's, through the same rasteriser, and never wait for a frame. A canvas drawn on is copied into the next frame under the canvases' lock, once; one left alone costs no copy. Its pixels go with its node.

Signals. A node sends KODE_EVENT_NODE_PRESSED, KODE_EVENT_NODE_CHANGED or KODE_EVENT_NODE_SELECTED, a screen KODE_EVENT_SCREEN_SHOWN or KODE_EVENT_SCREEN_HIDDEN. kode_node_connect() calls a listener for one signal of one node, in the listener task; the connection goes with the node.

Touched. A stage node sends KODE_EVENT_NODE_TOUCHED, "node_touched", when a finger lands on it: the landing alone, to the front-most shown node whose box holds the point, brought back to stage pixels on a smaller stage. The event carries the point in its x and y, in glass pixels. A group sends none; its children do. A landing is tested once, and what it finds holds the finger until the lift: a dark glass takes it first and acts on nothing; then the critical battery notice and the compass page, which take every landing (a tap closes the notice); then a widget whose part takes a touch; then the stage. A button, a switch, a slider, a list, a value, a progress bar and a text shown as a number (named or not) take the landing, while a text shown as words, the title, an icon, a picture and a canvas widget let it through to the stage. A landing that reaches no node, inside a column of widgets taller than the glass, drags that column.

The frame. kode_screen_wait_frame() returns once per refresh, 59.4 a second, with the seconds since the frame before. The property changes an app makes between two waits reach the glass together, in the frame that follows.

Widgets. Text, value, button, switch, slider, progress bar, list (rows added with kode_widget_add_row(), up to KODE_LIST_ROWS_MAX), icon (a glyph by name), image, and the canvas an app draws on.

The frame builder. engine/ holds what turns a stage into the accelerator's passes (engine/include/kode_stage.h, engine/src/): it includes no header of src/ and not kode.h.

Depends on: kode

Docs: https://docs.kode.diy/sdk/kode
