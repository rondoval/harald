# CLAUDE.md

Guidance for coding agents working in this repository. `AGENTS.md` is a symlink to this file.

## What this repo is

**Harald** - a Bluetooth host stack for AmigaOS 3.2 on m68k (GCC 16.2, NDK 3.2, cmake), written
from the Bluetooth specifications, MPL-2.0. It reaches a controller through a transport driver:
a USB dongle through Neptune's `bthci` class, or the Raspberry Pi 4 / CM4 onboard controller
through its own `btuart.device` (`transport/btuart`).

What works, what was tested and what is not tried yet is in `RELEASE-NOTES.md`; keep it true
when behaviour changes, and write it for users. `README.md` and `dist/Harald.readme` (the
archive's) carry the same text, one in Markdown, one in plain text of 78 columns; only the
archive's header and the README's build section differ. Change both together. The version is
`project(VERSION)` in the top-level `CMakeLists.txt` and nowhere else.

`docs/` (the design, its decisions and the device-behaviour notes) and `specs/` (the
specifications) are local folders, git-ignored: a fresh clone has neither. Where they exist,
`docs/design.md` is the design and its section 10 lists the decisions; ask before departing
from it.

## Rules

- **Clean room.** Harald is written from the specifications (`specs/`) and
  `docs/device-behaviour/` only. The one exception is the firmware-only repository
  `bluez-firmware`, which holds binaries and their licences, no code. Never read Linux's Bluetooth or HID code, BlueZ, PipeWire's
  Bluetooth module, BTstack or any other GPL, LGPL or non-commercial Bluetooth source, not even
  to verify a plan. A hook refuses such paths; do not work around it. New device facts come
  from our own hardware observation or from a separate reader session the user sets up.
- **No code from AROS.** Do not open its Bluetooth source.
- **`specs/` is never committed, quoted at length or redistributed.**
- **Firmware is other people's.** `firmware/` holds the controllers' firmware as the makers ship
  it, each under its own licence (`firmware/README.md`): never change a binary, never put it under
  MPL, and add a file only with its licence text. It is read from `DEVS:Firmware/` at run time.
- **No Bluetooth name or logo as branding** in binary names, the GUI or the docs' titles.
- **Every source file starts with `/* SPDX-License-Identifier: MPL-2.0 */`.**
- **Git is the user's.** Never stage, commit or push.

## Build

```sh
./build.sh              # container build (image pulled on first use)
./build.sh --install    # ...and stage ./install
./build.sh --package    # ...and the archive build/Harald-<version>-<cpu>-<date>.lha (scripts/package.sh, dist/)
tests/run.sh host       # the logic tier and the gates (tests/README.md)
```

- **Knobs:** `CPU=68020|68040|68060` (default 68020, soft-float; the others use the FPU).
  `BACKEND=pistorm|serial|off` is where the few `Kprintf` lines go (default `pistorm`, Emu68's
  debug port; a release is built with `off`). The stack's own diagnostics are `harald trace`
  and the Prefs program's log, in every build.
- **After editing C:** build (it uses `-Werror`), then run `tests/run.sh host`. The gates fail
  a function without a kernel-doc comment or above the complexity limit, and a number that may
  be a peripheral's address: addresses come from the device tree (`address-literals.txt` lists the
  numbers that are none).
- **One build directory.** No `build-<variant>`; the native test programs go to `tests/.host`.
  Never run a host `cmake` on `build/`. Changing `CPU` needs a fresh `build/`.
- **`scripts/docker-build.sh`** owns the image tag and the configure line; `build.sh` and CI
  both go through it.
- **emu68-common** is the submodule `external/emu68-common`; the build compiles it first, into
  `build/emu68-prefix`. Never edit it or `external/hid-parser` from here: changes are made in
  their own repositories, then the submodule moves.
- **CI** (`.github/workflows`): `build.yml` builds the three CPUs and runs the host suite on
  every push and pull request; `release.yml` packages the three archives and makes the GitHub
  release when a `v*` tag is pushed.

## Adding things

- **A controller's firmware file:** the binary and its licence text into `firmware/`, a row and
  a checksum in `firmware/README.md`, its name in `FIRMWARE` in `scripts/package.sh`, and the
  lists in `dist/Install-Harald` and in both readmes.
- **A chip the core must set up:** a setup module beside `core/setup_realtek.c` and
  `core/setup_broadcom.c`, listed in `core/sources.cmake`, with logic tests on a scripted
  controller (`tests/logic/test_realtek.py` is the model).
- **A file the Installer copies:** `REQUIRED` in `scripts/package.sh`, the step in
  `dist/Install-Harald`, and the lists of what it copies and what to delete in both readmes.
- **A board for `btuart.device`:** what differs between boards is read from the device tree in
  `board.c` (UART, pins, power line, speed); a new kind of UART is a second `struct UartOps`
  beside `pl011.c`. A node is taken only if `CDT_IsAvailable()` says so and a pin only if
  `CDT_IsPinFree()` does; else the device does not start. The board's tree goes into
  `tests/logic/test_board.py`.
- **Something on the Amiga to look at hardware with:** the rig programs in `tests/rig/` are
  built, never installed. `HciTest` drives a transport unit with the stack stopped, `DtDump`
  prints the device tree, `PinPeek` the GPIO pins' functions and pulls, `AhiTone` plays a tone
  through an AHI mode, `LockWho` names who holds Intuition's and the layers' locks.

## Code

