# Harald's tests

The suite builds on emu68-common's test harness (`external/emu68-common/testing/README.md`): the
`emu68test` package, the output grammar (`Emu68Common::kv`) and the step loop of a logic program
(`Emu68Common::logic`).

```sh
./build.sh              # the m68k logic programs are part of the build
tests/run.sh host       # the logic tier and the gates; no Amiga
tests/run.sh host -k realtek            # pytest's options pass through
HARALD_TEST_JOBS=0 tests/run.sh host --pdb   # one test after the other
```

The tests run side by side on half the processors, so none may depend on another or write outside
its own drawer. `HARALD_TEST_JOBS` sets another number.

The tests of what the device tree says need `dtc` (Debian and Ubuntu: `device-tree-compiler`), and
fail without it.

## Tiers

| Tier | What | Where |
|---|---|---|
| logic | The core's own sources with a scripted controller behind them, and the HID host's with a scripted platform around them. Every test runs twice: the m68k build under vamos (the gate) and a native build with the host's sanitizers. LogicBoard and LogicUart have the m68k build alone | `logic/` |
| gates | A kernel-doc comment on every function, the complexity limit, a test for every item of the interfaces that `gates/test_gates.py` lists, and no peripheral's address in the source | `gates/` |

A hardware tier is not written yet. Its first rig is: `rig/HciTest.c` (built as
`build/tests/rig/HciTest`, never installed) opens a transport unit as a stack would, sends Reset
and Read Local Version Information, and prints the answers and the transport's counters in the
suite's grammar. Run it on the Amiga with the stack stopped: `HciTest DEVICE=bthci.device UNIT=0`.

## The logic tier

`logic/core.c` is LogicCore: the core, a controller that answers from a script, and time moved by
hand. Its header lists the steps. A test gives it a script and judges what it printed after each
step: the state, the packets the core sent, the events it posted.

`logic/bonds.c` is LogicBonds: the bond file's encoder and decoder (`library/bonds.c`) with a
table to fill; the `bonds` fixture runs it. Images go in and out as hex.

`logic/hid.c` is LogicHid: the HID host (`hid/host.h`, with the report descriptor parser of
`external/hid-parser`) and a platform that does what the script says: every call the host makes
and every input event is printed after the step that caused it. The `hid` fixture runs it;
`logic/hidsupport.py` builds report descriptors, service records and the bond block from their
specifications, and has the scripts that connect a device. `logic/hidgattsupport.py` does the
same for LE devices (HID over GATT, `test_hid_le.py`): an attribute database laid out as the HID
Service lays one out, the requests the host's discovery makes with their answers in order, and
the LE bond block. `test_hid_amiga_keys.py` checks the table of Amiga raw key codes through the
same program.

`logic/words.c` is LogicWords: what the programs with windows say of a device (`tools/words.c`),
each step one call; the `words` fixture runs it. Texts go in and out as hex.

`logic/crypto.c` is LogicCrypto: the Security Manager's arithmetic (`core/aes.c`, `core/smp_crypto.c`),
each step one call; the `crypto` fixture runs it. Octets go in and out as hex.

`logic/sbc.c` is LogicSbc: the SBC encoder (`audio/sbc.c`), each step one call or a run of frames;
the `sbc` fixture runs it. Samples and frames go in and out as hex. `logic/sbcsupport.py` is a
reference written from A2DP Appendix B alone, in floating point: the frame parser with the CRC and
the bit allocation, the decoder, and an encoder whose round trip the fixed-point one must match.

`logic/avdtp.c` is LogicAvdtp: the audio source (`audio/source.h`: AVDTP and A2DP stream set-up and the
media packet's headers) with a platform that does what the script says, and time moved by hand. Every
call the source makes is printed after the step that caused it. The `avdtp` fixture runs it;
`logic/avdtpsupport.py` builds and reads AVDTP signals, SBC codec information and service records from
the specifications, and has the scripts that take a sink through the set-up.

`logic/remote.c` is LogicRemote: the remote control (`audio/remote.h`: AVRCP over AVCTP, buttons and
absolute volume) with a platform that does what the script says, and time moved by hand; every call
the remote makes is printed after its step. The `remote` fixture runs it; `logic/remotesupport.py`
builds and reads the AVCTP and AVRCP messages and the service records from the specifications.

`logic/player.c` is LogicPlayer: the player (`audio/player.h`, with the encoder and the media packets
of the audio source) and a platform send function whose answer (done, full or failed) the script
gives. Sound goes in as hex; every packet the player handed the platform is printed whole after the
step that made it, with the player's counters and its queue. The `player` fixture runs it;
`logic/playersupport.py` has the steps, the formulas for what a configuration must give, and reads
the packets with the references of `sbcsupport.py` and `avdtpsupport.py`.

`logic/service.c` is LogicService: the audio service's decisions (`audio/service.h`: the sink, the
player's start and stop, the volume) with the real source, remote control and player, and a stack
that knows the devices the script says. Every call the service makes to change something is printed
after its step. The `service` fixture runs it; `logic/servicesupport.py` has the devices and the
scripts that take a sink to a stream and to its volume.

`logic/board.c` is LogicBoard: what `btuart.device` takes from the device tree
(`transport/btuart/board.c`, `bcm2835.c`, `bcm2712.c`), and what it writes to the pin controller and asks of
`mailbox.resource`. It runs under vamos only, as `board.c` talks to exec and the two resources. The
harness serves the tree. The CM4's, a Pi 3's and a Pi 5's, each in today's form and as an Emu68
that follows the device tree contract gives it, are emu68-common's; `trees/` holds our own, each
the CM4's or the Pi 5's with a few things changed. `test_board.py` has the `board` fixture and the
expected values.

`logic/uart.c` is LogicUart: `btuart.device`'s back end for the 16550 (`transport/btuart/ns16550.c`) over
a model of that UART. `test_uart.py` has the `uart` fixture. The back end for the PL011 (`pl011.c`) has no
such test: it is tried on hardware only.

- `logic/conftest.py` has the `core` fixture: `core(*steps)` returns the state after each step.
  `{dir}` in a step stands for the test's own drawer (`core.dir`), for the files a step names.
- `logic/support.py` has what tests share: `Step`, the packet builders, and `Controller`, whose
  `answers()` script a controller's replies to the whole bring-up.
- `logic/sdpserversupport.py` plays a device that asks the core's SDP server (`test_sdp_server.py`):
  its requests and its reading of the answers, from the specification. A `Conversation` runs the
  steps again for each request, as a continuation state is known only from the run before; the
  `ask` step prints what the core answered whole.
- The native program is built by `run.sh` into `tests/.host` from `host/CMakeLists.txt`, with the
  same source list as everything else (`core/sources.cmake`). `host/include` (at the top of the
  repository) holds the Amiga types for it.
- A logic program is checked against its sources: after a change to the C, `./build.sh` first, or
  the vamos half fails as stale.

Rules for a test:

- Its name is a sentence. It carries `@pytest.mark.covers(...)` with the items it covers; the gate
  fails for an item no test covers and writes `TRACEABILITY.md`.
- What a packet must look like comes from the specification (`specs/`), not from the code under
  test.
- Test C is under the same gates as the rest.

## The gates

`gates/test_gates.py` names the folders that are ours to gate. A function over the complexity
limit of 10 needs an entry in `complexity-allow.txt`, at most 15, with its reason.

A hexadecimal number from `0x80000000` on in a source may be a peripheral's address, which has to
come from the device tree. One that is none goes into `address-literals.txt` at the top of the
repository, with its reason; emu68-common's `scripts/address-literal-check.py` does the check.
