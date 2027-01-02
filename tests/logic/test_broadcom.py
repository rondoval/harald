# SPDX-License-Identifier: MPL-2.0
"""The Broadcom setup module (core/setup_broadcom.c) and the line requests it rides on: the chip
named by its ROM's numbers, the line taken to the board's speed, the patch file sent command by
command, the controller brought up again on the firmware, and the platform's address written. The
facts are those of docs/device-behaviour/controllers.md, 4.2."""
import struct

import pytest

from support import (BRINGUP, READ_LOCAL_VERSION_INFORMATION, RESET, Controller, command, events, hardware_error,
                     opcodes, packet)

pytestmark = pytest.mark.logic

WRITE_ADDRESS = 0xFC01
SET_BAUD = 0xFC18
DOWNLOAD_MINIDRIVER = 0xFC2E
WRITE_RAM = 0xFC4C
LAUNCH_RAM = 0xFC4E
DEFAULT_BAUD = 115200
BOARD_BAUD = 3000000
LINE_BAUD = 1                   # the transport can change the line's speed
LINE_POWER = 2                  # and switch the controller off and on
ADDRESS = "9581429ea288"        # the platform's address, as HCI carries it
MINIDRIVER_WAIT = 50
LAUNCH_WAIT = 250
RESET_WAIT = 100
RESET_WAITED = (f"tick={RESET_WAIT}", "auto")   # that wait passes, and what follows is answered
ATTEMPTS = 3
DEGRADED_FIRMWARE = "1"
USB_IDENTITY = "identity=0x0a5c,0x21e8,0x0112"          # Broadcom's own USB vendor ID
OTHER_USB_IDENTITY = "identity=0x0b05,0x17cb,0x0112"    # a chip of Broadcom's under another maker's


class Broadcom(Controller):
    """A BCM4345C0 (the Raspberry Pi's CYW43455): the numbers its ROM reports."""

    def __init__(self, subversion: int = 0x6119):
        super().__init__()
        self.manufacturer = 0x000F
        self.hci_version, self.hci_revision, self.lmp_version, self.lmp_subversion = 0x09, 0x0000, 0x09, subversion

    def answers(self) -> list[str]:
        vendor = (WRITE_ADDRESS, SET_BAUD, DOWNLOAD_MINIDRIVER, WRITE_RAM, LAUNCH_RAM)
        return super().answers() + [f"reply={opcode:04x}:00" for opcode in vendor]


def records(count: int = 3) -> list[bytes]:
    """The commands of a patch file: writes to the chip's memory, then the one that starts it."""
    writes = [command(WRITE_RAM, struct.pack("<I", 0x210000 + index * 16) + bytes([index] * 16))
              for index in range(count)]
    return [*writes, command(LAUNCH_RAM, bytes.fromhex("ffffffff"))]


def patch_file(commands: list[bytes]) -> bytes:
    """A patch file: the commands one after another, without their packet type."""
    return b"".join(entry[1:] for entry in commands)


def baud(speed: int) -> dict[str, str]:
    """The command that tells the chip its new line speed."""
    return packet(command(SET_BAUD, struct.pack("<HI", 0, speed)))


def uart(line: int = LINE_BAUD | LINE_POWER, speed: int = BOARD_BAUD, address: str = ADDRESS) -> str:
    """The step that puts the controller on a UART."""
    return f"uart={speed},{line}" + (f",{address}" if address else "")


def give(core, content: bytes | None) -> str:
    """The step that answers the request for the patch file."""
    if content is None:
        return "fw=none"
    (core.dir / "patch").write_bytes(content)
    return "fw={dir}patch"


def identified(core, *steps: str, identity: str | None = None, controller: Broadcom | None = None):
    """Runs a switched-off UART chip's bring-up up to its version, when it asks for its file, then @steps."""
    return core(identity or uart(), *(controller or Broadcom()).answers(), "start", "line=1", "auto", *RESET_WAITED,
                *steps)


def sent(steps) -> list[dict[str, str]]:
    """Every packet sent over @steps."""
    return [entry for step in steps for entry in step.sent]


def load(core, content: bytes | None):
    """Bring a BCM4345C0 on a UART up through every step of a download: the power cycle, the file,
    the speed change, the wait, the commands, the way back to the power-up speed, the restart, and
    on the firmware the speed again and the address."""
    return identified(core, give(core, content), "auto",
                "line=1", "auto", f"tick={MINIDRIVER_WAIT}", "auto", "line=1", f"tick={LAUNCH_WAIT}", "auto",
                *RESET_WAITED, "line=1", "auto")


