class DebugMenu extends Screen;

// The Debug menu (the Start menu's Debug row): the states to start from (records of DebugState,
// data/debug.ms), in their order, and last the engine's self test (self_test.ms). Up and Down
// choose, A loads one (load_state: a fresh game there at the next frame, every menu closed) or
// opens the self test, B goes back.

var int Pick;
var int Count;

event opened() {
  Count = 0;
  while Count < 16 && found(Count + 1) { Count += 1; }
  ui_frame(1, 2, 28, 5 + Count);   // (over the Start menu's status: titles of 24 letters)
  ui_label(3, 3, "Debug: start from");
  for i in 0..Count { ui_label(4, 5 + i, at(i).title); }
  ui_label(4, 5 + Count, "Self test");
  cursor();
}

// Whether a state has the order `order`.
function bool found(int order) {
  for s in records(DebugState) {
    if s.order == order { return true; }
  }
  return false;
}

// The state of row `row`.
function record<DebugState> at(int row) {
  for s in records(DebugState) {
    if s.order == row + 1 { return s; }
  }
  return #DebugHeroStart;
}

function cursor() {
  for i in 0..Count + 1 { ui_label(3, 5 + i, " "); }
  ui_label(3, 5 + Pick, ">");
}

event press(name b) {
  if b == #Up { Pick = (Pick + Count) % (Count + 1); }
  if b == #Down { Pick = (Pick + 1) % (Count + 1); }
  if b == #A && Pick == Count {
    open_screen(#SelfTest);
    return;
  }
  if b == #A && Count > 0 {
    load_state(at(Pick));   // (the game starts afresh: this menu and the Start menu with it)
    return;
  }
  if b == #B {
    close_screen();
    return;
  }
  cursor();
}
