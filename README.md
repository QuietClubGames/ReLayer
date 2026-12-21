<div align="center">

# ReLayer

**Fighting Layer, rebuilt for Windows.**<br>
An unofficial PC port of Arika's 1998 arcade fighter.

[![Latest release](https://img.shields.io/github/v/release/QuietClubGames/ReLayer?label=download&style=for-the-badge&color=e8a33d)](../../releases/latest)
[![Downloads](https://img.shields.io/github/downloads/QuietClubGames/ReLayer/total?style=for-the-badge&color=4c8bf5)](../../releases)
![Windows](https://img.shields.io/badge/Windows-10%20%2F%2011-0078D6?style=for-the-badge&logo=windows&logoColor=white)
[![License: MIT](https://img.shields.io/badge/license-MIT-6e7781?style=for-the-badge)](LICENSE)

**[Download](../../releases/latest)** · [Install](#install) · [The menu](#the-menu) · [Save states](#save-states) · [Controls](#controls) · [Playing online](#playing-online-experimental) · [FAQ](#faq) · [For developers](docs/DEVELOPING.md)

</div>

> [!IMPORTANT]
> ReLayer does **not** include the game. You need your own legally obtained copy of the arcade ROM, the MAME
> set `fgtlayer.zip` (Fighting Layer, World, Ver. A). Setup builds the game from it on your PC; the download
> contains only ReLayer's own code and the open-source tools it uses.

<div align="center">
<img src="docs/images/widescreen_fight.png" alt="A fight in widescreen with the sharper 3D" width="820">
</div>

## What ReLayer adds

| | |
|---|---|
| **Sharper 3D** | Redrawn on your graphics card at up to 8x the arcade's resolution, without the original's wobbling polygons and warping textures. Or keep the original picture (F9 switches). |
| **Your screen, your way** | Window, borderless or exclusive full screen; **widescreen** fights (16:9), 4:3, stretched or pixel-perfect scaling; sharp, smooth, scanlines, or the look of an arcade monitor (**CRT**, flat or curved). |
| **Controllers** | Almost any controller, for two players: Xbox, PlayStation, Switch, 8BitDo, Saturn and Mega Drive / Genesis pads on USB adapters, arcade sticks. Keyboard too, and button remapping. |
| **Uncensored** | The original Japanese version, unlocked from the ROM you already have: real blades for Sessyu and Janis, red hit sparks, Blair's original costume and the rest of what the World version toned down. Switch it off for the World version. |
| **Every costume** | All of Blair's four outfits, Exodus's twelve colours and Joe's hidden human form, picked with the attack buttons on the select screen, no codes. See [Controls](#controls). |
| **Arcade settings** | Difficulty, damage, round timer, rounds and free play, all from an in-game menu, plus an option to unlock the three time-release characters from the start. |
| **A menu for everything** | Pause any time for every setting, with the sections as tabs across the top, by controller, keyboard or mouse. A card previews the screen filter, and holding Y (**Peek**) shows the paused game full size. Behind it, the game's own fighters or fan art of Blair Dame by [evatge1984](https://www.deviantart.com/evatge1984). See [The menu](#the-menu). |
| **Save states** | Eight slots, each with a picture of its moment. Quick save and load from the keyboard or a controller, and undo a load you didn't mean. See [Save states](#save-states). |
| **Online versus (experimental)** | Two players over the internet or a home network, with rollback. See [Playing online](#playing-online-experimental). |
| **Native** | Not an emulator: the arcade code is recompiled into a Windows program. |

## Install

1. Download **`ReLayer-Setup.zip`** from the [latest release](../../releases/latest) and unzip it anywhere.
2. Run **`Setup.exe`**.
3. Choose your `fgtlayer.zip` and where to install, then press **Install**. It takes a minute or two. No
   administrator rights are needed. Three tickboxes choose the extras: **Desktop shortcut**, **Start menu
   shortcut** and **Apps & features entry** (the game listed in Windows Settings > Apps, for uninstalling).

Setup keeps a copy of your `fgtlayer.zip` in the install's `rom` folder and the game reads it from there, so
nothing is unpacked: an install is about 46 MB.

> [!NOTE]
> Setup isn't code-signed, so Windows may show **"Windows protected your PC"**. Choose **More info**, then
> **Run anyway**. If Windows Defender blocks it as "Program:Win32/Contebrew" (an automatic guess about new,
> unsigned programs, not a virus found in it): **Windows Security → Virus & threat protection → Protection
> history**, choose the `Setup.exe` entry, then **Actions → Allow on device**, and run Setup again.

To uninstall: **Windows Settings → Apps → ReLayer (Fighting Layer PC port) → Uninstall**. If you unticked **Apps & features
entry**, run **`Uninstall.exe`** in the install folder instead.

## The menu

<img src="docs/images/menu.png" alt="The pause menu over a fight, on the Picture tab" width="820">

Press **Back + Start** together on a controller (View + Menu on newer Xbox pads; **L + Start** on a Saturn
pad), or **Tab** / **Esc** on the keyboard. On an arcade cabinet, press **Insert coin + Start** together (the
keyboard keys too, for encoders that have no Esc or Tab). The game pauses while the menu is open.

The sections are tabs across the top. **LB / RB** (**Q / E** on the keyboard) move to the next or previous
tab, and the settings are worked straight away: up and down choose a setting, left and right change it, and
**A** (Enter) opens or does the chosen one. **B** (Esc) goes back to the game. With **Menu mouse** on, click a
tab to go to it.

<img src="docs/images/hints_controller.png" alt="The menu's button hints on a controller" width="560"><br>
<img src="docs/images/hints_keyboard.png" alt="The menu's key hints on the keyboard" width="560">

| | Controller | Keyboard | Mouse (System, Menu mouse) |
|---|---|---|---|
| Next / previous tab | RB / LB | E / Q | Click the tab |
| Choose a setting | D-pad or stick up / down | Arrow keys up / down | Point, or the wheel |
| Change it | D-pad or stick left / right | Arrow keys left / right | Click its arrows or slider |
| Open / do it | A | Enter | Left click |
| Back to the game | B or Start | Esc or Tab | Right click |
| Peek | Hold Y | Hold P | Hold the middle button |

The older layouts are still there: **System → Menu style** offers **Two steps** (the sections down the left:
choose one, A to go in, B to come back out) and **Quick** (the same list, worked straight away).

**Arcade cabinets.** The game's own buttons and keys work the menu too (**System → Game buttons in the menu**,
on by default): the stick moves, **Button 1** chooses, **Button 2** goes back, **Buttons 3 and 4** go to the
previous and next tab, and **Start** goes back to the game. A key or controller button that already has a job
in the menu (the arrows, Enter, Esc, Q, E...; A, B, LB, RB...) keeps that job, so this only adds to it.
**Insert coin + Start** together opens the menu, from a controller or the keyboard; Insert coin on its own
still adds a credit, when it is let go.

**Peek.** Hold Y and the menu fades away to show the paused game at full size, with your current settings
(the screen filter, widescreen and the rest); let go and the menu is back as it was. Handy for trying out
the Picture settings.

<img src="docs/images/menu_filter_card.png" alt="The Screen filter row, with the big preview card on the left showing CRT (curved)" width="410"> <img src="docs/images/menu_peek.png" alt="Peek: the paused game through the CRT (curved) filter, with the Peek tag at the top" width="410">
<img src="docs/images/menu_controls.png" alt="The Controls tab, showing player 1's keyboard keys" width="410"> <img src="docs/images/menu_quit.png" alt="The Quit box" width="410">

| Tab | What's there |
|---|---|
| **Resume** | Back to the fight |
| **Save states** | The eight save slots: load, save, delete (see [Save states](#save-states)) |
| **Picture** | Window / borderless / exclusive full screen, window size, monitor, picture shape (4:3, stretched, pixel-perfect or **widescreen**, with where the health bars go and what fills the sides of 4:3 screens), enhanced or original graphics, quality, screen filter (sharp, smooth, scanlines, CRT, CRT curved: a big card on the left shows the paused game through it), frame-rate counter, and the menu's own pictures (the game's fighters, fan art of Blair Dame by [evatge1984](https://www.deviantart.com/evatge1984), the original menu picture, or all of them) |
| **Sound** | Volume, mute, **sound in the background** (on: the game keeps playing its sound while another window is in front), and **sound output** (Automatic, or any of your PC's sound devices by name) |
| **Controls** | Remap any controller button, each player's keyboard keys, stick dead zone, the save state buttons, restore defaults |
| **System** | Unlock all characters, uncensored, free play, difficulty, damage, round timer, rounds and the arcade's other settings; the arcade's operator menu; **pause in the background** (off by default: on, the game stands still while another window is in front); **menu style** (Tabs, Two steps or Quick), **game buttons in the menu** and **menu mouse** |
| **Online** | Experimental. Host a game, join one by address, input delay, this PC's address, leave |
| **Quit** | A box: back to the game, restart the game, or quit to the desktop |

<img src="docs/images/menu_sound.png" alt="The Sound tab" width="410"> <img src="docs/images/menu_system.png" alt="The System tab's last rows: pause in the background, menu style, game buttons in the menu, menu mouse" width="410">

## Save states

<img src="docs/images/menu_save_states.png" alt="The save states page, with two saves" width="410"> <img src="docs/images/save_notice.png" alt="The notice after a quick save" width="410">

Save the fight at any moment and go back to it, as often as you like. There are eight slots, kept in the
`saves` folder, so they are still there next time. The chosen slot (marked **QUICK**) is the one the quick
keys use.

| | Controller | Keyboard |
|---|---|---|
| Quick save | Back + RB | F5 |
| Quick load | Back + LB | F8 |
| Choose the slot | Back + D-pad left / right | F6 / F7 |
| Undo a load (press again to redo it) | Back + LT | F4 |
| The save states page | Back + Y | F1 |

On the save states page: **A** (Enter) loads the slot, **X** (F5) saves the paused moment into it straight
away (replacing any save already there), **Y** (Delete) deletes it after a second press. All of these
can be changed in **Controls**, under **Show: Save states**, including the button you hold (Back, Start or a
stick click). While Back is held, the game ignores the buttons that go with it; Back pressed on its own still
inserts a coin.

Save states are off in online play. A save made by one version of ReLayer can't be loaded by another (the
slot says so).

## Playing online (experimental)

> [!WARNING]
> **This part is experimental. It has not yet been played by two people on two real PCs over the internet.**
> It has been tested with two copies of the game on one PC, linked through simulated slow and unreliable
> connections (up to 120 ms each way, jitter and 10% of packets lost), and the two copies stayed in step
> every time. Reports of how it goes for you are very welcome.

It connects the two players' PCs directly: there is no server, lobby or matchmaking. Each player needs their
own PC and their own copy of ReLayer (the same version) and of `fgtlayer.zip`. One hosts and is player 1; the
other joins and is player 2. Each plays with their own controls (keyboard or controller, either set).

1. **Host:** open the menu, go to **Online**, choose **Host a game**. The game restarts and shows a waiting
   screen with your address.
2. **Joiner:** on the Online page choose **Address to join**, type the host's address (Enter to start
   typing, Ctrl+V pastes, Enter again when done), then **Join a game**.
3. The game starts from power on for both of you, with the host's settings (the arcade settings on the System page, uncensored,
   unlock all characters). Free play on the host saves putting in coins.

- **Same network:** the joiner types the address the host's waiting screen shows.
- **Over the internet:** the host's router must forward **UDP port 7600** to the host's PC, or both players
  use a virtual-LAN tool such as Tailscale, ZeroTier or Radmin VPN and use the address it gives.
- **Windows Firewall** asks the first time you host. Choose Allow.
- **Input delay** (Online page, the host's choice): 2 suits most connections. Raise it if the picture often
  jumps.
- During an online game the System page's arcade settings and operator menu are switched off, and the arcade's
  settings and high scores are not saved (your `eeprom.bin` is left as it was). **Leave the online game** (Online page)
  goes back to ordinary play. If the other player leaves or the connection drops, the game says so and
  restarts for ordinary play.

<details>
<summary><b>How it works, briefly</b></summary>

Both copies run the whole arcade board from power on with the same settings, and send each other only what
each player presses. Each plays your own presses a couple of frames late (the input delay), which is usually
enough for the other player's to arrive in time. When they are late, the game carries on with a guess; if
the guess was wrong, it goes back to its saved state from that moment and plays the frames since again, out
of sight ("rollback"). Every second the two copies compare a fingerprint of the game's memory, to be sure
they are still playing the same game; if they ever differ, the online game ends with a message rather than
carrying on out of step.
</details>

## Controls

Insert a coin, then press Start. With free play on, Start alone is enough. The first controller is player 1,
the second is player 2.

| | Controller | Keyboard (player 1) | Keyboard (player 2) |
|---|---|---|---|
| Move | D-pad or left stick | Arrow keys | I J K L |
| Punch: light / medium / heavy | X / Y / RB | Z / X / C | Q / W / E |
| Kick: light / medium / heavy | A / B / RT | A / S / D | R / T / Y |
| Start | Start | 1 | 2 |
| Insert coin | Back or LB | 5 | 6 |
| Menu | Back + Start | Tab or Esc | |
| Menu (arcade cabinet: Insert coin + Start) | Back + Start | 5 + 1 | 6 + 2 |

Every key can be changed for each player on the menu's **Controls** tab (**Show: Keyboard, player 1** or
**player 2**: choose a row, press Enter, then the key), so a cabinet's keyboard encoder works too. The default
keys go by their place on the keyboard: on an AZERTY or QWERTZ keyboard they are the keys in the same places.
The controller's buttons are changed there too. LB inserts a coin only while no game button is on it.

The controller column uses Xbox names; other controllers have their buttons in the same places. On a
Saturn or Mega Drive / Genesis pad, X Y Z are the punches and A B C the kicks, L inserts a coin and
L + Start opens the menu.

**Costumes.** On the character select screen, the button you pick a fighter with chooses the costume: a
punch for the first, a kick for the second. Three fighters have more, with no codes needed:

| | Light punch / kick | Medium punch / kick | Heavy punch / kick |
|---|---|---|---|
| **Blair** | white leotard / red mesh | white leotard / red mesh | black bodysuit / teal bodysuit |
| **Joe** | his usual two | his hidden human form | his usual two |
| **Exodus** | 2 colours | 2 more | 2 more; hold Start while picking for 6 more (12 in all) |

With Uncensored off, Blair has only the two bodysuits (as in the World version).

| Key | Does |
|---|---|
| Alt+Enter or F11 | Window / full screen |
| F9 | High-resolution 3D on / off |
| F2 | The arcade's test button (operator menu) |
| F5 / F8 / F6 / F7 / F4 / F1 | Save states (see [Save states](#save-states)) |

## FAQ

<details>
<summary><b>Is this an emulator?</b></summary>

No. ReLayer is a *static recompilation*: a tool translates the arcade game's MIPS processor code into C,
which is compiled into a native Windows program, with the arcade hardware (graphics, sound, inputs) replaced
by portable code. This happens on your PC when you install, from your own ROM.
</details>

<details>
<summary><b>Which ROM do I need?</b></summary>

The MAME set `fgtlayer.zip`, Fighting Layer (World, Ver. A). Any MAME version's set works: Setup checks the
twelve ROM chips by checksum, whatever they are named. No BIOS file is needed. Please don't ask where to get
it.
</details>

<details>
<summary><b>What does "Uncensored" change?</b></summary>

Fighting Layer was released in Japan first; the World version is the same program with a region setting that
tones it down, plus a hidden operator setting, Regulation, kept switched on. ReLayer's **Uncensored** option
(System page, on by default) plays it as the Japanese machine does: Sessyu's sword and Janis's knives instead of
sticks, red hit sparks instead of green, the normal colours for fire and light effects, the "SUPER FINISH!"
banner, Blair's original costume, the chest physics of Lan, Clemence and Blair, moves that Regulation switches
off, and Tetsuo Kato's full first name. It also shows the Japanese machine's start-up notice and the Namco logo.
No Japanese ROM is needed: everything is in the World ROM.
</details>

<details>
<summary><b>My controller doesn't work.</b></summary>

ReLayer reads controllers through SDL, which knows thousands of pads and USB adapters (from the community's
[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB)) and sets their buttons up for you.
A controller it doesn't know becomes a player's controller when you press one of its buttons; set its buttons
on the menu's **Controls** page. (Some keyboards and their wireless receivers also present a gamepad: they
are ignored until one of their "buttons" is pressed.) The keyboard always works. If a controller still isn't
recognised, please open an issue with `fgtlayer.log`: its `pad:` lines name every controller found.
</details>

<details>
<summary><b>Where are my settings saved?</b></summary>

In the install folder: `settings.ini` (menu settings, including the Online page's address and port),
`controls.ini` (controller buttons), `eeprom.bin` (the arcade's own settings and high scores) and the `saves`
folder (save states). The `rom` folder holds the copy of your `fgtlayer.zip` the game reads, and
`zips.txt`, which names the chips in it. ReLayer sends
nothing over the internet except, in an online game, your controls to the other player.
</details>

<details>
<summary><b>What do I need to run it?</b></summary>

64-bit Windows (10 or 11 recommended). The high-resolution 3D needs a DirectX 11 graphics card; without one
the game falls back to the original picture. On Linux, players report that Setup and the game run under Wine,
controllers included.
</details>

<details>
<summary><b>Something went wrong. How do I report it?</b></summary>

Open an [issue](../../issues) and attach `fgtlayer.log` from the install folder (the previous run's is
`fgtlayer.old.log`).
</details>

## About

ReLayer was made with Claude, Anthropic's AI model. Its source code is under the [MIT license](LICENSE),
which covers ReLayer only, not the game. The menu's fan art of Blair Dame is by
**evatge1984** ([DeviantArt](https://www.deviantart.com/evatge1984)), who kindly offered it to ReLayer
([their message](../../issues/6)); it remains theirs and is not covered by the MIT license. Building it yourself is described in
[docs/DEVELOPING.md](docs/DEVELOPING.md).

<sub>ReLayer is a fan project, not affiliated with or endorsed by Arika or Bandai Namco. Fighting Layer is a
trademark of its owners.</sub>
