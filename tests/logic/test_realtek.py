# SPDX-License-Identifier: MPL-2.0
"""The Realtek setup module (core/setup_realtek.c): the chip identified by its ROM's numbers, the
firmware file read and checked, the patch and config downloaded in fragments, and the bring-up run
again on the loaded firmware. The facts are those of docs/device-behaviour/controllers.md, 4.1."""
import struct

import pytest

from support import (BRINGUP, READ_LOCAL_VERSION_INFORMATION, RESET, RESET_WAITED, Controller, command, events, opcodes,
                     packet)

pytestmark = pytest.mark.logic

DOWNLOAD = 0xFC20
READ_REGISTER = 0xFC61
DROP_FIRMWARE = 0xFC66
READ_ROM_VERSION = 0xFC6D
FRAGMENT = 252
SIGNATURE_END = bytes.fromhex("5104fd77")
VERSION = 0xDFC6D922
ROM_VERSION = 1
PROJECT_8761B = 14
PROJECT_8822C = 13
IDENTITY = "identity=0x0bda,0x8771,0x0200"      # an RTL8761BU dongle
ATTEMPTS = 3


class Realtek(Controller):
    """An RTL8761B on its ROM code; once loaded() it reports the firmware's numbers."""

    def __init__(self):
        super().__init__()
        self.manufacturer = 0x005D
        self.rom()
        self.rom_version = ROM_VERSION
        self.key_id = 0

    def rom(self):
        self.hci_version, self.hci_revision, self.lmp_version, self.lmp_subversion = 0x0A, 0x000B, 0x0A, 0x8761

    def loaded(self):
        self.hci_revision, self.lmp_subversion = 0x09A9, 0xDFC6

    def vendor(self) -> list[str]:
        return [f"reply=fc6d:00{self.rom_version:02x}", f"reply=fc61:00{self.key_id:02x}", "echo=fc20", "silent=fc66"]

    def answers(self) -> list[str]:
        """The ROM's answers, then the version the loaded firmware reports."""
        found = super().answers() + self.vendor()
        self.loaded()
        found.append("reply=1001:" + self.version().hex())
        self.rom()
        return found


def firmware(patches: dict[int, bytes], project: int = PROJECT_8761B, version: int = VERSION) -> bytes:
    """A firmware file of the "Realtech" layout: the header, three arrays (chip IDs, patch lengths,
    patch offsets), the patches, and the trailer: instructions stored back to front, the project ID
    nearest the end, before the closing signature."""
    count = len(patches)
    start = 14 + count * 8
    offsets, data = [], b""
    for patch in patches.values():
        offsets.append(start + len(data))
        data += patch
    header = b"Realtech" + struct.pack("<IH", version, count)
    header += b"".join(struct.pack("<H", chip) for chip in patches)
    header += b"".join(struct.pack("<H", len(patch)) for patch in patches.values())
    header += b"".join(struct.pack("<I", offset) for offset in offsets)
    return header + data + b"\xff" + bytes([project, 1, 0x00]) + SIGNATURE_END


def patch(length: int) -> bytes:
    """A patch of @length octets that differ along its length."""
    return bytes((index * 7 + 3) & 0xFF for index in range(length))


def image(patch_data: bytes, config: bytes = b"", version: int = VERSION) -> bytes:
    """What is downloaded: the patch with its last four octets replaced by the firmware version, then
    the whole config file."""
    return patch_data[:-4] + struct.pack("<I", version) + config


def fragments(data: bytes) -> list[dict[str, str]]:
    """The download commands for @data: 252 octets each, numbered 0, 1 .. 0x7f, 1 ..; the last has
    bit 7 set and is sent even when it is empty."""
    count = len(data) // FRAGMENT + 1
    found = []
    for number in range(count):
        index = 0 if number == 0 else (number - 1) % 0x7F + 1
        if number == count - 1:
            index |= 0x80
        found.append(packet(command(DOWNLOAD, bytes([index]) + data[number * FRAGMENT:(number + 1) * FRAGMENT])))
    return found


def downloads(steps) -> list[dict[str, str]]:
    """The download commands sent over @steps."""
    return [entry for step in steps for entry in step.sent if entry["hex"].startswith("0120fc")]


