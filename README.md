# PL:A Recomp (LZ&A Recomp, branch `LegendsA`)

<p align="center">
  <a href="https://discord.gg/wxqppgye97"><img alt="Join the Discord" src="https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?style=for-the-badge&logo=discord&logoColor=white"></a>
  <a href="https://github.com/MrWifi1143/LZA-Recomp/releases"><img alt="Download on GitHub" src="https://img.shields.io/badge/Download-GitHub-181717?style=for-the-badge&logo=github&logoColor=white"></a>
  <a href="https://gitlab.com/mr.wifi1143/LZA-Recomp/-/releases"><img alt="Download on GitLab" src="https://img.shields.io/badge/Download-GitLab-FC6D26?style=for-the-badge&logo=gitlab&logoColor=white"></a>
  <img alt="Platforms: Windows and Linux" src="https://img.shields.io/badge/Platforms-Windows%20%7C%20Linux-2EA44F?style=for-the-badge">
</p>
<p align="center">
  <a href="https://recomplauncher.com/game/pla-recomp-2"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
</p>

A native PC port of **Pokémon Legends: Arceus** (Nintendo Switch, update 1.1.1) by **static recompilation**: the game's
ARM64 code is translated to C and compiled into a regular Windows or Linux program, with a runtime standing in for
the Switch's operating system (kernel, system services, NVN graphics on Vulkan, audio, controllers).

LZ&A Recomp has one branch per game:

- **`LegendsA`** (this branch): Pokémon Legends: Arceus (PL:A Recomp)
- **`LegendsZA`**: Pokémon Legends: Z-A (PL:Z-A Recomp)

> **No game files are included, and none ever will be.** You need your own dump of the game and its update. Nothing
> derived from the game (game code, recompiled or not, assets, keys) is in this repository or its releases.

