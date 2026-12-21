# ReLayer release notes

## 0.1.12

- **Setup has an "Apps & features entry" tickbox**, beside Desktop and Start menu shortcuts (ticked by default).
  Untick it and nothing is written to the registry: the game is not listed in Windows Settings > Apps, and you
  uninstall it with `Uninstall.exe` in the install folder. From a command line, `Setup.exe /noregister` does
  the same.
- **The ROM stays zipped.** Setup keeps a copy of your `fgtlayer.zip` in the install's `rom` folder and the
  game reads it from there, instead of keeping an unpacked copy: a fresh install is about 46 MB instead of
  74 MB. Installing over an older version removes its unpacked ROM files. Online play still works between
  the two kinds of install.
- **Uninstall fixes.** `Uninstall.exe` in the install folder now uninstalls when you run it (it used to open
  Setup). It removes only its own shortcuts and its own Apps & features entry (another ReLayer install's are
  left alone), and it won't delete a folder that has no ReLayer in it.

## 0.1.11

- **Insert coin + Start opens the menu on the keyboard too**, as Back + Start does on a controller: for arcade
  cabinets whose keyboard encoders send only the game's keys (no Esc or Tab). Insert coin on its own still adds a
  credit, now when the key is let go.

## 0.1.10

- **The keyboard keys can be changed**, for each player: Controls > Show: Keyboard, player 1 / player 2
  (choose a row, Enter, then the key). Start and Insert coin too, and Shift, Ctrl and Alt (left or right),
  which arcade cabinets' keyboard encoders often send. The default keys now go by their place on the keyboard,
  so on an AZERTY or QWERTZ keyboard they are where they are on a QWERTY one.
- **Game buttons in the menu** (System, on by default), for arcade cabinets: the game's own buttons and keys
  work the menu too. Button 1 chooses, Button 2 goes back, Buttons 3 and 4 change the tab, Start goes back to
  the game. Keys and controller buttons that already work the menu keep their own job.
- LB, the controller's second Insert coin button, now gives way: once a game button is put on LB, LB only does
  that (it used to insert a coin as well).
- Alt and Alt+Space no longer open the window's menu, so they can be game keys.

## 0.1.9

- **A new look for the menu: Tabs**, now the default. The sections are tabs across the top (LB / RB or Q / E,
  or click them with Menu mouse on), the settings sit in a panel on the right with the menu's picture faded
  behind them, and the screen filter's preview card is twice the size. Existing installs switch to Tabs once;
  the earlier layouts are still in System > Menu style (Two steps, Quick).
- On 4:3 screens, a save slot from another version said "Other version" past the edge of its card; it now
  fits, on two lines.

## 0.1.8

- On the save states page, **X** (F5) now saves into a slot straight away, even if it already has a save
  (it used to ask you to press again first). Deleting with **Y** (Delete) still asks. Quick save is
  unchanged.

## 0.1.7

**Save states, widescreen, a new menu, every costume, and online versus (experimental).** Install it over 0.1.6
(settings are kept).

- **Save states.** Eight slots, each with a picture of its moment, kept in the `saves` folder so they are
  still there next time. Quick save **Back + RB** / **F5**, quick load **Back + LB** / **F8**, choose the
  slot **Back + D-pad left / right** / **F6 / F7**, undo a load **Back + LT** / **F4** (press again to redo
  it), and the save states page **Back + Y** / **F1**. All of them can be changed in Controls (Show: Save
  states), including the button you hold. While Back is held the game ignores the buttons that go with it;
  Back on its own still inserts a coin. Off in online play.
- **A new menu**: a slanted steel strip with the sections down the left (Resume, Save states, Picture,
  Sound, Controls, System, Online, Quit) and the settings on the right. It works in two steps: up and down
  choose a section (its page shows dimmed), A goes in, B comes back out, B on the list or Start goes back to
  the game, LB / RB still jump between sections. System, Menu style: **Quick** keeps the old one-step way.
  Quit opens a box: back to the game, restart the game, or quit to the desktop. The strip shows a faint
  picture, each one placed so its face sits in the same spot: the game's own fighters (read from your ROM),
  fan art of Blair Dame (credited in the README), the original menu picture, or a mix (Picture, Menu pictures).
