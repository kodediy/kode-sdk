/* SPDX-License-Identifier: GPL-3.0-or-later */
// A bat, a ball and a wall of bricks. The pad moves the bat.
// A circle's position is its middle.

KodeShape bat;
KodeShape ball;
KodeCrowd bricks;
int bricksLeft = 0;

void serve() {
  ball.setPosition(205, 300);
  ball.setSpeed(120, 240);  // Right and down, in pixels a second.
}

void buildWall() {
  for (int row = 0; row < 4; row++) {
    for (int column = 0; column < 5; column++) {
      bricks.spawn(55 + column * 62, 90 + row * 30);
    }
  }
  bricksLeft = 20;
}

void setup() {
  Kode.screen.show();

  bat = Kode.screen.addRect(90, 14, KODE_WHITE);
  bat.setPosition(160, 430);
  bat.moveWithPad(320, 0);  // Left and right only.
  bat.stayOnScreen();

  ball = Kode.screen.addCircle(9, KODE_YELLOW);
  ball.bounceOnEdges();

  bricks = Kode.screen.addCrowd("data/brick.png", 20);
  buildWall();
  serve();
}

void loop() {
  ball.bounceOff(bat);

  KodeSprite brick = ball.bounceOff(bricks);
  if (brick) {
    Kode.screen.burst(brick);
    Kode.haptic.play("click");
    brick.remove();
    bricksLeft--;
    if (bricksLeft == 0) {
      buildWall();
    }
  }

  if (ball.getY() > bat.getY()) {  // Below the bat's top edge: missed.
    serve();
  }
}
