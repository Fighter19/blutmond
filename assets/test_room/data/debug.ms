// The Debug menu's states (screens/debug_menu.ms, the Start menu's Debug row): places in the
// game to start from, each a fresh game (load_state: no save game read) as its character, with
// its story flags on and its weapon in hand. The menu lists them by `order`, from 1 on; a pack
// without any (the multiboot images', which leave this out too) has no Debug row
// (debug_states()).

struct DebugState {
  text            title;             // as the menu shows it
  short           order;             // its row (1 the first; every number once)
  name            figure = #none;    // the character (#player, #player_<name>); #none: as chosen
  name            room;              // the room's id
  short           x;                 // where the player stands (feet); 0, 0: the room's start
  short           y;
  name[12]        flags = #none;     // story flags on (set_flag); #none: no flag
  record<Weapon>  weapon;            // given and equipped (none: nothing)
}
