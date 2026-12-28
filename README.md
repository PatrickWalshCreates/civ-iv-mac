# Civilization IV for Apple silicon

Plays *Sid Meier's Civilization IV: The Complete Edition* natively on Apple silicon Macs: Civilization IV, Warlords, Beyond the
Sword and Colonization, from one launcher. The launcher translates the games' own programs from your GOG installer into
programs for your Mac, on your Mac. No emulator, no Rosetta, and no game files in this project.

**[Website and download](https://patrickwalshcreates.github.io/civ-iv-mac/)**

- All four games are 64-bit Apple silicon programs, drawn with Metal
- Full screen at your display's own resolution, or in a window
- Pinch or scroll with two fingers on the trackpad to zoom
- Saves, scenarios and the mods that come with the games. Other mods work too: add one, then choose Build Again with Added Mods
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
