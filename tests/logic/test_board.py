# SPDX-License-Identifier: MPL-2.0
"""What btuart.device takes from the device tree (transport/btuart/board.c under vamos): the UART of the board's
Bluetooth controller, its pins, its power line. On the boards' trees in today's form and in the new one, and what it
refuses. The rules are those of the device tree contract
(emu68-driver-stack/docs/devicetree-contract.md, 5.2 and 5.7); the numbers are the trees'."""
from __future__ import annotations

from pathlib import Path

import pytest

from emu68test.vamos import listed

pytestmark = pytest.mark.logic

PROGRAM = "LogicBoard"
OWN = Path(__file__).resolve().parents[1] / "trees"
BOARDS = ("cm4", "cm4-guest", "pi3", "pi3-guest", "pi5", "pi5-guest")
RATE = 48_000_000               # the UART clock the mailbox gives here
OTHER_RATE = 96_000_000
DEFAULT_RATE = 48_000_000       # BOARD_CLOCK_DEFAULT
NO_ANSWER = 0xFFFFFFFF          # MB_GetClockRate() when the firmware is silent
DEFAULT_BAUD = 115_200          # BOARD_BAUD_DEFAULT
UNTOUCHED = 0xFFFFFFFF          # a pin controller's register as LogicBoard fills it
OFF, UP = 0, 1                  # tGpioPull
GPPUD_OFF, GPPUD_UP = 0, 2      # the BCM2835's own codes (BCM2835 ARM Peripherals, GPPUD)
ALT0, ALT3 = 4, 7               # function select codes
CM4_PINS = [(30, ALT3, UP), (31, ALT3, OFF), (32, ALT3, OFF), (33, ALT3, UP)]
PI3_PINS = [(32, ALT3, OFF), (33, ALT3, UP), (43, ALT0, OFF)]


@pytest.fixture(scope="session")
def blobs(tree_blobs) -> Path:
    """The boards' trees and the suite's own."""
    return tree_blobs(*BOARDS, *(path.stem for path in OWN.glob("*.dts")), own=OWN)


@pytest.fixture
def board(logic_program, blobs):
    """board(tree, *steps) -> what each step after find printed, find's first."""
    def run(tree: str, *steps: str, mailbox: int | None = RATE) -> list[dict[str, str]]:
        given = [f"tree=TREES:{tree}.dtb"] + ([f"mailbox={mailbox}"] if mailbox is not None else [])
        found = logic_program(PROGRAM).run(*given, "find", *steps, volumes={"TREES": blobs}).steps()
        assert all(step["forbids"] == "0" for step in found), "Forbid/Permit left unbalanced"
        return found[len(given):]
    return run


def pins(step: dict[str, str]) -> list[tuple[int, ...]]:
    """The UART's pins: number, function, pull."""
    return [tuple(int(word) for word in text.split()) for text in listed(step, "pin")]


def field(step: dict[str, str], kind: str, pin: int, per_register: int, bits: int) -> int:
    """A pin's field in the pin controller's registers."""
    return int(step[f"{kind}.{pin // per_register}"], 16) >> (pin % per_register * bits) & ((1 << bits) - 1)


@pytest.mark.covers("board_find")
@pytest.mark.parametrize("tree", ["cm4", "cm4-guest", "others-taken"])
def test_the_cm4_s_controller_is_found_whether_or_not_emu68_marks_its_own_pins(board, tree):
    step = board(tree)[0]
    assert (step["found"], step["kind"], step["chip"]) == ("yes", "arm,pl011", "brcm,bcm43438-bt")
    assert (int(step["registers"], 16), int(step["gpio"], 16)) == (0xF2201000, 0xF2200000)
    assert (step["interrupt"], step["baud"], step["rate"]) == ("153", "3000000", str(RATE))
    assert int(step["clock"], 16) == 0xF2003004
    assert step["address"] == "none"            # all zeros: the firmware filled none in
    assert pins(step) == CM4_PINS


