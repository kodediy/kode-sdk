/* SPDX-License-Identifier: GPL-3.0-or-later */
// A Pong of shapes on a stage half the glass's size, drawn twice as large. The pad's up and down
// move the left bat and the right one follows the ball. A finger on a bat's half serves the ball.

const uint32_t STAGE_W = 205;            // The stage's width, in its pixels.
const uint32_t STAGE_H = 251;            // Its height.
const float MIDDLE_X = STAGE_W / 2.0f;   // The centre line's x, and the width of each bat's half.
const float BAT_W = 4;                   // A bat's width.
const float BAT_H = 28;                  // A bat's height.
const float LEFT_X = 10;                 // The left bat's left edge.
const float RIGHT_X = STAGE_W - LEFT_X - BAT_W;  // The right bat's left edge.
const float BAT_TOP = 30;                // A bat's highest top edge, clear of the glass's round corners.
const float BAT_BOTTOM = STAGE_H - BAT_TOP - BAT_H;  // Its lowest top edge.
const float BAT_SPEED = 120;             // How fast the pad moves the left bat, in pixels a second.
const float FOLLOW_SPEED = 70;           // How fast the right bat follows the ball: slow enough to miss.
const float BALL_R = 3;                  // The ball's radius; its position is its centre.
const float BALL_VX = 110;               // The ball's speed across, in pixels a second.
const float BALL_VY = 50;                // Its speed down at a serve.
const float SPIN = 80;                   // The speed down a bat gives the ball at its very end.
const float SCORE_LEFT_X = 78;           // Where the left score starts.
const float SCORE_RIGHT_X = 118;         // Where the right score starts.
const float SCORE_Y = 12;                // The scores' top.
const float STEP_MAX = 0.05;             // The longest step the ball takes, so it never passes a bat.

KodeShape batLeft;    // The pad's bat.
KodeShape batRight;   // The bat that follows the ball.
KodeShape ball;       // The ball.
KodeLabel scoreLeft;  // The left bat's points.
KodeLabel scoreRight; // The right bat's points.

float leftY = (STAGE_H - BAT_H) / 2.0f;  // The left bat's top edge.
float rightY = leftY;                    // The right bat's top edge.
float ballX = MIDDLE_X;                  // The ball's centre.
float ballY = STAGE_H / 2.0f;
float ballVX = 0;                        // Its speed, in pixels a second.
float ballVY = 0;
int pointsLeft = 0;
int pointsRight = 0;
bool waiting = true;                     // The ball waits in the middle for a serve.
bool serveDown = true;                   // The next serve goes down; each serve turns it.

// A listener runs in the board's listener task, beside loop(): what the two share is a plain flag.
volatile bool serveFromLeft = false;
volatile bool serveFromRight = false;

void onLeftHalf(const KodeEvent *e) {
  serveFromLeft = true;
}

void onRightHalf(const KodeEvent *e) {
  serveFromRight = true;
}

// One bat's half of the field: a rectangle that draws nothing, in front of the rest, so a finger
// landing on it reaches it first.
void addHalf(float x, KodeListener onTouched) {
  KodeShape half = Kode.screen.addRect(MIDDLE_X, STAGE_H, KODE_WHITE);
  half.setPosition(x, 0);
  half.setOpacity(0);
  half.setLayer(1);
  half.onTouched(onTouched);
}

void waitForServe() {
  ballX = MIDDLE_X;
  ballY = STAGE_H / 2.0f;
  ballVX = 0;
  ballVY = 0;
  waiting = true;
}

// Send the ball back off a bat when it reaches it, faster down the further from the bat's middle.
void hit(float batX, float batY, bool toRight) {
  bool level = ballY >= batY - BALL_R && ballY <= batY + BAT_H + BALL_R;
  bool reached;
  if (toRight) {
    reached = ballVX < 0 && ballX - BALL_R <= batX + BAT_W && ballX - BALL_R >= batX;
  } else {
    reached = ballVX > 0 && ballX + BALL_R >= batX && ballX + BALL_R <= batX + BAT_W;
  }
  if (level && reached) {
    ballVX = -ballVX;
    ballVY = SPIN * (ballY - (batY + BAT_H / 2)) / (BAT_H / 2);
  }
}

void moveBall(float seconds) {
  ballX += ballVX * seconds;
  ballY += ballVY * seconds;
  if (ballY < BALL_R) {
    ballY = BALL_R;
    ballVY = -ballVY;
  } else if (ballY > STAGE_H - BALL_R) {
    ballY = STAGE_H - BALL_R;
    ballVY = -ballVY;
  }
  hit(LEFT_X, leftY, true);
  hit(RIGHT_X, rightY, false);
  if (ballX + BALL_R < 0) {
    pointsRight++;
    scoreRight.setText("%d", pointsRight);
    waitForServe();
  } else if (ballX - BALL_R > STAGE_W) {
    pointsLeft++;
    scoreLeft.setText("%d", pointsLeft);
    waitForServe();
  }
}

void setup() {
  KodeScreen screen = Kode.screen.make();
  Kode.screen.setStageSize(STAGE_W, STAGE_H);

  KodeShape line = Kode.screen.addLine(0, STAGE_H, KODE_WARM_GREY);
  line.setPosition(MIDDLE_X, 0);

  batLeft = Kode.screen.addRect(BAT_W, BAT_H, KODE_LIGHT_GREY);
  batRight = Kode.screen.addRect(BAT_W, BAT_H, KODE_LIGHT_GREY);
  ball = Kode.screen.addCircle(BALL_R, KODE_YELLOW);

  scoreLeft = Kode.screen.addLabel("0");
  scoreRight = Kode.screen.addLabel("0");
  scoreLeft.setPosition(SCORE_LEFT_X, SCORE_Y);
  scoreRight.setPosition(SCORE_RIGHT_X, SCORE_Y);

  addHalf(0, onLeftHalf);
  addHalf(MIDDLE_X, onRightHalf);

  screen.show();
}

void loop() {
  float seconds = min(Kode.screen.waitFrame(), STEP_MAX);  // The time since the frame before.
  KodeButtons pad = Kode.button.readAll();

  if (pad.up) {
    leftY -= BAT_SPEED * seconds;
  }
  if (pad.down) {
    leftY += BAT_SPEED * seconds;
  }
  leftY = constrain(leftY, BAT_TOP, BAT_BOTTOM);
  float follow = constrain(ballY - (rightY + BAT_H / 2), -FOLLOW_SPEED * seconds, FOLLOW_SPEED * seconds);
  rightY = constrain(rightY + follow, BAT_TOP, BAT_BOTTOM);

  // A touch serves the waiting ball away from that half's bat; a touch in play does nothing.
  bool fromLeft = serveFromLeft;
  bool fromRight = serveFromRight;
  serveFromLeft = false;
  serveFromRight = false;
  if (waiting && (fromLeft || fromRight)) {
    ballVX = BALL_VX;
    if (!fromLeft) {
      ballVX = -BALL_VX;
    }
    ballVY = BALL_VY;
    if (!serveDown) {
      ballVY = -BALL_VY;
    }
    serveDown = !serveDown;
    waiting = false;
  }
  if (!waiting) {
    moveBall(seconds);
  }

  batLeft.setPosition(LEFT_X, leftY);
  batRight.setPosition(RIGHT_X, rightY);
  ball.setPosition(ballX, ballY);
}
