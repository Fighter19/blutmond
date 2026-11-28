class Rink extends Attachment;

// The skating minigame's game on the frozen pond (docs/plans/skating.md), the pond room's
// attachment (frozen_pond.tmx: attach). The engine moves the skater on the ice, bounces them off
// the edge, the rocks and the flags, counts the gates passed and draws the flags (skate.c); it
// does what this says (skate_mode) and tells how many gates were passed (skate_gates). This is
// the rest:
//
// - at the start: A starts (3, 2, 1, Go!), B leaves; the best time so far below;
// - the run: the clock runs from Go! to the last gate; Select starts again;
// - the result: the time, the best, a medal (gold under GOLD, silver under SILVER, else
//   bronze), "A new best!"; A skates again, B leaves. Finishing turns on the story flag
//   PondSkated;
// - leaving: a teleport to the riverside, standing on its path;
// - on screen: the gates passed and the clock at the top right, the boxes of the start, the
//   countdown and the result (the texts translated by lang/*.bmlang).
//
// The best time is a `save` variable: a room's attachment keeps it (in the save game).

const int GOLD = 1200;        // frames: a gold medal under 20 seconds
const int SILVER = 1680;      // silver under 28
const int STEP = 40;          // frames each number of the countdown shows
const int RESULT = 40;        // frames from the last gate to the result
const int SNOW = 24;          // a little snow over the pond (more would whiten the ice)

// (A class has 8 variables: what goes together is in one. In this order: tests/test_skate.c
// reads them.)
var int Phase;                // 1 at the start, 2 counting down, 3 skating, 4 the result, 5 leaving
var int Clock;                // frames of the countdown, then of the run
var save int Best;            // the best run's frames; 0: none yet
var int Result;               // the medal (1 gold, 2 silver, 3 bronze), and 4 more for a new best
var int Passed;               // gates passed (as the engine counts them)
var int Box;                  // the box shown: 0 none, 1 the start's, 2 the countdown's, 3 the result's
var int Keys;                 // held now: A 1, B 2, Select 4; and 8 times those pressed this frame

defaultproperties {
  start_state = Ready;
}

event attached() {
  Keys = 7;                   // (a button held as the room is entered is no press)
}

// Whether the button (A 1, B 2, Select 4) was pressed this frame.
function bool pressed(int button) {
  return Keys / 8 / button % 2 == 1;
}