def load(core, firmware_file: bytes | None, config: bytes | None, controller: Realtek | None = None):
    """Bring a Realtek controller up, giving it the files it asks for."""
    controller = controller or Realtek()
    script = [IDENTITY, *controller.answers(), "start", "auto", *RESET_WAITED]
    for name, content in (("fw", firmware_file), ("config", config)):
        if content is None:
            script.append("fw=none")
        else:
            (core.dir / name).write_bytes(content)
            script.append(f"fw={{dir}}{name}")
        script.append("auto")
    script.extend(RESET_WAITED)                 # the Reset after a download, if there was one
    return core(*script)


@pytest.mark.covers("core_firmware", "core_firmware_name", "CORE_EVENT_FIRMWARE_WANTED", "CORE_EVENT_FIRMWARE_DONE")
def test_the_patch_and_the_config_are_downloaded_and_the_controller_is_brought_up_again(core):
    data, config = patch(700), bytes(range(40))
    steps = load(core, firmware({ROM_VERSION + 1: data}), config)
    ask_firmware, give_firmware, _, give_config = steps[-7:-3]
    rest = steps[-3:]

    # Reset and the version, then the module: the ROM version, the security key ID, the firmware file
    assert opcodes(steps[:-6]) == [RESET, READ_LOCAL_VERSION_INFORMATION, READ_ROM_VERSION, READ_REGISTER]
    assert ask_firmware.sent[-1] == packet(command(READ_REGISTER, bytes.fromhex("10a4ad00b0")))
    assert ask_firmware.events == ["firmware=rtl8761bu_fw.bin"]
    assert give_firmware.events == ["firmware=rtl8761bu_config.bin"] and give_firmware.sent == []
    assert give_config.sent == fragments(image(data, config))[:1]
    assert downloads(steps) == fragments(image(data, config))

    # after the last fragment everything starts again from Reset, and the module does not run twice
    after = opcodes(rest)[len(fragments(image(data, config))) - 1:]
    assert after == BRINGUP
    assert events(rest) == ["firmware_done", "state=running"]
    assert rest[-1].state == "running" and rest[-1]["degraded"] == "0"


@pytest.mark.covers("core_info")
def test_a_loaded_controller_reports_the_firmware_s_numbers_and_its_setup_module(core):
    steps = load(core, firmware({ROM_VERSION + 1: patch(300)}), None)
    info = core(IDENTITY, *Realtek().answers(), "start", "auto", *RESET_WAITED, "info")[-1].group("info")
    assert info["setup"] == "Realtek" and info["hci_revision"] == str(0x000B)   # still on its ROM
    assert steps[-1].state == "running"


@pytest.mark.covers("core_firmware")
def test_without_a_config_file_the_patch_alone_is_downloaded(core):
    data = patch(600)
    steps = load(core, firmware({ROM_VERSION + 1: data}), None)
    assert downloads(steps) == fragments(image(data))
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "0"


@pytest.mark.parametrize("length", [FRAGMENT, 2 * FRAGMENT, 5, FRAGMENT + 1])
@pytest.mark.covers("core_firmware")
def test_an_image_that_fills_its_fragments_exactly_still_ends_with_a_last_empty_one(core, length):
    data = patch(length)
    found = downloads(load(core, firmware({ROM_VERSION + 1: data}), None))
    assert found == fragments(image(data))
    assert len(found) == length // FRAGMENT + 1
    assert int(found[-1]["length"]) == 5 + length % FRAGMENT         # type, opcode, length, index, the rest
    assert int(found[-1]["hex"][8:10], 16) & 0x80


@pytest.mark.covers("core_firmware")
def test_the_fragment_number_wraps_to_one_after_0x7f(core):
    data = patch(130 * FRAGMENT + 9)
    found = downloads(load(core, firmware({ROM_VERSION + 1: data}), bytes(50)))
    assert found == fragments(image(data, bytes(50)))
    assert [int(entry["hex"][8:10], 16) for entry in found[126:131]] == [0x7E, 0x7F, 0x01, 0x02, 0x83]


@pytest.mark.covers("core_firmware")
def test_the_patch_for_the_chip_s_rom_version_is_the_one_chosen(core):
    controller = Realtek()
    controller.rom_version = 2
    wanted = patch(310)
    steps = load(core, firmware({2: patch(100), 3: wanted, 4: patch(90)}), None, controller)
    assert downloads(steps) == fragments(image(wanted))


@pytest.mark.covers("CORE_EVENT_FIRMWARE_DONE", "core_firmware")
def test_without_the_firmware_file_the_controller_runs_its_rom_code_and_is_marked(core):
    controller = Realtek()
    steps = core(IDENTITY, *controller.answers(), "start", "auto", *RESET_WAITED, "fw=none", "auto")
    assert downloads(steps) == []
    assert events(steps) == ["state=starting", "firmware=rtl8761bu_fw.bin", "firmware_done", "state=running"]
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "1"
    assert opcodes(steps).count(RESET) == 1


