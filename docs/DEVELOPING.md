# ReLayer: developer notes

How ReLayer is built, tested and packaged. For playing, see the [README](../README.md).

No ROM data is included in this repository. You need your own MAME `fgtlayer.zip` (merged set).

## Setup

```bash
python -m pip install "splat64[mips]" spimdisasm rabbitizer pyyaml
python tools/extract_rom.py fgtlayer.zip     # verify CRCs, write baserom/ and assets/
python tools/gen_ovl_yaml.py                  # generate the overlay splat config
python -m splat split config/main.yaml        # disassemble the main executable -> asm/main
python -m splat split config/ovl.yaml         # disassemble the character overlays -> asm/ovl
```

Run them in this order, from the repository folder. `extract_rom.py` must come first: everything after it reads
`baserom/`, including `baserom/filetable.tsv` (the list of files inside the ROM) and `baserom/ovl/`. An installed
game's `rom/` folder is not a substitute, as it keeps only the five files the game needs to play.

## The Setup package

`python tools/install/make_package.py --public` makes `dist/public/ReLayer-Setup.zip` (about 80 MB): `Setup.exe`,
a trimmed Python with the disassembler packages, a trimmed 32-bit clang, and this project's source.
It contains no ROM data and nothing made from the ROM. The player unzips it, runs Setup.exe and picks their own
`fgtlayer.zip`; Setup checks it (by CRC, so differently named sets work too), then runs
`tools/install/build_from_rom.py`, which does the steps below on their PC (about 20 seconds on an 8-core PC)
and installs `ReLayer.exe` plus `rom/` into `%LOCALAPPDATA%\Programs\ReLayer` (no admin rights
needed). It adds desktop and Start menu shortcuts and an Apps & features entry; `Uninstall.exe` removes the
game and asks whether to keep the player's settings. Progress and errors go to `setup.log` in the install
folder. `menu_art.png` in the repo root (git-ignored) becomes the menu art, the Setup banner and the icon.

Testing switches: `Setup.exe /rom=<zip> /dest=<folder> /silent /noshortcuts /noregister` (from Git Bash, set
`MSYS_NO_PATHCONV=1` or the `/` switches get turned into paths).

## Build and run (Windows)

Needs CMake, Ninja and a **32-bit** clang/MinGW (`i686-w64-mingw32-clang`). The game's structs hold 32-bit
pointers, so a 64-bit build will not work.

```bash
python tools/recomp/recomp.py                 # MIPS -> C for the main program and all overlays (build/recomp)
cmake -S . -B build/pc -G Ninja -DCMAKE_C_COMPILER=i686-w64-mingw32-clang
cmake --build build/pc
./build/pc/fgtlayer.exe                       # opens a window; Esc opens the menu
./build/pc/fgtlayer.exe --headless --frames 4200   # no window; stop after N frames
./build/pc/fgtlayer.exe --headless --frames 4200 --wav out.wav   # record the audio
```

To play from a Windows PowerShell terminal in the repo folder:

```powershell
.\build\pc\fgtlayer.exe
.\build\pc\fgtlayer.exe --fullscreen
```

**Menu:** press **Tab** or **Esc** (keyboard) or **Back + Start** together (controller) to pause and open the
menu; a player's Insert coin + Start keys together open it too (arcade cabinets whose keyboard encoders have no
Esc or Tab; main.c coin_update: the keyboard coin then counts when it is let go, and Start is kept from the game
while the coin key is down). Settings are saved to `settings.ini`, button mapping to `controls.ini`.