> This project was made largely with AI (Anthropic's Claude, through Claude Code), directed and tested by a human.

![The launcher](docs/launcher.png)

## Community and support

Join the **[LZ&A Recomp Discord](https://discord.gg/wxqppgye97)** for help with setup, bug reports, mods and news
about both games. When you report a problem, attach `lasrecomp.log` (next to the exe) and say what PC you have
(CPU, graphics card, RAM).

## Playing on Windows

1. Download `LZA-Recomp-PLA-windows-v<version>.zip` from the releases ([GitHub](https://github.com/MrWifi1143/LZA-Recomp/releases) or [GitLab](https://gitlab.com/mr.wifi1143/LZA-Recomp/-/releases))
   and unzip it somewhere you can write to, on a short path (e.g. `C:\Games\`; not Program Files, not a deeply nested folder).
2. Put your dumped game files in one folder: the base game and the 1.1.1 update (`.nsp` / `.xci`, below).
3. Run `PLARecomp.exe` (not code-signed: "More info" -> "Run anyway" if Windows asks), click **Set up game** ->
   **Select game folder...** and pick that folder.
4. Wait while the game files are read and the game code is generated and compiled for your PC. This happens once,
   and takes from several minutes on a big CPU to much longer on a small one.
5. Click **Play**. The first start also prepares the shaders once (a progress bar).

Requirements: Windows 10/11 64-bit, a CPU with AVX2 (Intel 2013+ / AMD Zen+), a GPU with Vulkan 1.3 and a current
driver, ~25 GB free disk space during setup.

## Playing on Linux

**AppImage** (any recent x86-64 distro, Steam Deck / SteamOS and other immutable ones too): download
`LZA-Recomp-PLA-linux-x86_64-v<version>.AppImage` from the releases, make it executable (`chmod +x`, or the file
manager's Properties) and open it, then set up the game as on Windows (steps 2-5 above). The AppImage itself is never
written to: settings, saves, game files and caches are in `~/.local/share/plarecomp` (installed by RecompLauncher: in
the game's `recompdata` folder). It needs FUSE (`libfuse2` /
`fuse3`); without it, start it with `--appimage-extract-and-run`.

**From source:** one line in a terminal (Arch / Manjaro / EndeavourOS, Debian 13+ / Ubuntu 25.04+ and their derivatives, Fedora): it
downloads this branch, installs what it needs (asks for your password only if something is missing), builds the
program and starts it.

```sh
git clone -b LegendsA https://gitlab.com/mr.wifi1143/LZA-Recomp.git PLA-Recomp && cd PLA-Recomp && ./tools/linux/install.sh && ./play.sh
```

In the launcher click **Set up game** -> **Select game folder...** and pick the folder with your dumped `.nsp` / `.xci` files
(below); the game code is built for your PC once. Later, start it again with `./play.sh` in that folder. To update:
`git pull && ./tools/linux/install.sh`.


Requirements: x86-64 with AVX2, a GPU with a Vulkan 1.3 driver (Mesa or NVIDIA), ~25 GB free during setup.

## Your game files

What you need, all from your own Switch:

- the base game and the **1.1.1 update**, dumped as `.nsp` (or `.xci` for the game card)
- `prod.keys` (dumped with Lockpick_RCM)

Put the `.nsp` / `.xci` files in one folder and pick it in the launcher (**Game Files**). The recomp reads them itself, like the
emulators do: it applies the update over the base game, writes only what it needs (the game code and one RomFS
image) and never changes your dumps. It looks for `prod.keys` in that folder first, then in `.switch` in your home
folder and in the emulators' key folders (Eden, Yuzu and its forks, Ryujinx). Title keys come from the tickets
inside the `.nsp` files, or from a `title.keys` beside `prod.keys`. The recomp is made for 1.1.1; other versions
won't work. Compressed dumps (`.nsz` / `.xcz`) aren't read: decompress them first (`nsz -D`).

**Already extracted files** work too: pick the folder with `exefs` (`main`, `sdk`, `subsdk0`, `subsdk1`, `main.npdm`)
and `romfs` (with `bin/`), extracted with the update applied (e.g. `hac2l -k prod.keys --titlekeys=title.keys
--basenca=<base program>.nca --exefsdir=game/exefs --romfsdir=game/romfs <update program>.nca`).

**A `.nup` works too, without keys.** [NUP](https://github.com/a55uka/nup) is an open single-file container for an
unencrypted dump: the base game, its updates as plain files. Put the `.nup` in a folder and pick that folder
(or give it to `--prepare --game`): the recomp unpacks it into the same files as from the `.nsp` - the 1.1.1 update
laid over the base game, every file checked against its SHA-256 - and no `prod.keys` is needed. The update inside
must be 1.1.1, as with the `.nsp`. Split `.nup` files (base game, update and DLC in separate files) work when they're
in the same folder.

**Without a window** (launchers, scripts): `PLARecomp --prepare --game <base .nsp / .xci / .nup or folder> [--game <update .nsp>]
[--keys <prod.keys>]` sets the game up as **Select game folder...** does and prints `progress <0..1> <step>` lines;
it exits with 0 when the game is ready to play. [RecompLauncher](https://recomplauncher.com) uses it (`recomplauncher.json`).

## Status

Playable into the open world: boot, first-boot setup, character creation, the opening, Prelude Beach, Jubilife
Village. Tested on Linux with an RTX 4090; the Windows build is tested under Wine.

- Frame rates: 30 (the game's own), 60, 120 or 144 fps with the game at the right speed (144 holds in Jubilife
  Village on an RTX 4090). The systems the game steps a fixed amount per frame (cutscenes, dialogue text, camera
  turning, sky and water, effects) are patched to its frame time (`tools/patches.py`); no interpolated frames.
- Graphics: transform-feedback character skinning, cast shadows, render scale up to 4K, SMAA.
- Launcher, like an older PC game's: **Play**, **Options** (display, graphics, game: resolution, fullscreen,
  anti-aliasing, frame rate, FPS counter, button prompts... with this PC's recommended settings), **Controls**
  (controller test and remapping, keyboard remapping), **Game Files**, **Mods**. "Skip the launcher" goes straight
  to the game from then on (hold Shift while starting to see it again, or set Start Screen in the game's Settings).
  The older one-window start screen is kept for console ports: `LARECOMP_START_SCREEN=classic`.
- The game's own Settings screen (Menu -> Help -> Settings) has the launcher's settings too, as rows like the
  game's after its own: frame rate, resolution, screen mode, anti-aliasing, button prompts, FPS counter, start screen,
  mouse camera, mouse sensitivity, stick dead zone, master volume. They apply at once (frame rate and resolution: from
  the next start) and are saved with the launcher's. Its Controls row opens the key bindings there: each action
  with its key and its controller button; select one and press the new key on the keyboard or the new button on the
  controller (or click the key / the button).
- Button prompts for what you play with: the bound keys and mouse buttons, Xbox letters or PlayStation shapes instead
  of the Switch's (Auto follows the last used keyboard / mouse or controller, even when it changes while playing;
  remapped buttons show their new button).
- Keyboard and mouse: WASD (Left Ctrl walks), mouse look (click to take the mouse, Esc lets it go: the camera turns by
  as much as the mouse moves - the sensitivity is degrees per pixel - while a controller's stick still turns it the
  game's way), mouse buttons and wheel bindable like keys. The game's menus work with the keyboard and the mouse:
  pointing at a button moves the game's cursor to it, a click presses it (on the Settings screen: the choice, or the
  point on a slider, clicked), the right button goes back, the wheel scrolls; where there's nothing to point at (a
  message, a tip) a click goes on.
- PKHeX: saves are the Switch's own files (`save/save_0/main`), so PKHeX opens them (close the game first). Settings
  -> **PKHeX Link** lets PKHeX's LiveHeX plugin (PKHeX-Plugins) connect to the running game and read and write your
  boxes, as it does with sys-botbase on a Switch: in LiveHeX, IP `127.0.0.1` (Network: this PC's address), port 6000.
  **Pokémon Files** (A on it): Export saves every Pokémon in your boxes as a `.pa8` file in `pokemon/export/<date>/`;
  Import puts the `.pa8` files in `pokemon/import/` into the first empty box slots (placed files move to
  `pokemon/import/done/`). Save in the game afterwards to keep imported Pokémon.

Known issues:

- On a fresh install, shaders and pipelines compile the first time they are seen (short stutters).
- Only the beginning of the game has been tested; expect missing effects and bugs further on.

## Building from source (Linux, by hand)

What the script does, step by step. Requirements: clang + lld, SDL 3, FFmpeg, shaderc, the Vulkan loader, Python 3.

```sh
python3 -m venv .venv && .venv/bin/pip install lz4 capstone unicorn
make -j$(nproc) all SHADERC=-lshaderc_shared  # build/lasrecomp (Debian / Ubuntu: SHADERC=-lshaderc)
mkdir -p extracted && ./play.sh               # the launcher sets up your game files and builds the game code
```

For development, with the game code built by the Makefile instead: your own game files in extracted/exefs
(main, sdk, subsdk0, subsdk1, main.npdm) and extracted/romfs, then

```sh
make gen                                      # translate the game code into generated/
make -j$(nproc) all SHADERC=-lshaderc_shared  # build/lasrecomp + build/lasgame.so
cc -O2 -Iruntime tools/romfs/mkromfs.c runtime/romfs_build.c -o build/mkromfs
./build/mkromfs extracted/romfs extracted/romfs.bin
./play.sh                                     # launcher, then the game (--play skips it)
```

`SHADERC=-lshaderc_shared` is for distributions that ship only the shared shaderc library, such as Arch.

The Windows release is cross-built from Linux with zig: see `tools/windows/README.md`.

Never commit or share `extracted/`, `generated/`, `build/` (the built game library is recompiled game code), `save/`
or anything else that comes from the game. See `CONTRIBUTING.md`.

## Credits and license

Built on [letsgo-recomp](https://github.com/raulzrrs/letsgo-recomp) (Pokémon: Let's Go) by raulzrrs, itself a fork of
[LAS Recomp](https://github.com/peiikai/LASRecomp) (Link's Awakening) by Peiikai. MIT licensed: `LICENSE` and
`LICENSE-LASRecomp`. Third-party components keep their own licenses: `THIRD-PARTY-NOTICES.md`.

Pokémon Legends: Arceus is © Nintendo / Creatures Inc. / GAME FREAK inc. / The Pokémon Company. This project is not
affiliated with or endorsed by them.
