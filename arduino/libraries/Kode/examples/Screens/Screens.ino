/* SPDX-License-Identifier: GPL-3.0-or-later */
// Two screens, each built once and kept, and a button on each that goes to the other.

const uint32_t LOOK_EVERY_MS = 20;  // How often the buttons are looked at.

KodeScreen home;     // The first screen.
KodeScreen other;    // The second screen.
KodeWidget toOther;  // The button on the first screen.
KodeWidget toHome;   // The button on the second.

void setup() {
  home = Kode.screen.make("Home");  // Built, not shown: what is added next goes to it.
  Kode.screen.addText("This is the first screen");
  toOther = Kode.screen.addButton("Next");

  other = Kode.screen.make("Other");
  Kode.screen.addText("This is the second screen");
  toHome = Kode.screen.addButton("Back");

  home.show();  // Put the first one on the glass.
}

void loop() {
  if (toOther.wasPressed()) {
    other.show();  // The first screen stays kept, as it was left.
  }
  if (toHome.wasPressed()) {
    home.show();
  }
  delay(LOOK_EVERY_MS);
}
