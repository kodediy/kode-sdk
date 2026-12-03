/* SPDX-License-Identifier: GPL-3.0-or-later */
// Listeners connected to a screen and to two of its widgets: the slider and the button tell the
// sketch when they change, instead of the sketch asking. loop() moves a bar once a frame.

const int32_t LEVEL_MAX = 100;         // The slider's and the bar's highest value.
const float FILL_PER_SECOND = 10;      // How much of the bar fills in a second.

KodeWidget status;           // What the last signal said.
KodeWidget bar;              // Fills while the screen is shown.
volatile bool restart = false;  // Set by the button's listener, read by loop().
float fill = 0;              // How far the bar is, from 0 to LEVEL_MAX.

// A listener runs in the board's listener task, beside loop(): what the two share is a plain flag.
void onSlider(const KodeEvent *e) {
  status.setText("Slider: %d", (int)e->value);
}

void onRestart(const KodeEvent *e) {
  restart = true;
  status.setText("Restarted");
}

void onShown(const KodeEvent *e) {
  Kode.printf("The screen is on the glass");
}

void setup() {
  KodeScreen screen = Kode.screen.make("Signals");
  status = Kode.screen.addText("Touch something");
  KodeWidget slider = Kode.screen.addSlider("Level", 0, LEVEL_MAX, 0);
  bar = Kode.screen.addProgress("Fill", 0, LEVEL_MAX);
  KodeWidget again = Kode.screen.addButton("Restart");

  slider.onChanged(onSlider);  // Each signal is a method of the node that sends it.
  again.onPressed(onRestart);
  screen.onShown(onShown);

  screen.show();
}

void loop() {
  float seconds = Kode.screen.waitFrame();  // The time since the frame before.
  if (restart) {
    restart = false;
    fill = 0;
  }
  fill += FILL_PER_SECOND * seconds;
  if (fill > LEVEL_MAX) {
    fill = 0;
  }
  bar.setValue((int32_t)fill);
}