event tick() {
  set_snow(SNOW);
  var int now = 0;
  if held(#Jump) { now += 1; }
  if held(#Attack) { now += 2; }
  if held(#Use) { now += 4; }
  var int was = Keys % 8;
  var int down = 0;
  if now % 2 == 1 && was % 2 == 0 { down += 1; }
  if now / 2 % 2 == 1 && was / 2 % 2 == 0 { down += 2; }
  if now / 4 == 1 && was / 4 == 0 { down += 4; }
  Keys = now + 8 * down;
  if Phase == 2 || Phase == 3 { Clock += 1; }
  // A gate passed: heard (the last one with a fanfare).
  var int gates = skate_gates(false);
  if gates > Passed {
    if gates == skate_gates(true) { play_sound(#fanfare); }
    else { play_sound(#pickup); }
  }
  Passed = gates;
  // (A cleared layer: all of it again.)
  if ui_cleared() {
    corner();
    show_box();
  }
  numbers();
}

// --- On screen ---------------------------------------------------------------------------------

// A time: seconds and tenths ("12.4"), its seconds from `col` (three cells).
function time_at(int col, int row, int frames) {
  ui_number(col, row, frames / 60, 3);
  ui_label(col + 3, row, ".");
  ui_number(col + 4, row, frames % 60 / 6, 1);
}

// The box at the top right: the gates passed and the clock.
function corner() {
  ui_frame(18, 0, 12, 4);
  ui_label(19, 1, "Gates");
  ui_label(19, 2, "Time");
  ui_show(true);
}

// Its numbers (a few cells: each frame).
function numbers() {
  var int all = skate_gates(true);
  if all >= 10 {
    ui_number(23, 1, Passed, 2);
    ui_label(25, 1, "/");
    ui_number(26, 1, all, 2);
  } else {
    ui_number(26, 1, Passed, 1);
    ui_label(27, 1, "/");
    ui_number(28, 1, all, 1);
  }
  if Phase == 3 || Phase == 4 { time_at(24, 2, Clock); }
  else { time_at(24, 2, 0); }
}

// The box of the phase (Box), the last one gone.
function show_box() {
  ui_clear(2, 4, 26, 13);
  if Box == 1 {
    ui_frame(2, 14, 26, 3);
    ui_label(4, 15, "A: start  B: leave");
    if Best != 0 {
      ui_frame(2, 11, 26, 3);
      ui_label(4, 12, "Best");
      time_at(21, 12, Best);
    }
  } else if Box == 2 {
    // 3, 2, 1 (by the countdown's clock), then Go!
    ui_frame(9, 7, 12, 3);
    var int step = (Clock + STEP / 2) / STEP;
    if Phase == 2 && step < 3 { ui_number(14, 8, 3 - step, 1); }
    else { ui_label(11, 8, "Go!"); }
  } else if Box == 3 {
    ui_frame(2, 4, 26, 10);
    ui_label(4, 5, "Finished!");
    ui_label(4, 7, "Time");
    time_at(21, 7, Clock);
    ui_label(4, 8, "Best");
    time_at(21, 8, Best);
    if Result % 4 == 1 { ui_label(4, 9, "Gold"); }
    else if Result % 4 == 2 { ui_label(4, 9, "Silver"); }
    else { ui_label(4, 9, "Bronze"); }
    if Result >= 4 { ui_label(10, 9, "A new best!"); }
    ui_label(4, 11, "A: again  B: leave");
  }
}

function box(int which) {
  Box = which;
  show_box();
}

// --- The game ----------------------------------------------------------------------------------

// At the start, standing: A starts, B leaves.
state Ready {
begin:
  Phase = 1;
  skate_mode(0);
  Clock = 0;
  box(1);
  wait_until(pressed(1) || pressed(2));
  if pressed(2) { gotostate Leaving; }
  gotostate Countdown;
}

// 3, 2, 1, Go! (from the start).
state Countdown {
begin:
  Phase = 2;
  skate_mode(0);
  Clock = 0;
  while Clock < 3 * STEP - STEP / 2 {
    play_sound(#hook);
    box(2);
    sleep(STEP);
  }
  Phase = 3;
  Clock = 0;
  play_sound(#pickup);
  box(2);
  gotostate Run;
}

// The run: through the gates; Select starts again. (Go! shows a moment into it.)
state Run {
begin:
  Phase = 3;
  skate_mode(1);
  while skate_gates(false) < skate_gates(true) {
    if pressed(4) { gotostate Ready; }
    if Clock == STEP { box(0); }
    sleep(1);
  }
  gotostate Done;
}

// Through the last gate: gliding out; the result after a moment. A skates again, B leaves.
state Done {
begin:
  Phase = 4;
  skate_mode(2);
  Result = 3;
  if Clock < SILVER { Result = 2; }
  if Clock < GOLD { Result = 1; }
  if Best != 0 && Clock < Best { Result += 4; }
  if Best == 0 || Clock < Best { Best = Clock; }
  set_flag(#PondSkated, true);   // (the story hears of it)
  box(0);
  sleep(RESULT);
  box(3);
  wait_until(pressed(1) || pressed(2));
  if pressed(2) { gotostate Leaving; }
  gotostate Countdown;
}

// To the riverside, standing on its path.
state Leaving {
begin:
  Phase = 5;
  skate_mode(3);
  box(0);
  if !teleport(#riverside, 240, 128) { gotostate Ready; }
}
