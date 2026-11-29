class SelfTest extends Screen;

// The engine's self test (self_test(), selftest.h; the Debug menu's last row): a line for each
// test, "ok" or F and how many of its checks failed; on the SNES also video and palette
// memory (what a console may do otherwise than an emulator). A runs it again, B goes back.

var int Failed;

event opened() {
  ui_frame(1, 2, 30, 15);
  ui_label(3, 3, "Self test");
  run();
}

function run() {
  ui_clear(2, 5, 28, 11);
  Failed = self_test(3, 5);
  if Failed == 0 { ui_label(3, 15, "All passed"); }
  else {
    ui_label(3, 15, "Failed:");
    ui_number(11, 15, Failed, 2);
  }
}

event press(name b) {
  if b == #A { run(); }
  if b == #B { close_screen(); }
}
