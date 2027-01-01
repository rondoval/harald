# SPDX-License-Identifier: MPL-2.0
"""The code gates on Harald's own C (emu68test/gates.py), on every host run: a kernel-doc comment on
every function, the complexity limit, no peripheral's address in the source, and a test for every item of the
interfaces of the core, the HID host, the audio service and btuart.device. The submodules (external/) are not ours to gate."""
import re
import subprocess
import sys
from pathlib import Path

import pytest
from emu68test import trace
from emu68test.gates import Gates

pytestmark = pytest.mark.gates

TESTS = Path(__file__).resolve().parents[1]
ROOT = TESTS.parent
FOLDERS = ("agent", "audio", "core", "hid", "library", "include", "host", "prefs", "tools", "transport", "tests/logic",
           "tests/rig")
INHERITED = "0.0:"                 # no code predates the gate, so no ceiling is inherited
COMPLEXITY_LIMIT = 10              # without an entry in complexity-allow.txt
COMPLEXITY_ALLOWED = 15            # the highest ceiling an entry gives
SOURCES = sorted(path for folder in FOLDERS for path in (ROOT / folder).rglob("*.[ch]"))
GATES = Gates(ROOT, SOURCES, TESTS / "complexity-allow.txt", INHERITED, COMPLEXITY_LIMIT, COMPLEXITY_ALLOWED)
TRACEABILITY = TESTS / "TRACEABILITY.md"
ADDRESS_CHECK = ROOT / "external" / "emu68-common" / "scripts" / "address-literal-check.py"


def items() -> list[trace.Item]:
    """What the tests must cover: the platform's calls into the core, the events the core tells the
    platform, the HCI events it takes, the bring-up's commands, and the interfaces of the HID host, of the audio
    service's source, remote control, player and decisions, and of btuart.device's parts."""
    header = (ROOT / "core" / "core.h").read_text()
    listed = [trace.Item("core calls", name) for name in re.findall(r"^\w[\w \*]*?\b(core_\w+)\(", header, re.M)]
    listed += [trace.Item("core events", name) for name in re.findall(r"^    (CORE_EVENT_\w+),", header, re.M)]
    dispatch = (ROOT / "core" / "core.c").read_text()
    listed += [trace.Item("HCI events", name) for name in re.findall(r"^        \{(HCI_EVENT_\w+),", dispatch, re.M)]
    bringup = (ROOT / "core" / "bringup.c").read_text()
    listed += [trace.Item("bring-up commands", name)
               for name in re.findall(r"^    \{(HCI_\w+),", bringup, re.M) if name != "HCI_NO_OPERATION"]
    return listed + hid_items() + audio_items() + remote_items() + player_items() + service_items() +\
        transport_items()


def hid_items() -> list[trace.Item]:
    """What the tests must cover of the HID host: the platform's calls into it, the calls it makes, what it tells
    the platform of a device, and the functions of the key tables and of the keys typed."""
    header = (ROOT / "hid" / "host.h").read_text()
    listed = [trace.Item("HID host calls", name)
              for name in re.findall(r"^\w[\w \*]*?\b(hid_host_\w+)\(", header, re.M)]
    listed += [trace.Item("HID host ops", f"HidHostOps.{name}")
               for name in re.findall(r"^    \w+ \(\*(\w+)\)\(APTR context", header, re.M)]
    listed += [trace.Item("HID host notices", name)
               for name in re.findall(r"^    (HID_HOST_NOTICE_\w+),", header, re.M)]
    keys = (ROOT / "hid" / "amiga_keys.h").read_text()
    listed += [trace.Item("Amiga key calls", name) for name in re.findall(r"^\w[\w \*]*?\b(amiga_\w+)\(", keys, re.M)]
    typing = (ROOT / "hid" / "typing.h").read_text()
    listed += [trace.Item("typing calls", name) for name in re.findall(r"^\w[\w \*]*?\b(typing_\w+)\(", typing, re.M)]
    return listed


def audio_items() -> list[trace.Item]:
    """What the tests must cover of the audio source: the platform's calls into it, the calls it makes, and what it
    tells the platform of a device."""
    header = (ROOT / "audio" / "source.h").read_text()
    listed = [trace.Item("audio source calls", name)
              for name in re.findall(r"^\w[\w \*]*?\b(audio_source_\w+)\(", header, re.M)]
    listed += [trace.Item("audio source ops", f"AudioSourceOps.{name}")
               for name in re.findall(r"^    \w+ \(\*(\w+)\)\(APTR context", header, re.M)]
    listed += [trace.Item("audio source notices", name)
               for name in re.findall(r"^    (AUDIO_SOURCE_NOTICE_\w+),", header, re.M)]
    return listed


def remote_items() -> list[trace.Item]:
    """What the tests must cover of the remote control: the platform's calls into it, the calls it makes, and what it
    tells the platform of a device."""
    header = (ROOT / "audio" / "remote.h").read_text()
    listed = [trace.Item("remote calls", name) for name in re.findall(r"^\w[\w \*]*?\b(remote_\w+)\(", header, re.M)]
    listed += [trace.Item("remote ops", f"RemoteOps.{name}")
               for name in re.findall(r"^    \w+ \(\*(\w+)\)\(APTR context", header, re.M)]
    listed += [trace.Item("remote notices", name) for name in re.findall(r"^    (REMOTE_NOTICE_\w+),", header, re.M)]
    return listed


def player_items() -> list[trace.Item]:
    """What the tests must cover of the player: the platform's calls into it."""
    header = (ROOT / "audio" / "player.h").read_text()
    return [trace.Item("player calls", name) for name in re.findall(r"^\w[\w \*]*?\b(player_\w+)\(", header, re.M)]


def service_items() -> list[trace.Item]:
    """What the tests must cover of the audio service's decisions: the platform's calls into them and the calls they
    make."""
    header = (ROOT / "audio" / "service.h").read_text()
    listed = [trace.Item("audio service calls", name)
              for name in re.findall(r"^\w[\w \*]*?\b(audio_service_\w+)\(", header, re.M)]
    listed += [trace.Item("audio service ops", f"AudioServiceOps.{name}")
               for name in re.findall(r"^    \w+ \(\*(\w+)\)\(APTR context", header, re.M)]
    return listed


def transport_items() -> list[trace.Item]:
    """What the tests must cover of btuart.device: the calls of its framer, of its packet ring and of what
    reads the board."""
    listed = []
    for name, prefix in (("h4.h", "h4"), ("ring.h", "ring"), ("board.h", "board")):
        header = (ROOT / "transport" / "btuart" / name).read_text()
        listed += [trace.Item("transport calls", call)
                   for call in re.findall(rf"^\w[\w \*]*?\b({prefix}_\w+)\(", header, re.M)]
    return listed


def test_every_function_has_its_kernel_doc():
    assert GATES.kerneldoc_findings() == []


def test_every_function_stays_within_its_complexity_limit_and_the_allow_list_only_goes_down():
    assert GATES.complexity_findings() == []


def test_no_source_holds_a_peripheral_s_address():
    """An address comes from the device tree; address-literals.txt lists the numbers that are none."""
    done = subprocess.run([sys.executable, "-I", str(ADDRESS_CHECK), str(ROOT)], capture_output=True, text=True)
    assert done.returncode == 0, done.stdout + done.stderr


def test_every_item_has_a_test_and_traceability_md_says_which():
    traced = trace.trace(items(), TESTS)
    TRACEABILITY.write_text(trace.markdown(traced, "Harald"), encoding="utf-8")
    assert trace.uncovered(traced) == [], "no test covers:\n" + "\n".join(trace.uncovered(traced))
