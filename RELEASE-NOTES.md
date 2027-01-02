# Release notes - Harald 0.2

**Upgrading from 0.1:** run the installer and restart the Amiga.

## Bug fixes

* **`harald start` no longer crashes on an Amiga without Emu68** (a Vampire, say) that has an
  old `gic400.library` in `LIBS:`.
* **Headphones or a speaker that were disconnected play again** when the next program starts to
  play. Before, there was no sound until they connected by themselves or the stack was restarted.
* **A speaker that is switched off and on again while something plays** is heard again a few seconds
  after it connects. Before, it connected but stayed silent until the program was started again.
* **After you forget the headphones or speaker in use,** the next program that plays uses another
  paired one. Before, there was no sound.
* **Changing to other headphones or another speaker while something plays** ("Play sound here" in
  the Prefs program) moves the sound there. Before, it stopped until a program started to play again.
* **`dtoverlay=disable-bt` or `dtparam=krnbt=off` in the Pi's `config.txt` now keeps Harald off the
  built-in chip too.** Before, `btuart.device` started and tried to use the chip anyway.
* **If the built-in chip is no longer found after this update,** the Raspberry Pi firmware files on
  your SD card may be old ones that leave Bluetooth off. Add `dtparam=krnbt=on` to `config.txt`, or
  update those files.

* **Keyboards work with an `input.device` older than AmigaOS 3.2's,** dead keys and the repeat of a
  held key included. Before, only Caps Lock and some media keys arrived. Harald is still made for
  AmigaOS 3.2 and tested there.

# Release notes - Harald 0.1

## Since 0.1, not released yet

* **The built-in chip of the Raspberry Pi 5, CM5 and Pi 500** (`btuart.device`), under an
  Emu68 built for them (tested with 1.1.0-beta.2). On a CM5 Lite a speaker was paired and
  played to; keyboards and mice have not been tried there yet. The Pi 5 and Pi 500 are
  untried, and so are the first Pi 5 boards (BCM2712 stepping C0), whose pin settings come from
  documentation. These boards need no `mailbox.resource`: the CM5 Lite played without it.
* **Starting a controller** waits a tenth of a second after resetting it, which a Raspberry
  Pi's built-in chip needs just after power-up.

## Harald 0.1

The first release. Harald is a wireless host stack for AmigaOS 3.2: it works with Bluetooth
keyboards, mice and headphones, through a USB adapter or the built-in chip of a Raspberry Pi 4
or CM4. Install it with the Installer script in the archive; `Harald.readme` has
the details.

**Needs:** AmigaOS 3.2 and a 68020 or better, and one of:

* a USB adapter, with the Neptune USB stack 6.4 or newer. After installing Neptune, open
  Neptune USB once and save, so that its `bthci.usbclass` loads at every start;
* the built-in chip of a Raspberry Pi 4 or CM4 under Emu68 (PiStorm).

The firmware for both is in the archive. MUI 3.8 or newer for the Prefs program, AHI for sound.

## What works

Tested on a CM4 PiStorm, with a Realtek RTL8761B USB adapter and with the CM4's built-in chip:

* **The Prefs program (`SYS:Prefs/Harald`):** shows the adapter and the devices, searches,
  pairs, connects, disconnects and forgets. Pairing questions (accept, compare a number, type a
  number or a PIN) are asked by a small window of their own.
* **Two adapters at once,** a USB one beside the built-in chip: the Prefs program then offers
  an "Adapter" chooser and works with the adapter chosen there. The USB adapter can be pulled
  and plugged back while the stack runs.
* **Pairing a phone,** by comparing a number. The pairing stays after a restart. Harald has
  nothing to use a phone for yet.
* **A keyboard with a low-energy (LE) connection:** pairing, typing, the lights (Caps Lock and
  the others), and connecting again by itself after the keyboard was switched off and on.
* **Headphones:** sound from any program that plays through AHI, with the AHI mode
  `Harald:HiFi 16 bit stereo++`. The volume is the headphones' own: change it on them or with
  the slider the Prefs program shows for them.
* **The `harald` command** in the Shell: `start`, `stop`, `list`, `pair`, `services`, `gatt`,
  and `trace`, which records the traffic to a file for a bug report.
* **The SDK** (optional): the headers and the FD file of `harald.library`, for programs that
  want to use it.

## Not tried yet

The code for these is there and passes automated tests against simulated devices, but nobody
has tried them with a real device yet:

* keyboards and mice of the Classic kind (not LE);
* LE mice;
* a speaker, and several paired headphones or speakers with the choice between them ("Play
  sound here" in the Prefs program).

They may work; they may not. Reports are welcome.

## Good to know

* **The built-in chip** (`btuart.device`) has been tested on a CM4 only, not on a Raspberry
  Pi 4.
* **A pairing belongs to the adapter it was made through:** pair a device through each adapter
  you want to use it with.
* **Other Realtek adapters are untried.** The firmware for the RTL8761A and RTL8761CU is
  included, but only the RTL8761B has been tested.

`Harald.readme` lists the known limits and what is not supported yet: the headphones' buttons,
serial port, networking, MIDI, and the built-in chips of the Raspberry Pi 5, 3 and Zero 2 W.

## Notices

Harald has not been through Bluetooth qualification. Anyone who sells a product that contains
it is responsible for qualifying that product with the Bluetooth SIG. Harald is released under
the Mozilla Public License 2.0.