def unfit_files() -> dict[str, bytes]:
    good = firmware({ROM_VERSION + 1: patch(300)})
    return {
        "another-signature": b"RTBTCore" + good[8:],
        "cut-in-the-header": good[:12],
        "cut-in-the-arrays": good[:18],
        "no-patch-for-this-rom": firmware({ROM_VERSION + 5: patch(300)}),
        "patch-past-the-end": good[:18] + struct.pack("<I", len(good)) + good[22:],
        "another-family": firmware({ROM_VERSION + 1: patch(300)}, project=PROJECT_8822C),
        "an-unknown-project": firmware({ROM_VERSION + 1: patch(300)}, project=200),
        "no-closing-signature": good[:-1] + b"\x00",
        "no-project-in-the-trailer": good[:-8] + b"\xff\xff\xff\xff" + SIGNATURE_END,
        "a-patch-too-short-for-its-version": firmware({ROM_VERSION + 1: patch(3)}),
        "empty": b"",
    }


@pytest.mark.parametrize("name", unfit_files())
@pytest.mark.covers("core_firmware")
def test_a_firmware_file_that_does_not_fit_leaves_the_controller_on_its_rom_code(core, name):
    (core.dir / "fw").write_bytes(unfit_files()[name])
    steps = core(IDENTITY, *Realtek().answers(), "start", "auto", *RESET_WAITED, "fw={dir}fw", "auto")
    assert downloads(steps) == []
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "1"
    assert events(steps)[-2:] == ["firmware_done", "state=running"]


@pytest.mark.covers("core_firmware")
def test_a_controller_that_already_runs_a_patch_is_told_to_drop_it_and_is_then_loaded(core):
    controller = Realtek()
    answers = controller.answers()
    controller.loaded()
    patched = "reply=1001:" + controller.version().hex()
    # the version read first is a loaded firmware's, then the ROM's, then the newly loaded one's
    answers = [patched if step.startswith("reply=1001:") else step for step in answers[:-1]] + \
              [step for step in Realtek().answers() if step.startswith("reply=1001:")]
    data = patch(260)
    (core.dir / "fw").write_bytes(firmware({ROM_VERSION + 1: data}))
    steps = core(IDENTITY, *answers, "start", "auto", *RESET_WAITED, "tick=199", "tick=1", "auto", *RESET_WAITED,
                 "fw={dir}fw", "fw=none", "auto", *RESET_WAITED)
    dropped, early, late = steps[-11], steps[-10], steps[-9]
    assert dropped.sent[-1] == packet(command(DROP_FIRMWARE)) and dropped["unanswered"] == "0"
    assert dropped["wait"] == "200"
    assert early.sent == []
    assert late.opcodes == [RESET]                                  # 200 ms later, from the start
    assert downloads(steps) == fragments(image(data))
    assert opcodes(steps).count(DROP_FIRMWARE) == 1
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "0"


@pytest.mark.covers("core_firmware")
def test_numbers_that_are_still_unknown_after_the_drop_mean_a_chip_to_use_as_it_is(core):
    controller = Realtek()
    controller.rom = controller.loaded                              # it never reports a ROM's numbers
    controller.loaded()
    steps = core(IDENTITY, *controller.answers(), "start", "auto", *RESET_WAITED, "tick=200", "auto", *RESET_WAITED)
    assert opcodes(steps).count(DROP_FIRMWARE) == 1 and opcodes(steps).count(RESET) == 2
    assert "firmware=" not in " ".join(events(steps))
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "0"


@pytest.mark.covers("core_firmware", "CORE_EVENT_FIRMWARE_WANTED")
def test_a_chip_with_a_security_key_is_given_no_config_file(core):
    controller = Realtek()
    controller.key_id = 1
    data = patch(500)
    (core.dir / "fw").write_bytes(firmware({ROM_VERSION + 1: data}))
    steps = core(IDENTITY, *controller.answers(), "start", "auto", *RESET_WAITED, "fw={dir}fw", "auto", *RESET_WAITED)
    assert [event for event in events(steps) if event.startswith("firmware=")] == ["firmware=rtl8761bu_fw.bin"]
    assert downloads(steps) == fragments(image(data))
    assert steps[-1].state == "running"


