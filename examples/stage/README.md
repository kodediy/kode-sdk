stage
=====

Two screens drawn on the stage, with the stage's calls alone. The bottom button goes from one to the other. Each pass of the loop waits for the frame once with `kode_screen_wait_frame()` and scales every move by the seconds it answers.

**Kody on the pad.** A stage the glass's size. Kody is a sprite (`kode_screen_add_sprite()`) standing on a rectangle for the ground (`kode_screen_add_rect()`); the pad's left and right slide him (`kode_node_set_position()`), mirrored when he goes left (`kode_node_set_mirror()`), and a label (`kode_screen_add_label()`, `kode_label_set_text()`) says where he stands. His picture, `kody.png`, travels in the project's `data/` folder with the app, and the code opens it as `data/kody.png`. When the sprite is refused, a yellow label (`kode_node_set_color()`) stands where he would and says why, from `kode_error()`; the ground, the label and the pad keep working.

**Pong of shapes.** A stage half the glass's size (`kode_screen_set_stage_size()`), drawn twice as large: two rectangles for the bats, a circle for the ball (`kode_screen_add_circle()`), a centre line (`kode_screen_add_line()`) and a label for each score. The pad's up and down move the left bat; the right one follows the ball. The ball bounces by arithmetic on positions. Each bat's half of the field is a rectangle of opacity 0 (`kode_node_set_opacity()`) in front of the rest (`kode_node_set_layer()`), and a finger landing on it (`kode_node_connect()` with `KODE_EVENT_NODE_TOUCHED`) serves the waiting ball away from that bat.

Docs: https://docs.kode.diy/sdk/kode