@pytest.mark.covers("core_line", "core_line_done", "CORE_EVENT_LINE_WANTED")
def test_a_controller_on_a_line_is_switched_off_and_on_before_its_first_command(core):
    start, powered = core(uart(), *Broadcom().answers(), "start", "line=1")[-2:]
    assert start.events == ["state=starting", f"line={DEFAULT_BAUD},1"] and start.sent == []
    assert powered.opcodes == [RESET]


def test_the_patch_file_is_named_by_the_chip_and_asked_for_after_the_version(core):
    steps = identified(core)
    assert opcodes(steps) == [RESET, READ_LOCAL_VERSION_INFORMATION]
    assert steps[-1].events == ["firmware=BCM4345C0.hcd"]


def test_the_file_is_sent_at_the_board_s_speed_and_the_controller_brought_up_again_on_the_firmware(core):
    commands = records()
    steps = load(core, patch_file(commands))
    given, _, fast, _, waited, sending, slow, launched, _, reset_waited, restarted, again, rest = steps[-13:]

    # the chip is told the speed at the old one; the transport follows when the answer is in
    assert given.sent == [baud(BOARD_BAUD)] and fast.sent == [packet(command(DOWNLOAD_MINIDRIVER))]
    assert steps[-12].events == [f"line={BOARD_BAUD},0"]

    # after the wait the file goes out, command by command; the last one restarts the chip
    assert waited.sent == [packet(commands[0])]
    assert sent([waited, sending]) == [packet(entry) for entry in commands]
    assert sending.events == [f"line={DEFAULT_BAUD},0"] and slow.sent == []

    # from Reset again, at the power-up speed; then the speed, the address, and the rest
    assert launched.sent == [packet(command(RESET))] and launched.events == ["firmware_done"]
    assert opcodes([reset_waited, restarted]) == [READ_LOCAL_VERSION_INFORMATION, SET_BAUD]
    assert restarted.events == [f"line={BOARD_BAUD},0"]
    assert again.sent == [packet(command(WRITE_ADDRESS, bytes.fromhex(ADDRESS)))]
    assert rest.opcodes == BRINGUP[2:]
    assert rest.state == "running" and rest["degraded"] == "0"


@pytest.mark.covers("core_info")
def test_the_setup_module_is_reported(core):
    info = identified(core, "info")[-1].group("info")
    assert info["setup"] == "Broadcom"


def test_without_its_file_a_uart_chip_runs_its_rom_code_at_the_board_s_speed_with_the_address(core):
    steps = identified(core, "fw=none", "auto", "line=1", "auto")
    asked, _, addressed, rest = steps[-4:]
    assert asked.sent == [baud(BOARD_BAUD)]
    assert addressed.sent == [packet(command(WRITE_ADDRESS, bytes.fromhex(ADDRESS)))]
    assert DOWNLOAD_MINIDRIVER not in opcodes(steps)
    assert rest.state == "running" and rest["degraded"] == DEGRADED_FIRMWARE


@pytest.mark.parametrize("content", [b"", patch_file(records())[:-1], patch_file(records()) + b"\x4c\xfc"])
def test_a_file_that_is_not_a_whole_sequence_of_commands_is_not_sent(core, content):
    steps = identified(core, give(core, content), "auto", "line=1", "auto")
    assert DOWNLOAD_MINIDRIVER not in opcodes(steps) and WRITE_RAM not in opcodes(steps)
    assert steps[-1].state == "running" and steps[-1]["degraded"] == DEGRADED_FIRMWARE


def test_without_an_address_from_the_platform_none_is_written(core):
    steps = identified(core, "fw=none", "auto", "line=1", "auto", identity=uart(address=""))
    assert WRITE_ADDRESS not in opcodes(steps) and steps[-1].state == "running"


@pytest.mark.parametrize("line", [0, LINE_BAUD])
def test_without_a_power_line_the_file_is_sent_at_the_power_up_speed(core, line):
    """Nothing would bring back a chip left at another speed."""
    commands = records(2)
    steps = core(uart(line=line), *Broadcom().answers(), "start", "auto", *RESET_WAITED,
                 give(core, patch_file(commands)), "auto", f"tick={MINIDRIVER_WAIT}", "auto", f"tick={LAUNCH_WAIT}", "auto", *RESET_WAITED)
    assert not any(event.startswith("line=") for step in steps for event in step.events)
    assert SET_BAUD not in opcodes(steps)
    assert [entry for entry in sent(steps) if entry["hex"].startswith(("014cfc", "014efc"))] == \
        [packet(entry) for entry in commands]
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "0"


def test_a_board_no_faster_than_the_power_up_speed_stays_there(core):
    steps = identified(core, "fw=none", "auto", identity=uart(speed=DEFAULT_BAUD))
    assert SET_BAUD not in opcodes(steps) and steps[-1].state == "running"


