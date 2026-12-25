# Live Meter

**A small level meter overlay that shows which audio channels are really playing.**

Live Meter shows the level of every channel that is played to your default output device: two bars
for laptop speakers, eight for a 7.1 device such as VB-Audio HiFi-Cable or BlackHole. It works with
any program, whether a game plays directly to your headphones or through a virtual surround setup.

- **Overlay on top of games.** A separate, click-through window that never takes the focus, so the
  game keeps running and playing sound. It injects nothing into games.
- **Keyboard shortcut** to show and hide the overlay, freely configurable (default: Ctrl+Alt+L on
  Windows, ⌥⌘L, Command+Option+L, on the Mac).
- **Lives in the tray** (Windows) or **the menu bar** (Mac). Click the icon for the settings.
- **Follows the default output device** when you switch it.
- On Windows the overlay has the same share of every screen, whatever Windows' scaling is set to; on small, dense screens
  (handhelds) it is larger, so it can be read.
- Position (corner) and size (small, medium, large) of the overlay, start with Windows / at login.

<p align="center">
  <img src="docs/images/screenshot.png" width="460" alt="Live Meter overlay with the levels of eight channels">
  <br>
  <sub>The overlay (size: Medium) with a 7.1 test signal.</sub>
</p>

## Install

From **[Releases](../../releases/latest)**:

| System | File | Type |
|---|---|---|
| Windows 10/11 | `Live.Meter.Setup.exe` | **installer, recommended for games** (see below) |
| Windows 10/11 | `Live.Meter.exe` | portable, own folder |
| macOS 14.2 or newer | `Live.Meter.macOS.zip` | app for *Applications*, no installer |

There is no Linux version.

### Windows: installer or portable?

**For games, use the installer.** Only the installed version may use the Windows layer above fullscreen programs (UIAccess, the layer of the on-screen keyboard). Windows does not allow that for a portable program.

| Is the overlay visible? | Installer | Portable |
|---|---|---|
| Desktop, windowed and borderless games | yes | yes |
| Most fullscreen games on Windows 10/11 | yes | yes |
| Any game while **Lossless Scaling** scales it | yes | not reliably: Lossless Scaling's picture can cover it |
| Games in true exclusive fullscreen | not reliably: some can still cover it | no, the game covers it |
| Games that draw past Windows' compositor, e.g. **Red Dead Redemption 2** in fullscreen | no | no |

