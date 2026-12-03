kode_screen
===========

The screen of the standard layer: kode_screen_new(), its widgets, canvases and PNG files. The app never touches LVGL. The less a screen holds, the bigger it is drawn: one widget as big as the glass allows, two or three as big lines, four or more as rows.

Screens. A screen is built by the app and put on the glass. kode_screen_new() makes one and shows it; kode_screen_make() keeps it as a handle, up to KODE_SCREENS_MAX at once, and kode_screen_edit() chooses the one the next calls build, shown or not. kode_screen_show() puts a kept screen on the glass and kode_screen_remove() drops one that is not on it. A screen has a background, a colour or a picture (kode_screen_set_background(), kode_screen_set_background_image()).

Nodes. Every widget and every kept screen is a node, named by a handle. A node's properties are set by its handle: kode_node_set_visible(), kode_node_set_layer(), kode_node_remove(), and for a widget its value (kode_widget_set_value()), its text and its colour.

Placement. A widget stays in the layout until it is placed: kode_node_set_position(), kode_node_move() and kode_node_set_size() put it at glass pixels, as a float, within KODE_NODE_POSITION_MAX of the corner. The others are laid out as if it were not there, and a placed widget draws over the laid-out ones, ordered among the placed ones by its layer.

Signals. A node sends KODE_EVENT_NODE_PRESSED, KODE_EVENT_NODE_CHANGED or KODE_EVENT_NODE_SELECTED, a screen KODE_EVENT_SCREEN_SHOWN or KODE_EVENT_SCREEN_HIDDEN. kode_node_connect() calls a listener for one signal of one node, in the listener task; the connection goes with the node.

The frame. kode_screen_wait_frame() returns once per refresh, 59.4 a second, with the seconds since the frame before. The property changes an app makes between two waits reach the glass together, in the frame that follows.

Widgets. Text, value, button, switch, slider, progress bar, list (rows added with kode_widget_add_row(), up to KODE_LIST_ROWS_MAX), icon (a glyph by name), image, and the canvas an app draws on.

Depends on: kode

Docs: https://docs.kode.diy/sdk/kode
