/* SPDX-License-Identifier: GPL-3.0-or-later */
// Kody walks left and right with the pad and catches the coins that fall.

KodeSprite kody;
KodeCrowd coins;
KodeLabel score;
KodeTimer nextCoin(0.8);  // Seconds between one coin and the next.
int points = 0;

void setup() {
  Kode.screen.show();
  Kode.screen.setBackgroundImage("data/sky_day.png");
  kody = Kode.screen.addSprite("data/kody_walk.png");
  kody.setFrames(4, 2);  // The sheet holds 4 by 2 pictures of Kody walking.
  kody.animate(10);      // Ten pictures a second.
  kody.setPosition(143, 340);
  kody.moveWithPad(260, 0);  // Left and right only, in pixels a second.
  kody.stayOnScreen();
  coins = Kode.screen.addCrowd("data/coin.png", 10);  // Ten at most at once.
  coins.setFrames(2, 4);  // Every coin turning, in 8 pictures.
  coins.animate(12);
  score = Kode.screen.addLabel("0");
  score.setScale(2, 2);
  score.setCentre(205, 50);  // Stays in the middle as the number grows.
}

void loop() {
  if (nextCoin.passed()) {
    KodeSprite coin = coins.spawn(random(60, 310), -46);  // Just above the top.
    coin.setSpeed(0, 200);
  }

  KodeSprite caught = coins.touchedBy(kody);
  if (caught) {
    points++;
    score.setText("%d", points);
    Kode.screen.burst(caught);
    Kode.haptic.play("click");
    caught.remove();
  }
}