- **Peek**: hold **Y** (P on the keyboard) in the menu and it fades away to the paused game at full size with
  your current settings; let go and the menu is back.
- **Screen filter preview**: while the Screen filter row is chosen, a card beside it shows the paused game
  through the filter, with the filter's name under it.
- **Four more options.** Sound: **Sound in the background** (on by default) and **Sound output** (Automatic or
  any of the PC's sound devices by name, switched straight away). System: **Pause in the background** (off by
  default: the game stands still while another window is in front; not during online play) and **Menu mouse**
  (off by default: point and click, right click goes back, the wheel moves).
- The Game page's settings and the old System page (the arcade's operator menu) are now one page, System.
- **Widescreen.** Picture, Picture shape: **Widescreen** (with Enhanced graphics). Fights fill a 16:9 screen:
  the game draws more of the stage at the sides, so nothing is stretched, and the health bars, timer and names
  keep their shape, out at the screen edges (or in the arcade's places: Picture, Health bars); the
  bottom bar (names and super meters) is drawn a little bigger so it reaches both edges without
  stretching. Screens without a fight (title, character select, VS) stay 4:3, with black sides or a dark
  blurred copy of the picture (Picture, Sides on 4:3 screens). The window becomes 16:9. Online, the host's choice is used by both players.
- **Every costume, no codes.** On the character select screen the attack button picks the costume. Blair:
  light or medium punch / kick for her white leotard / red mesh, heavy punch / kick for her black / teal
  bodysuits (with Uncensored off she has only the bodysuits, as in the World version). Exodus: each of the six
  buttons is a colour, and holding Start while picking gives six more (12 in all; the arcade needed a secret
  code). Joe: medium punch or kick for his hidden human form, which the arcade only showed on a hidden test
  screen. Everyone else: punch or kick, as before.
- With Enhanced graphics the two health bars look the same: the arcade drew player 2's a little short of the
  timer and player 1's a little short of the screen edge.
- The arcade's service switch moved from F1 to F3 (F1 is now the save states page).

- **Two players online, with rollback.** Menu, **Online**: one player hosts, the other types the host's
  address and joins. Both games restart from power on together, with the host's settings. Each player's
  presses reach the other a couple of frames late (the input delay, 2 by default); when they are later than
  that, the game guesses and quietly corrects itself if the guess was wrong. See the README, "Playing online".
- **Not yet tried by real players over the internet.** It has been tested on one PC: two copies of the game
  linked through simulated connections up to 120 ms each way, with jitter and up to 10% of packets lost, for
  9000 frames at a time. Both copies and an ordinary run given the same presses ended with identical memory,
  and the copies' memory checks on the way (every second) all matched. Please report how it goes, with both
  players' `fgtlayer.log`.
- Connections are direct (no server): over the internet the host forwards UDP port 7600 on their router, or
  both use a virtual-LAN tool such as Tailscale, ZeroTier or Radmin VPN.
- During an online game the arcade settings and the operator menu (System page) are switched off, and `eeprom.bin` is not
  written. If the other player leaves or the connection drops, the game says so and goes back to ordinary play.
- With the frame-rate counter on, it also shows the ping during an online game.

## 0.1.6

- **CRT screen filter:** menu, Display, Screen filter: **CRT** or **CRT (curved)**. The look of the arcade
  monitor: soft glowing scanlines, its red-green-blue phosphor stripes and a little glow; the curved one bends
  the picture like the tube's glass. It works with the sharper 3D and with the original picture. (The same
  filter as in ReBusters2nd.)

## 0.1.5

**Almost any controller now works.** Install it over 0.1.4 (settings are kept).

