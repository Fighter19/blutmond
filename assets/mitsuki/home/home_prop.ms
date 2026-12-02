class HomeProp extends Actor;

// Things of Mitsuki's home (mitsuki_props.bmsprite, props.py), by the property Kind:
//
// - #Katana: her katana on its rack (her room): walking under it takes it and equips it in the
//   weapon slot (0), whatever was there (back to the inventory). Taken stays taken (`save`).
//   Which weapon is the property Gives.
// - #Switch: the light switch by her bed: it shows whether her light is on, the story flag
//   MitsukiLight (her prologue flips it, and Up in front of it: prologue.ms).
// - #Monster: the thing peeking in at her window: it stares, blinks while anyone talks (the
//   dialogue box is open), and ducks away once she gets up (the story flag MonsterGone,
//   prologue.ms); it is back when the flag is off again.

var(Prop) name Kind = #Katana;
var(Loot) record<Weapon> Gives = #Katana;
var save bool Taken;
var bool Here;   // the thing at the window is there (not ducked away)
var int Shown;   // the switch: 1 on, 0 off as shown (-1: not yet)

defaultproperties {
  sprite = "mitsuki_props";
}

event spawn() {
  Shown = -1;
  if Kind == #Katana {
    play_anim(#katana);
    if Taken { hide(); }
  }
  if Kind == #Monster {
    Here = !flag(#MonsterGone);
    play_anim(#monster);
    if !Here { hide(); }
    gotostate Watching;
  }
  if Kind == #Switch { gotostate Lamp; }
}

// Each kind in a state of its own, so that only those with something to watch run every frame
// (the katana waits for touch()).

// The switch: as the flag MitsukiLight says (played when it changed).
state Lamp {
  event tick() {
    var int on = 0;
    if flag(#MitsukiLight) { on = 1; }
    if on != Shown {
      Shown = on;
      if on == 1 { play_anim(#switch_on); }
      else { play_anim(#switch_off); }
    }
  }
}

// The thing at the window: there while MonsterGone is off, blinking while anyone talks.
state Watching {
  event tick() {
    if flag(#MonsterGone) {
      if Here {
        Here = false;
        gotostate Ducking;
      }
    } else {
      if !Here {
        Here = true;
        show();
      }
      if dialogue_done() { play_anim(#monster); }
      else { play_anim(#monster_blink); }
    }
  }
}

// The thing at the window: eyes shut, down below the sill, gone; then watching for the flag.
state Ducking {
begin:
  play_anim(#monster_hush);
  finish_anim();
  hide();
  gotostate Watching;
}

event touch() {
  if Kind == #Katana && !Taken {
    Taken = true;
    give(Gives, 1);
    equip(0, Gives);
    play_sound(#pickup);
    hide();
  }
}
