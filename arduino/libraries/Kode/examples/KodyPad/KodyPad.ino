/* SPDX-License-Identifier: GPL-3.0-or-later */
// Kody on the stage: the pad's left and right slide him along the ground, mirrored when he goes
// left, and a label says where he is. His picture, kody.png, travels in the sketch's data folder
// with Upload; when it cannot be read, a yellow label stands where he would and says why.

const char *KODY_PATH = "data/kody.png";       // Kody's picture, from the sketch's data folder.
const float STAGE_W = 410;                     // The stage's width: the glass's.
const float KODY_SIZE = 96;                    // Kody's picture is this many pixels a side.
const float GROUND_Y = 360;                    // The ground's top edge.
const float GROUND_H = 30;                     // The ground's height.
const float KODY_Y = GROUND_Y - KODY_SIZE;     // Kody's top edge: he rests on the ground.
const float KODY_X_MAX = STAGE_W - KODY_SIZE;  // The furthest right his left edge goes.
const float SPEED = 160;                       // How fast he slides, in pixels a second.
const float WHERE_X = 150;                     // Where the line that says his position starts.
const float WHERE_Y = 90;                      // Its top.
const float MISSING_X = 40;                    // Where the reason his picture is missing starts.

KodeSprite kody;                         // Kody; tests false when his picture could not be read.
KodeLabel where;                         // Says where he stands.
float kodyX = (STAGE_W - KODY_SIZE) / 2; // His left edge: he starts in the middle.
bool facingLeft = false;                 // Whether he is mirrored.

void setup() {
  KodeScreen screen = Kode.screen.make();  // A screen with no header: the stage has the glass.

  KodeShape ground = Kode.screen.addRect(STAGE_W, GROUND_H, KODE_WARM_GREY);
  ground.setPosition(0, GROUND_Y);

  kody = Kode.screen.addSprite(KODY_PATH);
  if (kody) {
    kody.setPosition(kodyX, KODY_Y);
  } else {
    String why = Kode.error();  // Read first: the next call says its own.
    int cut = why.indexOf(": ");
    if (cut >= 0) {
      why = why.substring(0, cut + 1) + "\n" + why.substring(cut + 2);  // Two lines: a label does not wrap.
    }
    KodeLabel missing = Kode.screen.addLabel("");
    missing.setText(why);
    missing.setColor(KODE_YELLOW);
    missing.setPosition(MISSING_X, KODY_Y);
  }

  where = Kode.screen.addLabel("");
  where.setPosition(WHERE_X, WHERE_Y);

  screen.show();
}

void loop() {
  float seconds = Kode.screen.waitFrame();  // The time since the frame before.
  KodeButtons pad = Kode.button.readAll();

  float step = 0;
  if (pad.left) {
    step -= SPEED * seconds;
  }
  if (pad.right) {
    step += SPEED * seconds;
  }
  if (step < 0) {
    facingLeft = true;
  } else if (step > 0) {
    facingLeft = false;
  }

  kodyX = constrain(kodyX + step, 0, KODY_X_MAX);
  if (kody) {
    kody.setMirror(facingLeft, false);  // His picture looks right: mirrored across, he looks left.
    kody.setPosition(kodyX, KODY_Y);
  }
  where.setText("Kody at x %d", (int)kodyX);
}