@pytest.mark.covers("core_firmware")
def test_a_chip_whose_rom_version_cannot_be_read_stays_on_its_rom_code(core):
    controller = Realtek()
    answers = [step for step in controller.answers() if not step.startswith("reply=fc6d")]
    steps = core(IDENTITY, *answers, "reply=fc6d:01", "start", "auto", *RESET_WAITED)
    assert "firmware=" not in " ".join(events(steps))
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "1"


@pytest.mark.covers("core_firmware", "CORE_EVENT_FIRMWARE_DONE")
def test_a_download_the_controller_refuses_starts_the_bring_up_again_and_is_given_up_in_the_end(core):
    controller = Realtek()
    # the chip keeps reporting its ROM's numbers: nothing was loaded
    answers = [step for step in controller.answers()[:-1] if step != "echo=fc20"]
    (core.dir / "fw").write_bytes(firmware({ROM_VERSION + 1: patch(300)}))
    attempt = ["fw={dir}fw", "fw=none", "auto", *RESET_WAITED]
    steps = core(IDENTITY, *answers, "reply=fc20:1f00", "start", "auto", *RESET_WAITED, *attempt * ATTEMPTS)
    assert opcodes(steps).count(RESET) == ATTEMPTS and len(downloads(steps)) == ATTEMPTS
    assert events(steps).count("firmware_done") == ATTEMPTS
    assert steps[-1].state == "failed"


@pytest.mark.covers("core_firmware")
def test_a_download_answer_of_the_wrong_length_is_a_failure(core):
    controller = Realtek()
    answers = [step for step in controller.answers() if step != "echo=fc20"]
    (core.dir / "fw").write_bytes(firmware({ROM_VERSION + 1: patch(300)}))
    steps = core(IDENTITY, *answers, "reply=fc20:00", "start", "auto", *RESET_WAITED, "fw={dir}fw", "fw=none", "auto",
                 *RESET_WAITED)
    assert opcodes(steps[-3:])[:2] == [RESET, READ_LOCAL_VERSION_INFORMATION]
    assert len(downloads(steps)) == 1


@pytest.mark.covers("core_firmware_name")
def test_a_controller_with_realtek_s_company_identifier_is_recognised_without_the_usb_identity(core):
    steps = core(*Realtek().answers(), "start", "auto", *RESET_WAITED)
    assert steps[-1].events == ["firmware=rtl8761bu_fw.bin"]


@pytest.mark.covers("core_firmware_name")
def test_the_usb_vendor_alone_selects_the_module_and_the_chip_names_the_files(core):
    controller = Realtek()
    controller.manufacturer = 0x1234

    def rom():
        # an RTL8761C matches whatever HCI version it reports
        controller.hci_version, controller.hci_revision, controller.lmp_subversion = 0x0C, 0x000E, 0x8761

    controller.rom = rom
    rom()
    steps = core(IDENTITY, *controller.answers(), "start", "auto", *RESET_WAITED)
    assert steps[-1].events == ["firmware=rtl8761cu_fw.bin"]


@pytest.mark.covers("core_firmware")
def test_a_chip_that_must_have_its_config_file_is_not_loaded_without_it(core):
    controller = Realtek()

    def rom():
        # an RTL8822B
        controller.hci_version, controller.hci_revision, controller.lmp_subversion = 0x07, 0x000B, 0x8822

    controller.rom = rom
    rom()
    steps = load(core, firmware({ROM_VERSION + 1: patch(300)}, project=8), None, controller)
    assert events(steps)[1:3] == ["firmware=rtl8822b_fw.bin", "firmware=rtl8822b_config.bin"]
    assert downloads(steps) == []
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "1"


@pytest.mark.covers("core_firmware")
def test_a_file_nobody_asked_for_is_ignored(core):
    steps = core(*Controller().running(), "fw=none", "auto")
    assert steps[-2].sent == [] and steps[-1].sent == [] and steps[-1].state == "running"


@pytest.mark.covers("core_firmware")
def test_a_second_file_given_when_one_was_asked_for_is_ignored(core):
    (core.dir / "fw").write_bytes(firmware({ROM_VERSION + 1: patch(300)}))
    steps = core(IDENTITY, *Realtek().answers(), "start", "auto", *RESET_WAITED, "fw=none", "fw={dir}fw", "fw={dir}fw",
                 "auto")
    assert downloads(steps) == [] and steps[-1].state == "running" and steps[-1]["degraded"] == "1"