| Page | Options |
|---|---|
| Display | window / borderless full screen / exclusive full screen, window size, monitor, picture shape (arcade 4:3, stretch, whole-number scale), enhanced or original graphics, quality (Auto or a fixed 2x-8x), 3D texture correction, screen filter (sharp / smooth / scanlines / CRT / CRT curved: the final-picture shader in video_d3d11.c, the same CRT as ReBusters2nd's), graphics card, frame-rate counter |
| Audio | volume, mute |
| Controls | button remapping ("press the button you want"), stick dead zone, restore defaults |
| Game | unlock all characters, free play, difficulty, damage, round timer, fights per game (1 player / versus), character change on continue / in versus, attract-mode music, event mode |
| System | resume, the arcade operator menu, restart, quit |

The System page's arcade rows change the arcade's own operator settings (stored in `eeprom.bin`) and takes effect at once.
**Unlock all characters** (on by default) makes Preston Ajax, Clemence Keliber and Joe Fendi selectable
from the start; the arcade released them 15, 29 and 43 days after the board was first switched on. Scroll
past either end of the character strip to find them.

**Menu art:** put a picture called `menu_art.png` (or `.jpg`) next to where you run the game and it is shown
inside the menu panel under a dark overlay. It is cropped to fill the panel and keeps its right-hand side, so
put the subject on the right; about 2300x1900 looks sharp in 4K.

**Graphics:** 3D is redrawn on the graphics card at a multiple of the arcade's 512x240 that fills the window
(5x = 2560x1200 in 1080p full screen), with sub-pixel vertex precision (no PS1 polygon wobble) and
perspective-correct textures. **F9** switches between this and the original picture while playing.
Quality **Auto** measures how long the graphics card takes per frame and steps the scale down (with a
message) if it gets near the 60 fps budget; the fixed presets never change. On laptops the game asks for the
dedicated GPU; **Graphics card** picks one by hand (takes effect after a restart).
Options: `--native` (original picture only), `--render-scale N` (fixed 1-8x), `--affine` (keep the PS1 texture warping).

**Full screen:** Alt+Enter or F11 switches between the window and full screen (borderless, or exclusive if
that was chosen in the menu). Borderless alt-tabs instantly; exclusive takes over the monitor and falls back
to borderless if Windows refuses it. The picture keeps the arcade monitor's 4:3 shape with black bars on wide
screens unless Picture shape says otherwise.

Other options: `--fullscreen` (start in full screen), `--mute` (no audio output), `--script file` (scripted
inputs and screenshots), `--keep-eeprom` (let a `--headless` run read and write `eeprom.bin`).

Settings and high scores live in `eeprom.bin`. Headless runs start from a blank EEPROM in memory and never
touch that file, so scripted tests can't wipe a player's settings.

### Controls

**Controllers** are read through SDL2 (`port/pc/pad_sdl.c`) when `SDL2.dll` is next to the exe: SDL 2.30.10,
32-bit, from the official release, with `gamecontrollerdb.txt` from SDL_GameControllerDB (both in
`tools/install/sdl/`, zlib licences in `licenses/`; Setup installs them, and for a developer build copy them
next to `build/pc/fgtlayer.exe`). SDL presents every pad it knows in the Xbox layout, so the mapping below
applies to all of them. A device SDL doesn't know waits until one of its buttons is pressed, then gets a plain
layout (buttons 1-10 as A B X Y LB RB Back Start LS RS): some keyboards and receivers (Keychron's) also present a
16-button gamepad and would otherwise take player 1. Without `SDL2.dll`, or with `FGT_NO_SDL=1`, only Xbox
controllers work, through XInput. The same approach as ReFury, ReBuriki and ReSho 64.

Controller 1 = player 1, controller 2 = player 2, plug in any time:

| Cabinet | Xbox |
|---|---|
| Joystick | D-pad or left stick (8-way) |
| Buttons 1 / 2 / 3 (top row) | X / Y / RB |
| Buttons 4 / 5 / 6 (bottom row) | A / B / RT |
| Start | Start (Menu) |
| Coin | Back (View) or LB, counted when released (LB is a Saturn pad's L) |
| Pause menu | Back + Start together |

Remap in `controls.ini` (e.g. `b6 = LT`, `coin = BACK LB`, `stick_deadzone = 0.35`). A cabinet input's second
button gives way when it is another input's first (`padmap_input_sources`): LB, the coin's extra, given to
Button 3 is only Button 3. The mapping logic has a
hardware-free test: `build/pc/pad_map_test.exe`.

The first connected controller is player 1 and the second is player 2, whichever slots they occupy.
If a controller seems dead, look for `pad:` lines in `fgtlayer.log`: each controller SDL finds (or holds back)
is named, and every button change is logged with the Xbox-layout bits and the cabinet bits it produced. `FGT_FAKE_PAD="frame:hexbuttons:hold,..."` feeds scripted
XInput states through the same code (e.g. `1500:0020:6,1600:0010:6` = Back, then Start); SDL is not loaded then.

**Keyboard:** P1 arrows, Z X C / A S D (buttons 1-6), 1 = start, 5 = coin. P2 I J K L, Q W E / R T Y,
2 = start, 6 = coin. These are each player's own (`controls.ini`: `p1_b1 = Z`, `p2_coin = 6`...; Controls >
Show: Keyboard), and the defaults go by position (scan codes through `MapVirtualKey`, so AZERTY / QWERTZ get the
QWERTY places). 9 = the service switch. F2 = test button, F3 (held) = service DIP switch, Alt+Enter / F11 = full screen,
F9 = high resolution on/off, Tab / Esc = menu (quit from the menu's System page). Save states: F5 save, F8 load,
F6 / F7 slot, F4 undo the last load, F1 the save states page (all changeable in Controls).

### Scripted tests

`tests/*.txt` drive the game without a keyboard, for checking that changes haven't broken anything:

```bash
./build/pc/fgtlayer.exe --headless --frames 2700 --script tests/moves.txt
```

Each line is `<frame> <hold-frames> <input>` (inputs: `coin1`, `coin2`, `test`, `service`, `p1.`/`p2.` +
`up down left right b1..b6 start`), `<frame> shot <name>` to save a screenshot, or `<frame> set <name>=<value>`
to change an arcade setting (`free_play`, `difficulty`, `damage`, `timer`, `fights_1p`, `fights_vs`,
`change_continue`, `change_vs`, `attract_music`, `event_mode`), or `<frame> poke <hex address>=<value>` to
write a byte of game RAM. Every headless run is a clean first boot (blank EEPROM). Useful addresses: the
arcade CPU opponent `8034BC7E` and stage `8033542C` (both chosen at frame 2012 after a start at 1600; stages
0-15; the arcade order is 6, 11, 2, 10, 3, 13, then 9 or another, and 12 for Vold). `FGT_WATCH=<hex address>` logs every change of a RAM byte.
The previous run's log is kept as `fgtlayer.old.log`.

| Script | Checks |
|---|---|
| `tests/coin_start.txt` | coin → credit, start → player select |
| `tests/select_fight.txt` | cursor movement, picking Lan, the match loading |
| `tests/moves.txt` | walk forward/back, jump, punch, kick, crouch in a match |
| `tests/p2_and_test.txt` | second player joining |
| `tests/testmenu.txt` | operator test menu and navigating it |
| `tests/switchtest.txt` | the test menu's SWITCH TEST screen |
| `tests/buttons.txt` | each of the six buttons alone in a match |
| `tests/hd_shots.txt` | run windowed: saves software and high-resolution (`*_hd.bmp`) pictures of the same frames |
| `tests/ui_demo_inputs.txt` | with `FGT_UI_DEMO=screenshots/menu`: walks through every menu page and saves the screen. Add `FGT_UI_DEMO_MENU=<letters>` for one picture per page of the new menu: `b` borderless full screen, `s` the save state keys first (save, next slot, save, previous slot, load, undo: pictures of each notice, then the SAVES page with two pictures), `sl` instead loads slot 1 saved by an earlier `s` run (a load in a fresh run). `FGT_UI_DEMO_PICTURES=0-3`: the menu's pictures (game / fan / original / mixed). The pages are shot over a real fight when this file is the `--script`; that is how the README's pictures in `docs/images` were made (`FGT_UI_DEMO_MENU=bs FGT_UI_DEMO_PICTURES=1`). `FGT_UI_DEMO_ART=1`: every menu picture in the strip in turn (`art_NN_<name>`), for the framing contact sheet. `FGT_UI_DEMO_MOUSE=1`: the menu by mouse (a section in one click, pointing at a row, right click, the wheel, the Quit box). `FGT_UI_DEMO_TABS=1` (or `b`, borderless): Menu style Tabs, one picture per section, player 1's keys on Controls, the preview card, keyboard hints and a mouse click on a tab. The other walkthroughs run in Two steps; `FGT_UI_DEMO_AS_SET=1` keeps the style from settings.ini instead (with `FGT_UI_DEMO_ART=1`: every picture in the Tabs panel) |
| `tests/round_start.txt` | run windowed: every 3rd frame from select screen to round start, both renderers |
| `tests/unlock_select.txt` | the character strip scrolls to the three time-release characters |
| `tests/freeplay.txt` | turning free play on while the game runs: Start alone begins a game |
| `tests/boss_vold.txt` | arcade against the last boss on his stage (forced with `poke`) |
| `tests/opmenu_game.txt`, `tests/opmenu_coin.txt` | the operator menu's GAME and COIN pages |
| `tests/stress_fight.txt` | a long fight with player 1 attacking, for the hang tests below (run windowed) |

**Uncensored** (`src/game/uncensored.c`, on by default, also in headless runs) plays the Japanese revision: each
frame it sets the region byte (0x803689B8) to Japan and copies the Japanese defaults of option bits 19-23
(Regulation off, red hit colour) into the game-options word at 0x80368CB4. Japan adds a start-up notice and the
Namco logo, so the attract sequence runs later than in the World version, and the operator menu's GAME OPTIONS
page gains HIT COLOR and REGULATION (overridden every frame). Scripts written for World timing need
`FGT_UNCENSORED=0` (it overrides `settings.ini`).

Hang tests (windowed, with `--script tests/stress_fight.txt`; they change `settings.ini`, so keep a copy):

- `FGT_STRESS=2400:300`: 300 random switches (F11, menu display mode, menu open/close, F9) during the fight.
- `FGT_KEYTEST="1500:35:6,s1560:coin,p1600:0030:5,q1700"` (windowed): a pretend keyboard and controller, not the real
  ones and with no need for focus. `frame:VK:frames` holds a key (hex virtual-key code), `pFRAME:XINPUT:frames`
  controller 1's buttons (hex XInput bits; other pads are ignored), `sFRAME:name` saves the screen as
  `keytest_<name>.bmp`, `qFRAME` quits. Frames count every displayed frame, paused or not (menu_host.c). This is how
  Game buttons in the menu (the same design as ReFury's: Button 1 ok, 2 back, 3 / 4 previous / next tab, Start
  closes; the menu's own keys and controller buttons win) and LB giving way were checked.
- `FGT_STRESS=2400:1 FGT_STRESS_SWEEP=1`: every option of the Picture, Sound, Controls and System (arcade settings) pages, through the keyboard (the stress tests use Menu style: Quick).
- `FGT_STRESS=2400:1 FGT_STRESS_COMBOS=1`: every display mode × graphics/quality × filter × shape, then minimise and
  restore and focus away and back in exclusive full screen (`FGT_STRESS_ALTTAB=1` for only the focus part).
- `FGT_STRESS=2420:1 FGT_STRESS_KEYS=09,45,45,45,26,26,26,26,0D`: keys (hex virtual-key codes) one every 20 frames; this one opens
  the operator menu from the System page.

Soak test (headless, many at once, each in its own folder with `--rom <repo>/baserom`): arcade runs with player 1
mashing (`set free_play=1`, `set difficulty=1`, `set damage=8`, Start pressed every 700 frames), optionally with
`poke 8034D7C0=1` every 90 frames (the computer opponent's health, so every hit wins and the run reaches the
boss and ending), and screenshots every 1,500-2,500 frames: two identical screenshots in a row mean the game
stopped. This found the CloseTh slot leak (black screen after a few stages).

Save states and rollback (used by online play, below). The whole emulated machine
(RAM, VRAM, CPU/GTE registers, kernel threads and events, timers, DMA, the sound board) lives in two linker
sections of its own, so it is saved and loaded with two `memcpy`s (`port/core/gamestate.h`: a file that includes
it last puts its variables there; `GAMESTATE_END` / `GAMESTATE_BEGIN` keep host-only caches out). The game's threads run on coroutines with stacks of their own at fixed addresses
(`port/core/coro.h`, `port/pc/coro_win32.c`: a few instructions switch stacks; Windows fibers were used before,
but their registers cannot be saved). Saving runs on the program's own stack with every game thread parked
(`coro_host_call`) and also copies the used part of each thread's stack (`coro_snapshot`), so a state can be
put back from any frame boundary, wherever the threads are.

The player's save states (`port/pc/savestates.c`) are files, `saves\slot1.rls` to `slot8.rls`: a header (the
program's hash, the frame, the time, the thread stacks' addresses), a picture of the screen, the machine and the
stacks. The undo of the last load is kept in memory. Because the stacks hold return addresses and pointers, a file
loads only in the same build (the hash), the program is linked without address randomisation
(`--disable-dynamicbase`, in CMakeLists.txt and Setup's link), and the stacks are allocated at a fixed address
(`coro_relocate` moves the pointers if Windows put them elsewhere). Anything a game thread's stack points to must
be the machine's own memory or the program's (code, its globals), never the heap: a pointer to start-up memory
would mean something else in the next run (`ui_demo` copies its `getenv` string for that reason). Requests are
done at the frame boundary (`savestates_point`, start of `plat_vblank`, and in the menu's pause loop).
Menu side: `port/ui/menu.c` (SAVES page, the notices), `port/pc/menu_host.c` (the keys and controller pairs),
`pad_map.c` `padmap_ss_filter` (what the game doesn't see while the hold button is down; covered by
`pad_map_test`).

- `FGT_SAVETEST=N,K[,R][,loop][,nodraw][,nohash]` (headless, with a script that reaches a fight, e.g.
  `tests/moves.txt`): random controls for both players from frame N; save, play K frames, load, play them again
  and compare RAM every frame and the whole machine at the end, R times (`loop`: each cycle starts where the last
  ended). `nodraw` replays the way a rollback will: drawing is deferred and only what the game reads back is drawn
  (`gpu_replay()` in `gpu.c`; the game copies ~30 pixels of each finished frame into a patch it reads back), then
  2 normal frames finish it and the whole machine, VRAM included, must match. Prints timings, then the frame to
  compare at: `FGT_HASH_AT=<frame> FGT_SAVETEST=N,K,0,plain` (same controls, never rewinds) must print the same
  RAM and VRAM fingerprints. `pass` = 3000 of 3000 cycles identical.
- `FGT_FRAME_CLOCK=1`: the arcade clock chip follows the frame counter instead of the PC's clock. Needed for any
  replay to be identical (the game reads the clock during fights); online play will use it on both sides.
- `FGT_NO_IDLESKIP=1`: switches off the sound CPU's idle-loop skip (`h8.c`), to check it changes nothing:
  `--wav` and `FGT_RAM_DUMP` come out byte-identical with and without it.

### Widescreen

Picture shape **Widescreen** (`ASPECT_WIDE`; needs Enhanced graphics). The GTE's projected x is squeezed
(`g_gte_wide_x`, 4.12 fixed point, 3072 = 16:9, `gte.c`), so the game sees, culls and draws a wider view inside
its 4:3 screen; the high-resolution renderer (`gpu_hd_d3d11.c`) draws the frame into a target 4096 / wide_x
times wider, which stretches it back out. All 13 stages fill 16:9, fighters and super-move effects included
(widening only the GTE's polygons back, `HD_GTE`, tore the fighters, so everything is stretched).

- **Which frames.** `gte_vblank` (each frame boundary, `hw.c`) squeezes the next frame only if the last one
  projected at least `GTE_WIDE_MIN_POINTS` (300) points: 0 on the notice, logo, title, select, stage map and VS
  screens, 4000-7600 in fights, round intros, PERFECT and continue. The squeeze is in the saved state
  (`g_gte_wide_x`); the setting (`g_gte_wide_want`) is not. Each recorded frame keeps its squeeze
  (`HdFrame.wide_x`, `gpu_hd_shown_wide_x`). Off (4096), the projection is exactly the arcade's.
- **The flat display** (health bars, timer, names, ROUND / K.O. lettering: whole-screen clip, not from the GTE,
  narrower than 3/4 of the screen) is squeezed back to its shape, into the middle 4:3 (Health bars: Arcade
  position). With Screen edges (`gpu_hd_d3d11.c`, `hud_kinds` / `hud_zone` / `hud_off`), the top and bottom
  strips (pieces in the top or bottom 60 lines, no taller than 24) reach the screen edges. Top (`HudMap` knots,
  arcade x at 512 wide, 24/224/288/488): left of 24 moves out by the full side width, along the health bar the
  move fades to 0, the middle stays, the right mirrors it. Bars and the backing (8 lines or less, or 128 wide or
  more) are cut at the knots and stretched, so the strip stays one piece (a gap showed the grey backing behind
  the timer); letters keep their shape and move with their inner edge. Bottom: the whole strip (names, emblems,
  the super meters and their 1 / 2 / 3 stock boxes, and the non-GTE horizontal lines down there) is made bigger
  by the widescreen factor in both directions, from the middle of the bottom edge, so it stays connected exactly
  as the arcade draws it, keeps its shape, and is a third taller. The owner chose this on 2026-12-04 over
  spreading the meter's cells (gaps) and over stretching the strip wider only (fat numbers). Only frames that show
  the bar (its backing, a wide textured strip in the bottom 30 lines) do this; without it (the PERFECT and continue
  bands) small lettering at the bottom is a caption and stays in the middle 4:3.
  Anything big (ROUND 1, ARE YOU READY?, PERFECT) stays. Fills, lines and wide sprites (flashes, fades,
  letterbox bands) are stretched with the scene.
- **The arcade's uneven health bars** (`build`, in every Enhanced picture): player 2's starts 7 pixels after the
  timer emblem where player 1's ends 4 before it, and at full health player 2's reaches the bracket at the screen
  edge where player 1's stops 14 short. Player 2's bars (top strip, from x 288) start 3 pixels sooner, and player
  1's (24-224) are spread to 10-224, so both sides look the same, full or draining.
- **Showing it** (`video_d3d11.c`, `d3d11_present.h`): a wide frame fills a 16:9 area (`picture_rect` mode 3);
  other frames go in its middle 4:3 (`picture_rect_43`), with black sides or a dark blurred copy of the picture
  (Sides on 4:3 screens). Window sizes are 16:9 at the same heights. Without Enhanced graphics nothing is
  squeezed, so it is 4:3 with those sides; a squeezed frame the renderer can't redraw is stretched whole.
- **Save states** keep the picture's squeeze (`Header.pic_wide_x`); the SAVES page shows such pictures 16:9.
- **Online**: the squeeze changes the game's draw lists in RAM (gameplay and the fighters are unchanged: a
  9000-frame run differs only in a draw pointer in the fighter structs), so the host's choice goes in the
  connection's Config and both games use it; the joiner's picture follows it. `netplay_test.py --wide` checks it.
- `FGT_GTE_WIDE=3072`: as if the setting were on, also headless (tests). `FGT_GTE_COUNTS=1` logs the points
  projected every second. `FGT_HD_DUMP=<frame>[:<count>]` writes the recorded primitives (`hd_dump_<frame>.txt`).
- Tested 2026-12-04: all 13 stages (start of a fight and after moving both ways), a whole game (9000 frames:
  fights, super moves, K.O., PERFECT, ROUND 2, continue, YOU LOSE, GAME OVER), both Health bars and both Sides
  choices, Enhanced off, the menu and SAVES page, `netplay_test.py --wide` plain and at 60/20/5%.

### Costumes

`src/game/costumes.c` replaces the select screen's colour pick (`func_802AA43C`, `config/recomp_overrides.txt`):
the attack button chooses every costume the game has, without the arcade's codes (Blair's four outfits,
Exodus's twelve colours, Joe's human model from the PLAYER TEST screen). The file's header has the
addresses, the button table (`D_8036B528`: LP MP HP LK MK HK = 0x80 0x10 0x08 0x40 0x20 0x02) and the
mapping. It depends only on the buttons, so it keeps no state (save states, online play). Tested 2026-12-04:
each of the six buttons on Blair (Uncensored on and off), Exodus (with and without Start) and Joe, and an
ordinary fighter, in `build/colr2` (`gen.py`), with a fight picture of each.

### Online play

`port/pc/netplay.c` (rollback over a direct UDP link, ported from ReSho64's): `--netplay-host PORT
[--netplay-delay N]` or `--netplay-join ADDRESS[:PORT]`; the menu's Online page restarts the program with these
(`menu_host_relaunch`). The host sends its EEPROM, uncensored / unlock-all, widescreen and clock (the arcade clock then
follows the frame counter on both sides); the exe and the ROM files must hash the same. Controls are a 16-bit word
per player and frame (cabinet bits, 0x0100 = coin), latched at each frame boundary (`netplay_vblank`, first thing
in `plat_vblank`), read by the I/O board through `plat_read_inputs`. The boundary's work runs on the program's own stack
(`coro_host_call`), saves a state (memory and thread stacks) into a 24-state ring, and on a wrong guess puts back
the newest state not later than it; the game then goes on from that state's boundary. Replayed frames defer
drawing (`gpu_replay`) except the last two (the picture shown next was drawn two frames before), throw away their
sound, and save one state. The high-resolution renderer's sharper-vertex cache (`gte.c`) is not in the state;
while online, its changes are journaled and a rollback undoes them (`gte_precise_rewind`), so both players' sharp
pictures stay identical. Main RAM fingerprints of settled frames are compared every 60 frames; a mismatch ends the
session with a message. The log's `netplay:` lines give the session's numbers.

- `python tools/netplay_test.py [--frames N] [--delay D] [--sim "ms,jitter,loss%"] [--sim2 ...] [--fast] [--wide]`: two
  headless copies linked on this PC plus an ordinary run given both players' controls delayed; all three must end
  with the same RAM fingerprint and every memory check must match. Each run has a folder under `build/nettest`.
  Passed (2026-12-03, four at once): no lag fast; 60/40/8%; 90/30/5% delay 3; 120/40/10% vs 20/5/0% fast;
  6000 frames each, the ordinary run's fingerprint the same as before the coroutine change; at ~200 ms ping the
  deepest rollback was 12 frames, the longest ~35-42 ms. Two windowed copies (60/30/5%, ~160 ms ping): all 58
  captured pictures identical between the two, both the screen and the high-resolution redraw. The menu's host,
  type-address, join, leave and cancel paths were driven in two windows.
- `FGT_NET_SIM=delay_ms,jitter_ms,loss%`: a bad connection on what this copy sends. `FGT_NET_PACE=0`: headless
  copies run as fast as they can (default 60 frames a second). `FGT_NET_TEST=0/1`: this copy presses random but
  repeatable controls (host / joiner); `FGT_NET_SOLO=<delay>`: an ordinary run presses both, delayed.
  `FGT_CLOCK=<seconds since 1970>`: a fixed clock following the frames (the test gives it to all three runs).
  `FGT_LOBBY_SHOT=<file.bmp>` saves the hosting / joining screen.
- **Not tested between two real PCs or over the internet** (only on one PC with simulated connections).

The game has a hang watchdog (`port/pc/watchdog.c`): if no frame reaches the screen for 3 seconds it writes the
state and where the main thread is (`fgtlayer.exe+offset` and return addresses) to `fgtlayer.log`. Resolve the
offsets against `nm -n` of the same exe (base 0x400000). `FGT_TEST_HANG=<frame>` stalls 5 seconds to check it.

Run it from the repo root (it reads `baserom/`; an installed copy reads `rom/` next to the exe). It writes
`fgtlayer.log` (everything the runtime noticed) and `eeprom.bin` (cabinet settings); headless runs also write
`screen.bmp` (last frame) and `vram.bmp` (video memory).

If the log says a call went to an unknown function entry, the address is appended to `missing_entries.txt`.
Copy it into `config/recomp_extra_funcs.txt` and re-run the recompiler.

## How it works

1. `tools/recomp/recomp.py` turns every MIPS function into a C function that works on an emulated register
   file and the game's own 4 MB RAM image (`port/core/recomp.h`).
2. `port/core/` replaces the hardware and the Sony kernel: interrupts/DMA/timers (`hw.c`), kernel calls,
   threads and events (`bios.c`), the 3D-maths coprocessor (`gte.c`), and the GPU with a software renderer
   (`gpu.c`, `gpu_raster.c`). The sound/I-O board runs the original H8 program on an H8/300H interpreter
   (`h8.c`) with a C352 sample-chip emulation (`c352.c`), glued together in `s12sound.c`.
3. `port/pc/` is the Windows layer: window, timing, coroutines for the game's threads.
4. `src/game/` is hand-written C that replaces recompiled functions one at a time (see `docs/PLAN.md`). A
   function listed in `config/recomp_overrides.txt` is recompiled as `f_<address>_orig`, so the C version in
   `src/` takes its name and can still call the original. The first ones: the character release clock
   (`release.c`) and the arcade settings (`arcade_settings.c`).

## Layout

| Path | Contents |
|---|---|
| `tools/` | Extraction and analysis scripts |
| `config/` | splat configs and symbol lists |
| `docs/HARDWARE.md` | ROM and memory map findings |
| `docs/PLAN.md` | Roadmap (recompile → HLE → decompile → Dreamcast) |
| `baserom/`, `assets/`, `asm/`, `build/` | Generated from your ROM (git-ignored) |
| `tools/recomp/` | The static recompiler |
| `tools/h8dis.py` | H8/300H disassembler for the sound program |
| `port/core/` | Portable runtime: hardware, kernel, GTE, GPU |
| `port/pc/` | Windows platform layer (later `port/dc/` for Dreamcast) |
| `port/ui/` | Pause menu and settings (platform independent) |
| `src/game/` | Hand-written / decompiled game code |
| `tools/install/` | Setup: the from-ROM build script, Setup.exe source, the packaging script |