- gnu23, 4 spaces, braces on their own line, `/* */` comments only.
- Declare at first use. Full-word names. `return x;`. One `case` label per line.
- Kernel-doc on every function; a trailing comment on every struct field.
- No magic numbers. Enum values live in enum types with a fixed underlying type.
- Wire formats: packed structs with little-endian field types and `le16()`/`le32()` for fixed
  layouts, length checked first; one bounds-checked reader for variable-shape data.
- Functions stay below cyclomatic complexity 10; repeated logic becomes one helper.
- Amiga types everywhere. The core makes no operating-system calls.
- No writable global data in `harald.library`: state hangs off the library base. The link
  fails on any writable section.
- Use emu68-common's helpers instead of writing one (`memory.h`, `minlist.h`, `strutil.h`,
  `devtree.h`, `bcm_gpio.h`, `iomem.h`, `drv_timer.h`). The portable code, which also builds
  on the host (`core/`, the portable parts of `hid/` and `audio/`, `h4.c`, `ring.c`), cannot
  include them.
- The core has no clock: it knows the time it was last told. Whoever waits tells it the time
  first thing after the wait (`core_time()`), then hands it the packets.
- Tests build on emu68-common's harness (`emu68test`, `Emu68Common::kv`, `Emu68Common::logic`);
  shared test code belongs there, not in a harness of our own.

## Finding things

| Path | What |
|---|---|
| `docs/design.md` | The design and its decisions (local) |
| `docs/device-behaviour/` | How real controllers and devices behave; start at its README (local) |
| `specs/md/OUTLINE.md` | Every heading of every specification as `file:line` (local) |
| `specs/README.md` | How the specifications are laid out; `specs/fetch-specs.py` fetches them (local) |
| `firmware/` | The controllers' firmware and its licences; `README.md` lists each file |
| `dist/` | The Installer script, the readme template and the icons of the release archive |
| `include/devices/hcitransport.h` | The transport interface (design section 3), with the registry helpers |
| `include/libraries/harald.h` | The client interface |
| `core/` | The portable core: no operating-system calls. `core.h` is its interface, `core_private.h` its map, `sources.cmake` the one source list. LE: `le.c` (scanner, connections; its header comment says why a link waits for its device to advertise), `l2cap_le.c`, `att.c` + `gatt.c` + `att_wire.h`, `smp.c` + `smp_pdu.h` + `smp_crypto.c`, `aes.c`, `hci_le.h` |
| `library/` | `harald.library`: the stack process, sessions, handles, pairing, channels, service queries and watches, requests to LE devices' attribute servers (`gatt.c`), the bond file, the trace. `harald_private.h` is its map. A device and a bond are named by address and kind (`enum CoreAddressKind`) |
| `hid/` | The HID service, BR/EDR and LE (HID over GATT, `gatt.c`): `host.h` is the portable host's boundary (protocol, record, cache, input translation, the Amiga key table), `main.c` the Amiga program around it |
| `audio/` | The audio service. Portable parts, each with its boundary header: `sbc.h` (the SBC encoder, integer only), `source.h` (the A2DP source: AVDTP in both roles, media packet headers, its service record), `remote.h` (AVCTP and AVRCP: the sink's volume and buttons), `player.h` (sound to frames to packets, the queue), `service.h` (which sink, when it is connected to, the volume; it owns the other parts). `main.c` is the Amiga program `HaraldAudio` around it; `link.h` is what passes between it and the AHI driver in `driver/` (`harald.audio`, `modefile.py` writes its mode file). `sources.cmake` and `remote_sources.cmake` are the source lists |
| `transport/btuart/` | `btuart.device`, the transport for the controller on a board's UART (Pi 4 / CM4; `DEVS:Harald/Transports`). `btuart.h` is its map. Portable and host-tested: `h4.c` (the line's framing), `ring.c` (rings of whole packets); `sources.cmake` lists them. `board.c` (what the device tree says) is tested over the boards' trees. Hardware: `pl011.c` behind `uart.h` (the UART back end), `unit.c` (opening, power and line changes), `stream.c` (the interrupt and what it shares with requests), `request.c` (the commands), `device.c`. No task: the interrupt does the work |
| `tools/` | `harald start`, `harald list`, `harald trace`, `harald pair`, `harald services`, `harald gatt` (an LE device's services and characteristics). `common.c` is what the programs share (the library, errors in words, running the services); `words.c` is portable: a device's address, name and kind in words, a pairing's outcome as a sentence |
| `agent/` | `HaraldAgent`, the built-in pairing requester: a service, Intuition and GadTools only. `requester.c` is its window, which never blocks |
| `prefs/` | `Harald`, the Prefs program (MUI 3.8 API, built against the MUI 5 SDK: `HARALD_MUI_SDK`). Every MUI call is in `gui.c`; never use the SDK's `MUI_NewObject()` (`mui.h` says why) |
| `tests/` | The suite; `tests/README.md`. `tests/rig/` holds the programs for looking at hardware on the Amiga |
| `host/include/` | The Amiga types for the native build of the core |
| `specs/notes/hci-reference.md`, `l2cap-sdp-reference.md` | HCI, L2CAP and SDP numbers and layouts, extracted from the specification (local, like `specs/`) |
| `external/emu68-common/` | Submodule: module layout, SFD generator, test harness |
| `external/hid-parser/` | Submodule: the HID report-descriptor parser |

To read a specification section: search `specs/md/OUTLINE.md` for its title or number, then read
the named file from that line. HCI commands and events are searchable by name.
