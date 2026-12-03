Lumrift Comet for PC
====================

Comet plays games with libretro emulator cores, with Lumrift's own pause menu. Lumrift Milky Way
installs it from its Store (into Documents\Lumrift\emulators\comet) together with the cores your
systems need, and starts it for you. Quitting a game brings you back to Lumrift.

Controls
  Xbox-style controller: plays like the Switch version (buttons by position).
    Start + Back together, or the Xbox button: pause menu
    LT / RT: rewind / fast-forward (turn off in the menu)
  Keyboard (player 1): arrows, Z X A S face buttons, Q W shoulders, 1 3 triggers,
    Enter Start, Right Shift Select, Esc pause menu.
  In the menu: A or Enter selects, B or Backspace goes back.

Files (in your Lumrift folder, Documents\Lumrift)
  config\lumrift-comet\saves\<core>\    in-game saves and save states
  config\lumrift-comet\system\          BIOS files
  config\lumrift-comet\options\<core>.opt   emulator options to change
  config\lumrift-comet\last-run.log     what happened on the last run, for troubleshooting

Running it by hand
  comet.exe -L "<core>_libretro.dll" "<game file>"

Comet is open source under the MIT license: https://github.com/jayrillix/lumrift-comet
Each emulator core belongs to its authors and keeps its own license.
