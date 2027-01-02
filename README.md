# Harald

Harald is a wireless host stack for AmigaOS 3.2 on the 68k. It works with Bluetooth keyboards,
mice, headphones and speakers, through a USB adapter on the
[Neptune](https://github.com/rondoval/neptune-usb-stack) USB stack or through the built-in chip
of a Raspberry Pi 4, CM4, Pi 5 or CM5 in a PiStorm. It is written from the public specifications and
released under the Mozilla Public License 2.0.

This is release 0.2. [RELEASE-NOTES.md](RELEASE-NOTES.md) says what has been tried
with real devices and what has not: please read it.

## What it does

- **Keyboards and mice,** Classic and low-energy (LE), work as the Amiga's own: keys, the
  keyboard's lights, the pointer, buttons and wheel.
- **Headphones and speakers** play what programs play through AHI.
- **Searching, pairing and connecting,** from the Prefs program or the Shell. Pairings are
  kept, and a paired keyboard or mouse that comes back connects again by itself.
- **`harald.library`** lets other programs use the stack: adapters, devices, pairing, L2CAP
  channels, SDP and GATT. Its SDK is in the archive.

## Requirements

- AmigaOS 3.2 and a 68020 or better.
- A controller, one of:
  - a USB adapter, with the Neptune USB stack 6.4 or newer: its `bthci.usbclass` carries the
    adapter's traffic. After installing Neptune, open Neptune USB once and save, so that the
    class loads at every start.
  - the built-in chip of a Raspberry Pi 4, CM4, Pi 5, CM5 or Pi 500 under Emu68 (PiStorm),
    through Harald's own `btuart.device`. It needs `devicetree.resource`, an interrupt library
    (`interrupt.library`, or `gic400.library` where Emu68 has none) and, on the Pi 4 and CM4,
    `mailbox.resource`, which Emu68 provides. The Pi 5, CM5 and Pi 500 need an Emu68 built for
    them (tested with 1.1.0-beta.2).

  The firmware these controllers need is in the archive, and the Installer copies it to
  `DEVS:Firmware/`.
- MUI 3.8 or newer, for the Prefs program only.
- AHI, for sound only.
- Installer 43.3 or newer, which AmigaOS 3.2 has.

## Installing

There are three archives, one for each CPU: 68020, 68040 and 68060. Take the one for yours.

Double-click `Install-Harald`, or run `Installer Install-Harald` in a Shell. The script says
what the system lacks, but installs anyway: the missing parts can be added later. It copies:

| What | Where |
|---|---|
| `harald.library` | `LIBS:` |
| `Harald`, the command | `C:` |
| the services `HaraldHID`, `HaraldAgent` and `HaraldAudio` | `DEVS:Harald/Services/` |
| `btuart.device`, if you say yes | `DEVS:Harald/Transports/` |
| the controllers' firmware | `DEVS:Firmware/` |
| `Harald`, the Prefs program, with its icon | `SYS:Prefs/` |
| `harald.audio` and its mode file `HARALD`, if `DEVS:AHI` exists | `DEVS:AHI/` and `DEVS:AudioModes/` |
| the SDK, if you say yes | a drawer `HaraldSDK`, where you choose |

It can also add the line `C:Harald >NIL: start` to `S:User-Startup`, between `;BEGIN Harald`
and `;END Harald`; it asks first, except at the Novice level. The line must come after
Neptune's start line, if you have one: the adapter has to be there when Harald starts.

Installing over Harald replaces its files with the archive's; when an installed file is newer,
the Installer asks first. Your pairings in `DEVS:Harald/bonds` are kept. Reboot afterwards: the
old library stays in memory until then.

## First steps

1. If the stack is not running, start it: `harald start` in a Shell, or the Start button of
   the Prefs program, `SYS:Prefs/Harald`.
2. Put the device in pairing mode; its manual says how.
3. In the Prefs program, press Search: the device appears in the list. With more than one
   adapter, first choose one under "Adapter" at the top.
4. Select the device and press Pair. HaraldAgent asks what the device needs asked: to accept,
   to compare a number, or to type a number or a PIN.

A keyboard or mouse works at once. Connect, Disconnect and Forget are in the same window, and a
double click on a device shows what is known of it.

## Sound

In a player or in AHI's preferences, choose the AHI mode `Harald:HiFi 16 bit stereo++`. The
headphones or speaker are connected to when the sound starts.

The volume is the headphones' own: set it on them, or with the slider in the window that a
double click on them opens. AHI's output volume is not passed on. With several headphones or
speakers paired, double-click the one to play on and press "Play sound here".

## The programs

- **Harald,** the Prefs program, lists the adapter and its devices: the paired and connected
  ones first, then those a search hears, with their type (Classic or LE), kind, status and
  signal. "List devices without a name too" shows the rest, and a device the last search did
  not hear leaves the list. The log at the bottom says what happened, and can be saved.
- **The services** in `DEVS:Harald/Services/` run while the stack runs: `harald start` and the
  Prefs program start them with it, and they end when it stops.
  - **HaraldHID** makes paired keyboards and mice work through `input.device`.
  - **HaraldAgent** asks the pairing questions, in a small window that needs no MUI. A question
    that is not answered in time counts as a refusal.
  - **HaraldAudio** plays AHI's sound on the headphones or speaker, with the AHI driver
    `harald.audio`.
- **`harald`,** the command, does the same from a Shell:

  | Command | What it does |
  |---|---|
  | `harald start` | start the stack and its services |
  | `harald stop` | stop them |
  | `harald list [DISCOVER]` | the adapters and the devices; `DISCOVER` searches |
  | `harald pair <address> [FORGET] [YES] [PIN=<code>]` | pair with a device, or forget it |
  | `harald services <address> [SERVICE=<hex>]` | what a device offers |
  | `harald gatt <address> [READ=<handle>]` | what an LE device's attribute server holds |
  | `harald trace <file>`, `harald trace OFF` | record the traffic to a file, for a bug report |

## Where things are

| Path | What |
|---|---|
| `DEVS:Harald/bonds` | your pairings and their keys |
| `DEVS:Harald/Services/` | the services |
| `DEVS:Harald/Transports/` | `btuart.device` |
| `DEVS:Firmware/` | the controllers' firmware |
| `ENVARC:Harald/audio-sink` | the headphones or speaker chosen for sound |

A trace holds everything that passed, the keys of a pairing made while it ran included: do not
publish a trace that covers a pairing you still use.

## Known limits

- **Sound is encoded as SBC only,** the codec every headphone must understand. aptX, AAC, LDAC
  and the like are not offered.
- **The headphones' play, pause and skip buttons do nothing yet.** Their volume works.
- **LE pairing is the older, legacy method.** A device that insists on LE Secure Connections
  cannot be paired.
- **USB adapters: only the Realtek RTL8761B has been tested.** The firmware for the RTL8761A
  and RTL8761CU is included. An adapter that needs no firmware should work too; one that needs
  firmware Harald does not know will not start.
- **The built-in chip has been tested on a CM4 and a CM5 Lite,** not on a Raspberry Pi 4,
  Pi 5 or Pi 500. On the CM5 Lite a speaker was paired and played to; keyboards and mice
  have not been tried there yet. The first Raspberry Pi 5 boards (BCM2712 stepping C0) are
  untried: their pin settings come from documentation, not from a board.

## Not supported yet

Planned:

- **The headphones' buttons** (AVRCP): play, pause, skip.
- **Serial port** (RFCOMM, SPP): serial links to phones, GPS receivers, modules.
- **Networking** (PAN): a network connection through a phone or an access point.
- **LE Secure Connections** pairing.
- **The built-in chips of the Raspberry Pi 3B, 3B+, 3A+ and Zero 2 W:** their firmware is
  already in the archive, but we have none of these boards. It needs somebody who has one and
  is willing to test.

Perhaps one day:

- **MIDI** over LE.
- **Hands-free and headset use** (HFP, HSP): a headset's microphone, phone calls.
- **Game controllers.**
- **File transfer** (OBEX).
- **LE Audio,** and codecs other than SBC.
- **The Amiga as the device:** as a speaker for a phone's music, or as a keyboard or mouse for
  another computer.

## Removing Harald

Run `harald stop`, then delete:

- `LIBS:harald.library` and `C:Harald`
- the drawers `DEVS:Harald/Services` and `DEVS:Harald/Transports`
- in `DEVS:Firmware`, the four `BCM43#?.hcd` files and the six `rtl8761#?` files
- `SYS:Prefs/Harald` and `SYS:Prefs/Harald.info`
- `DEVS:AHI/harald.audio` and `DEVS:AudioModes/HARALD`
- the `HaraldSDK` drawer, if you installed it
- `ENVARC:Harald` and `ENV:Harald`

and the lines from `;BEGIN Harald` to `;END Harald` in `S:User-Startup`. `DEVS:Harald/bonds`
holds your pairings: delete it, and `DEVS:Harald` with it, only if you want to forget them all.

## Building

Docker is the only requirement; the toolchain comes as a container image.

```sh
git submodule update --init
./build.sh --install               # result in ./install
tests/run.sh host                  # the tests that need no Amiga
BACKEND=off ./build.sh --package   # result: build/Harald-<version>-<cpu>-<date>.lha
```

`CPU=68040` or `CPU=68060` builds for those; the default is a 68020. The Prefs program is built
against the MUI SDK's headers: those in `../MUI5/SDK/MUI/C/include` beside this checkout
(`HARALD_MUI_SDK` names another place), or else the ones the image carries. Without them the
build says so and leaves the Prefs program out.

`--package` stages `./install` and runs `scripts/package.sh`, which makes the archive from it,
`dist/` and `firmware/`. A build whose debug log is not `off` gets the log's backend in the
archive's name. Nothing is uploaded.

## Notices

- Harald has not been through Bluetooth qualification. Anyone who sells a product that contains
  it is responsible for qualifying that product with the Bluetooth SIG.
- The controller firmware in `firmware/` is not part of Harald and not under its licence: each
  file is its maker's binary, passed on unchanged under the maker's terms
  ([firmware/README.md](firmware/README.md)).
- The Bluetooth word mark and logos are trademarks of Bluetooth SIG, Inc. Harald is not
  affiliated with or endorsed by the Bluetooth SIG.

## Licence

Mozilla Public License 2.0, see [LICENSE](LICENSE). The HID report parser it contains,
hid-parser, is under the same licence.
