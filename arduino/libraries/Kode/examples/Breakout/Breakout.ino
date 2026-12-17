/* SPDX-License-Identifier: GPL-3.0-or-later */
// A paddle, a ball and a wall of bricks. The pad moves the paddle.

const char *colours[4] = {"data/brick_red.png", "data/brick_orange.png", "data/brick_yellow.png", "data/brick_green.png"};
KodeSprite paddle;
KodeSprite ball;
KodeCrowd rows[4];  // A crowd is copies of one picture: one crowd a colour.
int bricksLeft = 0;

void serve() {
  ball.setPosition(195, 300);
  ball.setSpeed(120, 240);  // Right and down, in pixels a second.
}

void buildWall() {
  for (int row = 0; row < 4; row++) {
    for (int column = 0; column < 5; column++) {
      KodeSprite brick = rows[row].spawn(50 + column * 62, 100 + row * 30);
      brick.setFrames(1, 2);  // Whole on top, cracked below: show the whole one.
    }
  }
  bricksLeft = 20;
}

void setup() {
  Kode.screen.show();
  Kode.screen.setBackgroundImage("data/city.png");
  paddle = Kode.screen.addSprite("data/paddle_blue.png");
  paddle.setPosition(160, 430);
  paddle.moveWithPad(320, 0);  // Left and right only.
  paddle.stayOnScreen();
  ball = Kode.screen.addSprite("data/ball_white.png");
  ball.bounceOnEdges();
  for (int row = 0; row < 4; row++) {
    rows[row] = Kode.screen.addCrowd(colours[row], 5);
  }
  buildWall();
  serve();
}

void loop() {
  ball.bounceOff(paddle);

  for (int row = 0; row < 4; row++) {
    KodeSprite brick = ball.bounceOff(rows[row]);
    if (brick) {
      Kode.screen.burst(brick);
      Kode.haptic.play("click");
      brick.remove();
      bricksLeft--;
    }
  }
  if (bricksLeft == 0) {
    buildWall();
  }

  if (ball.getY() > paddle.getY()) {  // Below the paddle's top edge: missed.
    serve();
  }
}
