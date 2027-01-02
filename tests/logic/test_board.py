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
BOARDS = ("cm4", "cm4-guest", "pi3", "pi3-guest", "pi5", "pi5-v26", "pi5-guest")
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
# BCM2712 (transport/btuart/bcm2712.c): what a pin is switched to, its pulls, and the two steppings' layouts as
# Raspberry Pi's pinctrl tool has them: the word with the functions of GPIO 24 to 31 (4 bits each) and the SD clock's
# (GPIO 30), the word with the pulls (2 bits each) and GPIO 24's place in it, uart0's function on GPIO 24 to 27.
GPIO, UART0 = 0, 1
NO_PULL, PULL_UP, KEEP = 0, 2, 0xFF
PI5_PINS = [(25, UART0, PULL_UP), (24, UART0, NO_PULL), (27, UART0, PULL_UP), (26, UART0, NO_PULL), (29, GPIO, KEEP)]
C0, D0 = (3, 4, 9, 2, (3, 4, 4, 4)), (2, 1, 5, 12, (4, 4, 4, 4))
PI5_RATE = 96_000_000
POWER_LINE = 1 << 29
ALL_ONES = 0xFFFFFFFF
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


@pytest.mark.covers("board_find", "board_take_pin")
@pytest.mark.parametrize("tree", ["pi5", "pi5-v26", "pi5-guest"])
def test_the_pi_5_s_controller_is_found_on_every_emu68_that_has_its_registers(board, tree):
    step = board(tree, mailbox=None)[0]
    assert (step["found"], step["kind"], step["chip"]) == ("yes", "brcm,bcm7271-uart", "brcm,bcm43438-bt")
    assert int(step["registers"], 16) == 0xF550C000
    assert (int(step["gpio"], 16), int(step["power"], 16)) == (0xF5504100, 0xF5508500)
    assert (step["interrupt"], step["baud"]) == (str(276 + 32), "3000000")
    assert sorted(pins(step)) == sorted(PI5_PINS)


def test_the_pi_5_s_uart_clock_is_the_tree_s_and_the_mailbox_is_not_asked(board):
    assert board("pi5-guest", mailbox=RATE)[0]["rate"] == str(PI5_RATE)


@pytest.mark.parametrize("tree", ["pi5-pin-taken", "pi5-pins-reserved", "pi5-power-taken", "pi5-power-reserved"])
def test_a_pi_5_whose_pins_or_power_line_emu68_keeps_is_refused(board, tree):
    assert board(tree)[0]["found"] == "no"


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


@pytest.mark.covers("board_pins")
@pytest.mark.parametrize("tree, layout", [("pi5-guest", C0), ("pi5-guest", D0), ("pi5-stepping-d0", D0)])
def test_the_pi_5_s_pins_are_set_where_the_chip_s_stepping_has_them(board, tree, layout):
    functions, sd_clock, pulls, place, uart0 = layout
    step = board(tree, "word=2,0", "word=3,0", f"word={functions},{sd_clock << 24}", "pins")[-1]
    words = [int(step[f"word.{index}"], 16) for index in range(12)]
    other = ({2, 3} - {functions}).pop()
    assert step["set"] == "yes"
    assert words[functions] == sd_clock << 24 | sum(value << index * 4 for index, value in enumerate(uart0))
    kept = ~(0xFF << place) & ALL_ONES
    assert words[pulls] == kept | (PULL_UP << 2 | PULL_UP << 6) << place
    assert words[other] == 0
    assert all(word == ALL_ONES for index, word in enumerate(words) if index not in (2, 3, pulls))


@pytest.mark.parametrize("words", [("word=2,0", "word=3,0"), ("word=2,0x01000000", "word=3,0x04000000")])
def test_no_pin_is_set_when_the_stepping_cannot_be_told(board, words):
    step = board("pi5-guest", *words, "pins")[-1]
    assert step["set"] == "no"
    assert [int(step[f"word.{word[5]}"], 16) for word in words] == [int(word[7:], 0) for word in words]
    assert int(step["word.5"], 16) == int(step["word.9"], 16) == ALL_ONES


@pytest.mark.covers("board_power")
def test_the_pi_5_s_power_line_is_its_gpio_block_s_and_no_other_line_changes(board):
    _, on, off = board("pi5-guest", "power=1", "power=0")
    assert (int(on["data"], 16), int(on["direction"], 16)) == (ALL_ONES, ALL_ONES & ~POWER_LINE)
    assert (int(off["data"], 16), int(off["direction"], 16)) == (ALL_ONES & ~POWER_LINE, ALL_ONES & ~POWER_LINE)
    assert on["line"] == off["line"] == "-1"
