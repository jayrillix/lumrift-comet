# Lumrift Comet

Lumrift Comet is a small, open-source game player for Nintendo Switch homebrew and Windows. Each
`comet-<core>.nro` is Comet built together with one [libretro](https://www.libretro.com/) emulator
core. A launcher such as [Lumrift](https://lumrift.com) starts it with a game; Comet runs the game
with its own pause menu and, when you quit, goes straight back to the launcher.

It is a separate program from Lumrift. Lumrift itself is closed source; Comet's own code is open
source under the MIT license, so it can be built with any emulator core, GPL or otherwise.

## Controls

| | |
|---|---|
| **+ and − together** | Pause menu: resume, save state, load state (10 slots), reset, quit |
| In the menu | **A** select · **B** back · **← →** change the save-state slot |

Controllers map by position (the Switch's A is the right face button, like a RetroPad's A).
Up to four players are supported.

## Files

| Path | What |
|---|---|
| `sdmc:/config/lumrift-comet/saves/<core>/` | In-game saves (`.srm`, written every 10 s and on quit), save states (`.state`, `.state1`–`.state9`) and the automatic quit state (`.auto`) |
| `sdmc:/config/lumrift-comet/options/<core>.opt` | Emulator options to change from their defaults, one `key = value` per line (Lumrift writes some, like skipping the PlayStation BIOS intro) |
| `sdmc:/config/lumrift-comet/system/` | BIOS files, if the folder exists; otherwise `sdmc:/retroarch/system/` is used |

No games, BIOS files or keys are included or downloaded.

## Running it

```
comet-<core>.nro "<game path>" [--return "<nro to load when you quit>"]
```

`--saves-from <folder>` keeps the in-game save and the quit state in `<folder>/saves/<core>/` and
`<folder>/states/<core>/` instead. Lumrift uses it for SNES in Riftplay, so the game shares its save
with Lumrift's own engine.

Without `--return`, quitting loads `sdmc:/switch/lumrift/lumrift.nro` if it exists.

## Emulators

| Build | Systems | Core |
|---|---|---|
| `comet-fceumm` | NES / Famicom | [FCEUmm](https://github.com/libretro/libretro-fceumm) |
| `comet-snes9x` | SNES / Super Famicom | [Snes9x](https://github.com/libretro/snes9x) |
| `comet-genesis_plus_gx` | Master System, Genesis / Mega Drive, Game Gear, Sega CD | [Genesis Plus GX](https://github.com/libretro/Genesis-Plus-GX) |
| `comet-picodrive` | 32X | [PicoDrive](https://github.com/libretro/picodrive) |
| `comet-pcsx_rearmed` | PlayStation | [PCSX ReARMed](https://github.com/libretro/pcsx_rearmed) |
| `comet-mednafen_pce_fast` | PC Engine / TurboGrafx-16 | [Beetle PCE Fast](https://github.com/libretro/beetle-pce-fast-libretro) |
| `comet-mednafen_ngp` | Neo Geo Pocket (Color) | [Beetle NeoPop](https://github.com/libretro/beetle-ngp-libretro) |
| `comet-mednafen_wswan` | WonderSwan (Color) | [Beetle Cygne](https://github.com/libretro/beetle-wswan-libretro) |
| `comet-stella2014` | Atari 2600 | [Stella 2014](https://github.com/libretro/stella2014-libretro) |

Every emulator belongs to its own authors and keeps its own license. Builds are published on the
[latest release](https://github.com/jayrillix/lumrift-comet/releases/tag/latest) together with the
exact source of Comet and of each core.

This first version draws games in software. Cores that need the GPU (N64, PSP, Dreamcast) come next.

## Comet for PC (Windows)

`lumrift-comet-windows.zip` is Comet for Windows: one `comet.exe` that loads the emulator core it's
given, so it works with libretro's own Windows cores (`<core>_libretro.dll`).
[Lumrift Milky Way](https://lumrift.com) installs it from its Store along with the cores your
systems need, from [libretro's buildbot](https://buildbot.libretro.com/nightly/windows/x86_64/latest/).

```
comet.exe -L "<core>_libretro.dll" "<game path>"
```

It uses the same pause menu, save states, rewind, cheats and RetroAchievements as on the Switch,
and keeps its files in Lumrift's folder (`Documents\Lumrift\config\lumrift-comet`).
Controllers map like the Switch's by position (an Xbox pad's bottom button is the Switch's B);
**Start + Back** (or the Xbox button, or **Esc**) opens the menu. The keyboard works for player 1.
Cores that draw with the GPU (N64, PSP, Dreamcast and others) use OpenGL, as on the Switch.

Build it with MSYS2 (UCRT64: `gcc`, `pkgconf`, `SDL2`, `SDL2_ttf`, `curl`, `zlib`) after putting
`include/libretro.h` and [rcheevos](https://github.com/RetroAchievements/rcheevos) in `rc/`:

```
make -f Makefile.pc
```

## Building

Needs devkitPro (`devkitA64`, `libnx`, `switch-sdl2`, `switch-sdl2_ttf`, `switch-curl`) and `include/libretro.h`
from [libretro-common](https://github.com/libretro/RetroArch/tree/master/libretro-common/include):

```
./build-core.sh fceumm libretro/libretro-fceumm
```

## RetroAchievements

Comet earns [RetroAchievements](https://retroachievements.org) (softcore) through
[rcheevos](https://github.com/RetroAchievements/rcheevos) (MIT), which `build-core.sh` downloads
at its newest release. Sign in from Lumrift's Settings; Comet reads the saved token from
`sdmc:/config/lumrift/retroachievements.ini`. The pause menu lists a game's achievements.

## License

Comet's own code is under the [MIT license](LICENSE). A Comet build that includes an emulator core is
also covered by that core's license: for example, `comet-fceumm` and `comet-pcsx_rearmed` are
distributed under the GPL, and `comet-genesis_plus_gx` and `comet-picodrive` under their
non-commercial licenses. The release includes the exact source of each core.
