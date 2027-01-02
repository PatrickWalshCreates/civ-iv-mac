# Civilization IV for Apple silicon

Plays *Sid Meier's Civilization IV: The Complete Edition* natively on Apple silicon Macs: Civilization IV, Warlords, Beyond the
Sword and Colonization, from one launcher. The launcher translates the games' own programs from your GOG installer into
programs for your Mac, on your Mac. No emulator, no Rosetta, and no game files in this project.

**[Website and download](https://patrickwalshcreates.github.io/civ-iv-mac/)**

- All four games are 64-bit Apple silicon programs, drawn with Metal
- Full screen at your display's own resolution, or in a window
- Pinch or scroll with two fingers on the trackpad to zoom
- Saves, scenarios and the mods that come with the games
- A Mods page for each game: drop in a zip, 7z, rar or folder, and choose what to play. A mod that brings its own game library is
  built in for you
- Graphics add-ons go in the same way: a download with a `d3d9.dll` in it, one for each game, with a switch to turn it on and off
- The launcher finds new versions, installs them when you say so, and builds your games again. Saves and mods stay
- Your saves are ordinary Civ IV saves, in a folder that the launcher opens for you

## You need

- An Apple silicon Mac with macOS 15 or later
- Your own GOG installer of Civilization IV: The Complete Edition, version 2.0.0.4, both parts in one folder:
  `setup_civilization4_complete_2.0.0.4.exe` and `setup_civilization4_complete_2.0.0.4-1.bin`
- Apple's free Command Line Tools. The launcher offers to install them
- 8 GB of free disk space while building. The four games take about 5 GB

## What has not been tested

Internet and network games, and long matches played by hand to the end. The old online service that the games used is gone.
If something is wrong, please open an issue and say which game it was. Its `game.log` is in the folder that the launcher's
More menu (…) opens with Show Saves and Settings.

In Realism Invictus the computer has played nearly 300 turns, but nobody has played it through. Few other added mods have been tried. A mod that patches
the program file itself can't do that here: those patches are left out, and the rest of the mod runs. Each game has about 3 GB of memory
for itself, as a 32-bit Windows game does. Large mods can take a few minutes to load.

Graphics add-ons are translated like the game itself. One has been tried:
[GraphicsUpgrade](https://github.com/deliverator23/Civ4BTS-GraphicsUpgrade) 1.0.6 for Beyond the Sword. Its water, shadows and lighting work, also with Realism Invictus;
the parts that patch the program file are left out. Another add-on may need something of Windows that isn't here yet. If the game stops
with one, the launcher offers to turn it off.

## Building it

`Launcher/package.sh` makes the launcher and its disk image in `work/release`. Apple's Command Line Tools
are all it needs. `Launcher/test.sh <installer.exe>` tests the result from end to end, in a throwaway home folder.
`tests/` checks the translated instructions against the Mac's own Rosetta, and the shaders. Only the tests use Rosetta, and Homebrew's `lld`.

| Folder | What it is |
| --- | --- |
| `Launcher/` | The launcher, and the script that builds the games on the player's Mac |
| `recomp/` | The translator, from x86 to Apple silicon |
| `runtime/` | Direct3D 9, DirectSound, windows, files and the other Windows parts the games call |
| `tests/` | Checks for the translator and the shaders |

GPL-3.0-or-later. See `NOTICE`. An unofficial fan project, not affiliated with Firaxis Games, 2K, Take-Two Interactive or GOG.