@pytest.mark.parametrize("tree", ["pi3", "pi3-guest"])
def test_a_pi_3_s_controller_is_found_with_an_interrupt_that_is_no_gic_s(board, tree):
    """Its interrupt arrives at no GIC: whether a library serves it is found out when the unit opens.
    The rest of the tree reads as on the CM4."""
    step = board(tree)[0]
    assert (step["found"], step["interrupt"]) == ("yes", "-1")
    assert (step["kind"], int(step["registers"], 16), int(step["gpio"], 16)) == ("arm,pl011", 0xF2201000, 0xF2200000)
    assert int(step["clock"], 16) == 0xF2003004
    assert (step["baud"], pins(step)) == ("921600", PI3_PINS)


@pytest.mark.parametrize("tree", ["pi5", "pi5-guest"])
def test_a_uart_of_another_kind_is_refused(board, tree):
    step = board(tree)[0]
    assert (step["found"], step["kind"]) == ("no", "none")


@pytest.mark.parametrize("tree", ["first-pin-taken", "middle-pin-taken", "last-pin-taken"])
def test_one_pin_that_is_taken_is_enough_to_refuse(board, tree):
    assert board(tree)[0]["found"] == "no"


@pytest.mark.parametrize("tree", ["uart-reserved", "gpio-reserved"])
def test_a_uart_or_a_pin_controller_that_emu68_keeps_is_refused(board, tree):
    assert board(tree)[0]["found"] == "no"


def test_a_controller_that_is_switched_off_is_refused_though_its_uart_is_on(board):
    """What "dtoverlay=disable-bt" leaves, on any Emu68."""
    assert board("bluetooth-off")[0]["found"] == "no"


def test_without_a_clock_the_device_does_not_start(board):
    assert board("no-clock")[0]["found"] == "no"


def test_the_pins_of_an_unknown_pin_controller_stay_as_the_firmware_set_them(board):
    step = board("gpio-other")[0]
    assert (step["found"], pins(step), int(step["gpio"], 16)) == ("yes", [], 0)


def test_the_tree_s_address_and_the_defaults_are_taken(board):
    step = board("other-wiring")[0]
    assert (step["found"], step["address"], step["baud"]) == ("yes", "56 34 12 00 00 02", str(DEFAULT_BAUD))


@pytest.mark.parametrize("mailbox, rate", [(OTHER_RATE, OTHER_RATE), (0, DEFAULT_RATE), (NO_ANSWER, DEFAULT_RATE),
                                           (None, DEFAULT_RATE)])
def test_the_uart_s_clock_is_the_mailbox_s_or_the_default(board, mailbox, rate):
    assert board("cm4", mailbox=mailbox)[0]["rate"] == str(rate)


@pytest.mark.covers("board_pins")
def test_the_cm4_s_pins_are_set_and_no_register_of_emu68_s_is_touched(board):
    """Pins 0 to 29 are Emu68's, whole function registers (the contract, 5.7)."""
    step = board("cm4-guest", "pins")[1]
    assert [int(step[f"function.{register}"], 16) for register in range(3)] == [UNTOUCHED] * 3
    assert [field(step, "function", pin, 10, 3) for pin, _, _ in CM4_PINS] == [ALT3] * 4
    assert [field(step, "pull", pin, 16, 2) for pin in range(29, 35)] == [3, UP, OFF, OFF, UP, 3]
    assert listed(step, "latched") == []


def test_a_pi_3_s_pins_take_their_pulls_through_its_own_registers(board):
    step = board("pi3-guest", "pins")[1]
    assert [field(step, "function", pin, 10, 3) for pin in (32, 33, 43)] == [ALT3, ALT3, ALT0]
    assert [int(step[f"pull.{register}"], 16) for register in range(4)] == [UNTOUCHED] * 4
    assert listed(step, "latched") == [f"32 {GPPUD_OFF}", f"33 {GPPUD_UP}", f"43 {GPPUD_OFF}"]


@pytest.mark.covers("board_power")
@pytest.mark.parametrize("tree, line, on, off", [("cm4", "128", "1", "0"), ("other-wiring", "133", "0", "1")])
def test_the_power_line_is_the_expander_s_and_follows_its_polarity(board, tree, line, on, off):
    _, first, second = board(tree, "power=1", "power=0")
    assert (first["line"], first["level"]) == (line, on)
    assert (second["line"], second["level"]) == (line, off)


def test_without_a_mailbox_no_power_line_is_driven(board):
    assert board("cm4", "power=1", mailbox=None)[1]["line"] == "-1"
