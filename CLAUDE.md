# CLAUDE.md

Harald is a Bluetooth host stack for AmigaOS 3.2 on m68k, in C. It reaches a controller through a
transport driver: a USB adapter through Neptune's `bthci` class, or a Raspberry Pi's built-in chip
through its own `btuart.device`.

## Rules

- **Clean room.** The only sources are `specs/` and `docs/device-behaviour/`. Never read Linux's
  Bluetooth or HID code, BlueZ, PipeWire's Bluetooth module, BTstack, AROS's Bluetooth code or any
  other GPL, LGPL or non-commercial Bluetooth source, not even to verify a plan. A hook refuses such
  paths; do not work around it. New device facts come from our own hardware or from a separate
  reader session the user sets up. (`bluez-firmware` is allowed: binaries and licences, no code.)
- **Git is the user's.** Never stage, commit or push.
- **`specs/` is never committed, quoted at length or redistributed.**
- **Firmware is other people's.** Never change a binary in `firmware/` or put it under MPL; add one
  only with its licence text.
- **No Bluetooth name or logo as branding** in binary names, the GUI or the docs' titles.
- **Submodules** (`external/`) are changed in their own repositories, never from here.
- **`docs/design.md` is the design;** section 10 lists the decisions. Ask before departing from it.
  `docs/` and `specs/` are local and git-ignored: a fresh clone has neither.

## Build and test

```sh
./build.sh              # container build; --install stages ./install, --package makes the .lha
tests/run.sh host       # the logic tier and the gates (tests/README.md)
```

- Run both after editing C. The build uses `-Werror`.
- `CPU=68020|68040|68060` (default 68020; a change needs a fresh `build/`) and
  `BACKEND=pistorm|serial|off`, where `Kprintf` goes (default `pistorm`; releases use `off`).
- There is one build directory, `build/`: no variants, and never a host `cmake` on it.

## Code

- gnu23, 4 spaces, braces on their own line, `/* */` comments only, lines up to 120 columns. The
  first line of every source file is `/* SPDX-License-Identifier: MPL-2.0 */`.
- Declare at first use. Full-word names. `return x;`. One `case` label per line. Amiga types.
- Kernel-doc on every function, a trailing comment on every struct field. The gates check the
  kernel-doc and the cyclomatic complexity: at most 10, or up to 15 with an entry and its reason in
  `tests/complexity-allow.txt`.
- No magic numbers. Enums have a fixed underlying type.
- Hardware addresses come from the device tree, never from a literal. `btuart.device` takes a node
  only if `CDT_IsAvailable()` allows it and a pin only if `CDT_IsPinFree()` does.
- Wire formats: packed structs with `le16()`/`le32()` for fixed layouts, length checked first; the
  bounds-checked reader for the rest.
- No writable global data in `harald.library`: the link fails on it.
- The portable code is what `tests/host/CMakeLists.txt` builds: `core/`, parts of `hid/` and
  `audio/`, `library/bonds.c`, `tools/words.c`, `prefs/listing.c`, `h4.c` and `ring.c`. It makes no
  operating-system calls and cannot include emu68-common's helpers. Everything else uses those
  (`external/emu68-common/include`) instead of writing its own.
- The core has no clock. Whoever waits calls `core_time()` first thing after the wait, then hands it
  the packets.
- Shared test code belongs in emu68-common's harness, not here.

## What changes together

- **Behaviour:** `RELEASE-NOTES.md`, written for users, says what works and what was tested.
- **`README.md` and `dist/Harald.readme`** carry the same text, in Markdown and in plain text of 78
  columns.
- **A file the Installer copies:** `REQUIRED` in `scripts/package.sh`, `dist/Install-Harald`, and
  the lists of files copied and files to delete in both readmes.
- **A firmware file:** its licence, a row and a checksum in `firmware/README.md`, `FIRMWARE` in
  `scripts/package.sh`, `dist/Install-Harald` and both readmes.
- **A board for `btuart.device`:** its device tree (emu68-common's `tests/trees`; `tests/trees` has
  variants of them), `tests/logic/test_board.py`, both readmes, `dist/Install-Harald`,
  `firmware/README.md` and the release notes.
- **A new call of an interface:** a test that names it with `@pytest.mark.covers`.
- **The version** is `project(VERSION)` in the top-level `CMakeLists.txt`. Two texts repeat it: the
  line "This is release" in `README.md` and the first heading of `RELEASE-NOTES.md`.

## Finding things

- **What each file does:** the top of `core/core_private.h`, `library/harald_private.h` and
  `transport/btuart/btuart.h`. `hid/host.h` and `audio/service.h` describe the portable parts of
  those services.
- **The interfaces:** `include/libraries/harald.h` (clients) and `include/devices/hcitransport.h`
  (transports).
- **A specification section:** search `specs/md/OUTLINE.md` for its title or number; it gives
  `file:line`. HCI, L2CAP and SDP numbers are extracted in `specs/notes/`.
- **How real controllers and devices behave:** `docs/device-behaviour/README.md`.
- **Looking at hardware on the Amiga:** the programs in `tests/rig/`, built but never installed.