If the overlay stays hidden even with the installer, set the game to borderless, or use [Show in RTSS](#show-in-rtss-windows): RTSS draws the meter inside the game.

| | Advantages | Disadvantages |
|---|---|---|
| **Installer** | above Lossless Scaling and more fullscreen games; Start menu entry; removed in Windows *Settings → Apps* | needs administrator rights once; adds the certificate of this build to Windows' trusted certificates (uninstalling removes it) |
| **Portable** | no administrator rights, no certificate; settings are in the same folder, so it can be moved or copied to another PC | can be hidden in the cases above; no Start menu entry; needs a folder of its own; you delete it by hand |

### Windows, with the installer

1. Run `Live.Meter.Setup.exe`. Windows asks for administrator rights, because Live Meter goes into Program Files (with UIAccess, see *Known limitations*).
2. SmartScreen warns once because the program is not commercially signed: *More info → Run anyway*.
3. Start *Live Meter* from the Start menu.

**Update:** run the new setup. Your settings (`%APPDATA%\Live Meter`) are kept.
**Uninstall:** Windows *Settings → Apps → Live Meter*. The settings folder stays; delete it by hand if you want.

### Windows, portable

1. **Create a folder for it**, e.g. `C:\Tools\Live Meter`, and move `Live.Meter.exe` into it: it creates its settings file `Live Meter.ini` next to itself.
2. Start it (SmartScreen: *More info → Run anyway*).

**Update:** quit Live Meter and replace the EXE. **Uninstall:** turn off *Start with Windows*, quit and delete the folder.

### Mac

1. Unzip and move *Live Meter.app* to *Applications*. It needs no folder of its own: macOS keeps its settings in your user folder.
2. Open it once, then go to *System Settings → Privacy & Security* and click *Open Anyway*.
3. macOS asks for permission to **record system audio**: allow it, otherwise the meter stays empty.

**Update:** quit Live Meter and replace the app. **Uninstall:** turn off the start at login, quit and move the app to the Trash.

## Using it

- **Left-click** the tray or menu bar icon: settings window.
- **Right-click**: *Show overlay*, *Settings...*, *Exit* / *Quit*.
- **Shortcut:** click the shortcut button in the settings and press the new combination (at least
  one modifier such as Ctrl, Alt, Shift or Win/⌘, or a single F key). Esc cancels. If another
  program already uses the combination, Live Meter keeps the previous one and says so.
- The overlay sits in the chosen corner of the screen with the active window. It looks like the
  input levels of [Virtual Surround Host](https://github.com/lumen-tools/Virtual-Surround-Host): the
  same channel names and order (L, R, C, Lfe, Lss, Rss, Lrs, Rrs for 7.1; Ls, Rs for 5.1), blue
  bars from -60 dB to 0 dB and the same calm release. The header shows the device and its speaker
  setup (Stereo, 5.1, 7.1, 7.1.4 ...), or its number of channels if it has no usual setup.
- **With Virtual Surround Host:** while [VSH](https://github.com/lumen-tools/Virtual-Surround-Host)
  (3.0.6 or newer) runs and records the measured device (e.g. *Hi-Fi Cable Input* or
  *BlackHole 16ch*), a line below the bars shows its channel routing: *VSH: Standard channel
  routing*, *VSH: Side/Rear swapped* or *VSH: Custom channel routing*. The bars always show the
  channels as they arrive, before VSH's routing. Without VSH the line is not shown.
  [Sidebar](https://github.com/lumen-tools/Sidebar)'s surround tells Live Meter the same way; the
  line then starts with *Sidebar:* instead of *VSH:*. The same goes for *Skylight Horizon 360*
  (0.3.0 or newer). Newer versions of all three also tell where they play to: it is shown below the
  device's name (*→ Headphones*).
- **Mac:** if the device has a speaker setup in *Audio MIDI Setup* (*Configure Speakers*), only the
  channels with a speaker are shown – e.g. BlackHole 16ch set up as 7.1 shows 8 bars, not 16.

## Show in RTSS (Windows)

With **Show in RTSS** switched on in the settings, Live Meter puts the meter into the overlay of
[RivaTuner Statistics Server](https://www.guru3d.com/download/rtss-rivatuner-statistics-server-download/) (RTSS), next to
whatever layout is loaded there, for example
[MangoHud RTSS Overlays](https://github.com/lumen-tools/MangoHud-RTSS-Overlays). To see the meter only there, hide Live
Meter's own overlay (right-click the tray icon, untick *Show overlay*) and leave it running.

Good to know:

- RTSS has to run with its overlay switched on (*Show On-Screen Display*), and Live Meter has to run too: RTSS itself
  cannot measure sound.
- In a game with RTSS's overlay the meter is drawn there instead of in Live Meter's window. Everywhere else the window
  shows as usual, unless it is hidden. *Position* and *Size* work for both. The shortcut shows and hides only the
  window. If the layout already has something in that corner, choose another *Position*.
- It always has eight channels: with stereo only L and R move. The lines with the output and the channel routing
  (*VSH: Side/Rear swapped*, *Skylight: ...*, *Sidebar: ...*) are the same, a little shorter.
- The colours and rounded corners look best with RTSS 7.3.7 or newer and a layout with locked settings, as the MangoHud
  RTSS Overlays are. RTSS draws only plain letters, so *Kopfhörer* becomes *Kopfhoerer*.
- While [Sidebar](https://github.com/lumen-tools/Sidebar) shows its own live meter in RTSS, Live Meter adds no second one.

## Known limitations

- **Lossless Scaling and fullscreen games (Windows):** installed with the setup, the overlay uses
  Windows' **UIAccess** layer (as the on-screen keyboard): it stays above Lossless Scaling's picture
  while it scales a game, and above most fullscreen games (games that present past the compositor,
  like RDR2 in fullscreen, still cover it). Windows grants it only to a
  signed program in Program Files started through the shell: each build signs with its own
  certificate and deletes its private key right after; the setup trusts that certificate and the
  uninstall removes it. `Live Meter.exe` starts `LiveMeterUIAccess.exe`, or shows the meter itself
  if Windows refuses. The **portable** `Live Meter.exe` has no UIAccess: games in true exclusive
  fullscreen cover it, borderless and most fullscreen games on Windows 10/11 work.
- **Mac:** needs macOS 14.2 (Sonoma) or newer, because only then can apps record what is played to
  an output device.

## Build

- **Windows** (cross-compiled on Linux with MinGW-w64): `./build.sh`, result `build/Live Meter.exe`
  (and `LiveMeterUIAccess.exe`); then `./build-setup.sh` (openssl, osslsigncode, nsis) for
  `build/Live Meter Setup.exe`.
- **Mac** (Xcode command line tools): `./build-mac.sh`, result `build/Live Meter.app` and
  `build/Live Meter macOS.zip`.

## License

MIT, see [LICENSE](LICENSE). Not affiliated with VB-Audio, Existential Audio (BlackHole), Microsoft
or Apple.