def test_a_board_faster_than_the_chip_s_clock_allows_is_run_at_the_chip_s_limit(core):
    steps = identified(core, "fw=none", identity=uart(speed=4000000))
    assert steps[-1].sent == [baud(3000000)]


def test_a_usb_chip_s_file_is_named_with_its_usb_numbers_and_needs_no_line(core):
    controller = Broadcom(subversion=0x220E)
    steps = core(USB_IDENTITY, *controller.answers(), "start", "auto", *RESET_WAITED, "fw=none",
                 "auto")
    assert steps[-3].events == ["firmware=BCM20702A1-0a5c-21e8.hcd"]
    assert SET_BAUD not in opcodes(steps) and WRITE_ADDRESS not in opcodes(steps)
    assert steps[-1].state == "running" and steps[-1]["degraded"] == "0"      # usable on its ROM code


def test_an_unknown_chip_s_file_is_named_by_the_family_alone(core):
    steps = identified(core, controller=Broadcom(subversion=0x1234))
    assert steps[-1].events == ["firmware=BCM.hcd"]


def test_a_command_of_the_file_that_fails_starts_the_bring_up_again_with_a_power_cycle(core):
    controller = Broadcom()
    controller.failing[LAUNCH_RAM] = 0x0C
    answers = [entry for entry in controller.answers() if not entry.startswith(f"reply={LAUNCH_RAM:04x}:00")]
    steps = core(uart(), *answers, "start", "line=1", "auto", *RESET_WAITED, give(core, patch_file(records())), "auto",
                 "line=1", "auto", f"tick={MINIDRIVER_WAIT}", "auto")
    assert steps[-1].events[-1] == f"line={DEFAULT_BAUD},1" and steps[-1].state == "starting"


def test_a_line_that_cannot_be_changed_gives_the_controller_up_after_the_attempts(core):
    steps = core(uart(), *Broadcom().answers(), "start", *["line=0"] * ATTEMPTS)
    assert sent(steps) == []
    assert steps[-1].events[-1] == "state=failed" and steps[-1].state == "failed"


def test_an_answer_to_a_line_request_nobody_made_is_ignored(core):
    steps = core(*Controller().running(), "line=1", "line=0")
    assert steps[-1].state == "running" and steps[-1].sent == []


@pytest.mark.covers("core_run", "core_wait", "HCI_RESET")
@pytest.mark.parametrize("identity", [uart(line=0), USB_IDENTITY])
def test_after_reset_the_chip_is_given_time_before_its_next_command(core, identity):
    steps = core(identity, *Broadcom().answers(), "start", "auto", f"tick={RESET_WAIT - 1}", "tick=1")
    answered, early, late = steps[-3:]
    assert answered.sent == [] and answered["wait"] == str(RESET_WAIT)
    assert early.sent == [] and early["wait"] == "1"
    assert late.opcodes == [READ_LOCAL_VERSION_INFORMATION]


@pytest.mark.covers("core_stop")
def test_a_stop_during_the_wait_after_reset_ends_the_wait(core):
    steps = core(uart(line=0), *Broadcom().answers(), "start", "auto", "stop", "auto", f"tick={RESET_WAIT}", "auto")
    assert opcodes(steps) == [RESET, RESET] and steps[-1].state == "down"


def test_a_chip_under_another_maker_s_usb_numbers_is_given_time_once_its_version_is_known(core):
    steps = core(OTHER_USB_IDENTITY, *Broadcom(subversion=0x220E).answers(), "start", "auto",
                 give(core, patch_file(records())), "auto", f"tick={MINIDRIVER_WAIT}", "auto", f"tick={LAUNCH_WAIT}",
                 "auto")
    assert steps[-1].opcodes == [] and steps[-1]["wait"] == str(RESET_WAIT)


def test_a_usb_controller_of_another_maker_is_not_kept_waiting(core):
    steps = core(OTHER_USB_IDENTITY, *Controller().answers(), "start", "auto")
    assert opcodes(steps) == BRINGUP


@pytest.mark.covers("CORE_EVENT_FIRMWARE_DONE", "HCI_EVENT_HARDWARE_ERROR")
def test_the_file_may_be_freed_when_the_controller_fails_while_it_is_sent(core):
    steps = core(uart(line=0), *Broadcom().answers(), "start", "auto", *RESET_WAITED, give(core, patch_file(records())),
                 hardware_error(), "auto", *RESET_WAITED)
    assert [event for event in events(steps) if event.startswith("firmware")] == [
        "firmware=BCM4345C0.hcd", "firmware_done", "firmware=BCM4345C0.hcd"]
