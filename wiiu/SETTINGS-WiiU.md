# Yabause Wii U: settings

The launcher's settings, the pause menu and the files under `sd:/wiiu/yabause/`. Installing and controls:
[README-WiiU.md](../README-WiiU.md).

There are no speed settings: the recompiler, the render threads and frame reuse are always on (they are chosen
when the app is built, `yabause/src/portgroups.h`).

## In the launcher

| Setting | Where | Values (default first) | Saved in | Effect |
|---|---|---|---|---|
| Cartridge | the game's settings page | Auto, None, 1 MB RAM cartridge, 4 MB RAM cartridge | `gamecfg/<game>.txt` (`cart=auto`, `none`, `1M_ram`, `4M_ram`) | the cartridge in the Saturn's slot for this game. Auto picks it by the disc's product number from a list of the games known to need one, and gives every other game the 4 MB cartridge |
| Who is player 1 | Controls page | shared, separate | `settings.txt` (`padmap=shared` or `separate`) | shared: the GamePad and the first Pro or Classic Controller are both player 1, the second controller is player 2. Separate: the GamePad alone is player 1, the first controller player 2 |

The launcher opens on the game started last (`last.txt`).

## Pause menu (HOME)

| Item | Effect |
|---|---|
| Resume | back to the game |
| Save state / Load state | to and from the slot shown below (`states/<game>.state1` to `.state4`) |
| State slot | 1 to 4 |
| Reset game | restart the game, like the Saturn's reset button |
| Back to the game list | asks for a second A press |
| Quit to the Wii U Menu | asks for a second A press |

Save states do not contain RAM cartridge memory; see [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md).

The Saturn's backup memory (`saves/<game>.srm`) is written while a game runs when it changed (at most every
10 seconds), when the pause menu opens and when the game closes.

## `config.txt` (development and tests)

Optional, one `key=value` per line, in `sd:/wiiu/yabause/config.txt`. Not needed to play; unknown keys are noted
in the log. Most of these keys drive the app's test suite.

| Key | Effect |
|---|---|
| `netwait=<ms>` | send the log over UDP (port 4405) as well, waiting up to this long for the network at start. Default 0: no UDP log, the network is not touched |
| `autostart=<n or text>` | start the n-th game of the list (from 1), or the first whose name contains the text |
| `exit_frames=<n>` | quit to the Wii U Menu after n game frames |
| `fixedtime=1` | the Saturn's clock starts at a fixed time, for repeatable runs |
| `hashevery=<n>` | a FRAME line in the log every n frames with the picture and sound hashes, to compare runs and hosts |
| `shot=<frame>[,<frame>...]`, `shotevery=<n>` | the game picture as `shots/<game>_f<frame>.ppm` |
| `test_input=<file>` | scripted controller input (format in `wiiu/common/pads_wiiu.c`) |
| `test_loadstate=<name>` | load `states/<name>` right after the game starts |
| `audiodump=<name>` | the sound handed to the console as `shots/<name>` (16-bit stereo) |
| `padlog=1` | log controller buttons and the Saturn pad data |
| `audiolaw=0`, `audio_queue=<samples>` | the first play rate rule, and the depth of the sound queue (1536 to 6144) |
| `test_bupdirty=<n>`, `test_work=<a>,<b>` | tests of the backup memory saving and of the pacing |
| `sh2_block=<n>` | the SH-2 core (4, the default: the recompiler) |
| `fsraw=0` | read disc images through the normal file calls instead of raw SD reads |
| `yabause_<option>=<value>` | a Yabause core option (libretro name). The app sets `yabause_numthreads=4`, `yabause_frameskip=disabled`, `yabause_force_hle_bios=disabled`, multitap off, and chooses the cartridge itself |

The log goes to the console's system log (Cafe OS `OSReport`), and over UDP only with `netwait`; the app writes
no log file.
