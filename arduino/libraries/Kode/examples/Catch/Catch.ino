/* SPDX-License-Identifier: GPL-3.0-or-later */
// Kody runs left and right with the pad and catches the coins that fall.

KodeSprite kody;
KodeCrowd coins;
KodeLabel score;
KodeTimer nextCoin(0.8);  // Seconds between one coin and the next.
int points = 0;

void setup() {
  Kode.screen.show();
  kody = Kode.screen.addSprite("data/kody.png");
  kody.setPosition(160, 380);
  kody.moveWithPad(260, 0);  // Left and right only, in pixels a second.
  kody.stayOnScreen();
  coins = Kode.screen.addCrowd("data/coin.png", 10);  // Ten at most at once.
  score = Kode.screen.addLabel("0");
  score.setPosition(195, 40);
}

void loop() {
  if (nextCoin.passed()) {
    KodeSprite coin = coins.spawn(random(60, 310), 0);
    coin.setSpeed(0, 200);
  }

  KodeSprite caught = coins.touchedBy(kody);
  if (caught) {
    points++;
    score.setText("%d", points);
    Kode.screen.burst(caught.getX(), caught.getY(), KODE_YELLOW);
    Kode.haptic.play("click");
    caught.remove();
  }
}
