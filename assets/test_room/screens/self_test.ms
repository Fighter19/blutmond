class SelfTest extends Screen;

// The engine's self test (self_test(), selftest.h; the Debug menu's last row): a line for each
// test, "ok" or F and how many of its checks failed; on the SNES also video and palette
// memory (what a console may do otherwise than an emulator). A runs it again, B goes back.

var int Failed;

event opened() {
  ui_frame(1, 0, 30, 20);
  ui_label(3, 1, "Self test");
  run();
}

function run() {
  ui_clear(2, 2, 28, 17);   // (16 lines of tests from row 2)
  Failed = self_test(3, 2);
  if Failed == 0 { ui_label(3, 18, "All passed"); }
  else {
    ui_label(3, 18, "Failed:");
    ui_number(11, 18, Failed, 2);
  }
}

event press(name b) {
  if b == #A { run(); }
  if b == #B { close_screen(); }
}
