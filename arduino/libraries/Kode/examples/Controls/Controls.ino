/* SPDX-License-Identifier: GPL-3.0-or-later */
// A slider, a switch, a progress bar and a list, each put where the sketch says. The bar follows the slider.

const float LEFT = 35;               // The left edge of every control, in pixels from the glass's left edge.
const float CONTROL_W = 340;         // Their width.
const float CONTROL_H = 64;          // Their height.
const float SLIDER_Y = 80;           // The top edge of the slider.
const float SWITCH_Y = 160;          // The switch's.
const float PROGRESS_Y = 240;        // The progress bar's.
const float LIST_Y = 320;            // The list's.
const int32_t LEVEL_MAX = 100;       // The slider's and the bar's highest value.
const int32_t LEVEL_START = 30;      // The slider's first value.

KodeWidget slider;    // A level a finger drags.
KodeWidget progress;  // How far the slider is.
int32_t shown = -1;   // The value the bar shows.

void place(KodeWidget control, float y) {
  control.setPosition(LEFT, y);
  control.setSize(CONTROL_W, CONTROL_H);
}

void setup() {
  KodeScreen controls = Kode.screen.make();  // No title, so the whole glass is ours.

  slider = Kode.screen.addSlider("Level", 0, LEVEL_MAX, LEVEL_START);
  place(slider, SLIDER_Y);

  KodeWidget lamp = Kode.screen.addSwitch("Lamp", false);
  place(lamp, SWITCH_Y);

  progress = Kode.screen.addProgress("Charge", 0, LEVEL_MAX);
  place(progress, PROGRESS_Y);

  KodeWidget list = Kode.screen.addList();
  list.addRow("Low");
  list.addRow("Medium");
  list.addRow("High");
  place(list, LIST_Y);

  controls.show();  // A made screen is not on the glass until it is shown.
}

void loop() {
  Kode.screen.waitFrame();  // Once a frame: what is set here reaches the glass together.
  int32_t level = slider.getValue();
  if (level != shown) {
    progress.setValue(level);
    shown = level;
  }
}