- Until now ReLayer only understood Xbox-style controllers. It now reads controllers through SDL, which
  knows thousands of pads and USB adapters and where their buttons are: PlayStation, Switch and 8BitDo pads,
  the Mayflash Saturn adapter, Retro-Bit Mega Drive / Genesis pads, arcade sticks and many more. Known ones
  are set up for you; Xbox controllers work as before.
- On a **Saturn** or **Mega Drive / Genesis** pad, X Y Z are the three punches and A B C the three kicks, just
  like the arcade's two rows of buttons. **L** inserts a coin and **L + Start** opens the menu (those pads have
  no Back button). LB does the same on other controllers.
- A controller SDL doesn't know becomes a player's controller as soon as you press one of its buttons. Set its
  buttons on the menu's **Controls** page. Some keyboards and their wireless receivers pretend to be a
  gamepad too; they no longer take player 1's place unless one of their "buttons" is pressed.
- The menu's Controls page shows each controller's own name.
- Setup installs two small extra files next to the game, `SDL2.dll` and `gamecontrollerdb.txt` (free software,
  zlib licence; see the `licenses` folder).

## 0.1.4

A small update. Install it over 0.1.3 (settings are kept).

- **The ReLayer icon on the game window.** The title bar, the taskbar and Alt+Tab now show the ReLayer icon
  (Blair's face) instead of Windows' plain default one.
- **Linux:** players report that Setup and the game run under Wine, controllers included.
- For people who build ReLayer themselves from the source code: if the first step (`tools/extract_rom.py`,
  which unpacks your ROM) hasn't been run, the build now says so plainly instead of stopping with a
  missing-file error.

## 0.1.3

New: **Uncensored**, the original Japanese version of the game. Install it over 0.1.2 (settings are kept).

Fighting Layer came out in Japan first. The World version, the ROM most people have, is the same program set
to a different region, and with a hidden arcade setting called Regulation switched on. Together they tone the
game down. ReLayer now plays the World ROM as the Japanese machine does, so you get the uncut game without
needing the Japanese ROM:

| | World version | Uncensored (Japanese version) |
|---|---|---|
| Sessyu | a stick | his sword |
| Janis | sticks | her knives |
| Hit sparks | green | red |
| Fire and light effects | purple | their normal colours |
| Winning with a super move | nothing | the "SUPER FINISH!" banner |
| Blair | a covered-up outfit | her original costume |
| Lan, Clemence and Blair | stiff | chest physics |
| Moves Regulation switches off (Preston Ajax's mines, Joe's "Evil Judge" super, some of Vold's specials, as documented by The Cutting Room Floor) | off | on |
| Tetsuo Kato | called "Kato" | called "Tetsuo" |

- It is **on by default**. To play the World version, open the menu, go to the **Game** page and switch
  **Uncensored** off. It takes effect at once; restart the game (System page) to see the start-up screens change.
- The game stays in **English**: the Japanese version has the same English text and the same voices.
- With it on, the game starts with the Japanese machine's notice ("This game is for use exclusively in Japan")
  and the Namco logo, as the Japanese arcade did. That's normal.
- The arcade's own operator menu shows two extra rows in this mode, HIT COLOR and REGULATION. ReLayer's
  Uncensored option sets both, so changing them there has no effect while it is on.

## 0.1.2

The same game as 0.1.1; only the installer changed. Some antivirus programs, Windows Defender included,
blocked 0.1.1's `Setup.exe` as "Program:Win32/Contebrew.A!ml". That is an automatic guess about new,
unsigned programs, not a virus found in the file.

- `Setup.exe` and `ReLayer.exe` now carry the usual Windows version details (publisher, product name,
  version; right-click → Properties → Details), which makes them look less like unknown programs to
  antivirus checks.
- If Windows Defender still blocks Setup: open **Windows Security → Virus & threat protection → Protection
  history**, choose the entry for `Setup.exe`, then **Actions → Allow on device**, and run Setup again.
  Please don't turn your antivirus off.

## 0.1.1

Fixes for freezes. Updating is recommended: install it over 0.1.0 (settings are kept).

- **Black screen after a fight or two in arcade mode.** The game's stage loader runs as a task that ends
  itself; ReLayer never freed its slot, so after a few stages there was no room to start the next one and the
  game sat on a black screen. Fixed, and tested with full arcade runs to the ending for every fighter.
- **Picture froze when switching to exclusive full screen** (from the menu, Alt+Enter / F11, or Alt+Tab back
  to the game). Fixed.
- **Controls stopped working after using the menu** with a controller that always reports a button as held
  (a resting trigger, some fight sticks, a second device). The game now listens again after half a second.
- If the graphics driver resets or Direct3D fails, ReLayer starts Direct3D again instead of falling back to
  a mode without the menu. PCs without a usable graphics card use Windows' software renderer (original
  graphics only) rather than a mode where the menu could not be shown.
- If the picture ever stops for 3 seconds, `fgtlayer.log` now records what the game was doing, and a restart
  from the menu keeps the previous log as `fgtlayer.old.log`. Please attach both when reporting a freeze.

## 0.1.0 (first public release)

ReLayer is an unofficial PC port of Fighting Layer (Arika / Namco, 1998). It does not include the game:
you need your own legally obtained copy of the arcade ROM, the MAME set `fgtlayer.zip` (Fighting Layer,
World, Ver. A). Setup turns that ROM into a native Windows program on your PC. The download contains only
ReLayer's own code and the open-source tools Setup uses, no game code or data.

**Download:** `ReLayer-Setup.zip`. Unzip it, run `Setup.exe` and choose your `fgtlayer.zip`.

What ReLayer adds when it runs your copy of the game:

- High-resolution 3D drawn on your graphics card (Auto quality, or a fixed 2x-8x), with perspective-correct
  textures, or the original picture (F9).
- Window, borderless and exclusive full screen; 4:3, stretched or whole-number scaling; sharp, smooth or
  scanline filter.
- Xbox-style controllers for two players, keyboard, and button remapping, from an in-game menu
  (Back + Start on a controller, Tab / Esc on the keyboard).
- The arcade's operator settings (difficulty, timer, rounds, free play) in that menu, and an option to make
  the three time-release characters selectable from the start.

**The menu:** press **Back + Start** together on a controller (View + Menu on newer Xbox pads), or **Tab** /
**Esc** on the keyboard. The game pauses while it is open. Move with the D-pad, stick or arrow keys; choose
with A or Enter; go back with B or Esc; switch pages with LB / RB or Q / E; close with Start or Tab.

**Controls:** insert a coin, then press Start (with free play on, Start alone is enough).

| | Controller | Keyboard, player 1 | Keyboard, player 2 |
|---|---|---|---|
| Move | D-pad or left stick | arrow keys | I J K L |
| Punch light / medium / heavy | X / Y / RB | Z / X / C | Q / W / E |
| Kick light / medium / heavy | A / B / RT | A / S / D | R / T / Y |
| Start | Start | 1 | 2 |
| Insert coin | Back | 5 | 6 |

Alt+Enter or F11: full screen. F9: high-resolution 3D on / off. Buttons can be remapped in the menu's
Controls page.

Known limits:

- Only Xbox-style (XInput) controllers are recognised. PlayStation controllers work through Steam or a tool
  such as DS4Windows; many arcade sticks have an XInput mode.
- Needs 64-bit Windows (10 or 11 recommended). The high-resolution 3D needs a DirectX 11 graphics card;
  without one the game falls back to the original picture.
- Setup is not code-signed, so Windows may say "Windows protected your PC": choose More info, then
  Run anyway.

Reporting problems: open an issue and attach `fgtlayer.log` from the install folder. Please don't ask where
to get the ROM.

ReLayer is a fan project, not affiliated with or endorsed by Arika or Bandai Namco. Fighting Layer is a
trademark of its owners.
