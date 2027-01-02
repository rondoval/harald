# SPDX-License-Identifier: MPL-2.0
"""btuart.device's back end for the 16550 of the Raspberry Pi 5 (transport/btuart/ns16550.c) over the model of
tests/logic/uart.c, under vamos. The register values are those of the 16550's published description."""
from __future__ import annotations

import pytest

pytestmark = pytest.mark.logic

FLOW_CONTROL, EVEN_PARITY = 1, 2                    # enum UartLineFlag
MINE, SENT, OVERRUN, LINE_ERROR = 1, 2, 4, 8        # enum UartEvent
ENABLE_RECEIVE, ENABLE_EMPTY, ENABLE_STATUS = 1, 2, 4
WORD8, PARITY, EVEN = 0x03, 0x08, 0x10              # LCR
DTR, RTS, AUTO_FLOW = 0x01, 0x02, 0x20              # MCR
DAMAGED_PARITY, DAMAGED_FRAMING = 0x04, 0x08        # LSR
FIFO = 32
ROOM = FIFO
SERVICE_ROUNDS = 8                                  # NS16550_SERVICE_ROUNDS
STARTED = (f"line=115200,{FLOW_CONTROL}", "hold=0")


@pytest.fixture
def uart(logic_program):
    """uart(*steps) -> what each step after the line's start printed."""
    def run(*steps: str) -> list[dict[str, str]]:
        return logic_program("LogicUart").run(*STARTED, *steps).steps()[len(STARTED):]
    return run


def octets(first: int, count: int) -> str:
    """Octets that count up, in hexadecimal."""
    return bytes(range(first, first + count)).hex()


def events(step: dict[str, str]) -> int:
    """What the service found."""
    return int(step["events"])


@pytest.mark.parametrize("baud, divisor", [(115_200, 52), (921_600, 7), (3_000_000, 2)])
def test_the_speed_s_divisor_is_the_nearest_and_the_interrupts_are_on_after_it_is_set(uart, baud, divisor):
    step = uart(f"line={baud},0")[0]
    assert (step["divisor"], step["format"]) == (str(divisor), str(WORD8))
    assert step["enabled"] == str(ENABLE_RECEIVE | ENABLE_STATUS)


def test_even_parity_is_set_when_asked_for(uart):
    assert uart(f"line=115200,{EVEN_PARITY}")[0]["format"] == str(WORD8 | PARITY | EVEN)


def test_a_held_line_drops_rts_also_when_its_speed_changes(uart):
    held, changed, released = uart("hold=1", f"line=3000000,{FLOW_CONTROL}", "hold=0")
    assert held["modem"] == changed["modem"] == str(DTR)
    assert released["modem"] == str(DTR | RTS | AUTO_FLOW)


def test_a_short_buffer_goes_out_at_once_and_asks_for_no_interrupt(uart):
    step = uart(f"send={FIFO}")[0]
    assert (step["sent"], step["out"]) == ("yes", octets(0, FIFO))
    assert step["enabled"] == str(ENABLE_RECEIVE | ENABLE_STATUS)


def test_a_long_buffer_goes_out_a_fifo_at_a_time_and_its_end_is_told_once(uart):
    steps = uart(f"send={FIFO * 2 + 4}", *["emptied", f"service={ROOM}"] * 4)
    assert steps[0]["sent"] == "no"
    assert [step["out"] for step in steps[::2]] == [octets(0, FIFO), octets(FIFO, FIFO), octets(FIFO * 2, 4), "", ""]
    assert [events(step) for step in steps[2::2]] == [MINE, MINE | SENT, 0, 0]
    assert steps[-1]["enabled"] == str(ENABLE_RECEIVE | ENABLE_STATUS)


@pytest.mark.parametrize("noise", [SERVICE_ROUNDS - 1, SERVICE_ROUNDS, SERVICE_ROUNDS + 1])
def test_a_buffer_goes_on_after_a_service_that_had_to_end_early(uart, noise):
    """Reading the cause "transmit FIFO empty" takes it back: it may not be read and left."""
    steps = uart(f"send={FIFO + 4}", "emptied", f"noise={noise}", f"service={ROOM}", f"service={ROOM}")
    assert steps[3]["out"] + steps[4]["out"] == octets(FIFO, 4)
    assert (events(steps[3]) | events(steps[4])) & SENT


def test_received_octets_are_taken_when_they_have_waited(uart):
    *_, step = uart("arrive=17,0", "arrive=18,0", "waited", f"service={ROOM}")
    assert (events(step), step["received"]) == (MINE, "1112")


def test_a_damaged_octet_is_dropped_and_its_neighbours_are_kept(uart):
    *_, step = uart("arrive=1,0", f"arrive=2,{DAMAGED_FRAMING}", "arrive=3,0", f"arrive=4,{DAMAGED_PARITY}",
                    "arrive=5,0", "waited", f"service={ROOM}")
    assert (events(step), step["received"]) == (MINE | LINE_ERROR, "010305")


def test_an_octet_that_was_lost_is_told_and_those_that_arrived_are_kept(uart):
    *_, step = uart("arrive=1,0", "lost", f"service={ROOM}")
    assert (events(step), step["received"]) == (MINE | OVERRUN, "01")


def test_a_line_error_seen_while_sending_stays_with_its_octet(uart):
    """Asking whether the line is idle reads the line status too, which clears the error there."""
    *_, step = uart(f"arrive=1,{DAMAGED_PARITY}", "arrive=2,0", "idle", "waited", f"service={ROOM}")
    assert (events(step), step["received"]) == (MINE | LINE_ERROR, "02")


def test_a_time_out_with_nothing_to_read_is_ended_by_one_read(uart):
    _, first, second = uart("waited", f"service={ROOM}", f"service={ROOM}")
    assert (events(first), first["received"], first["reads"]) == (MINE, "", "1")
    assert (events(second), second["reads"]) == (0, "0")


def test_no_more_octets_are_taken_than_there_is_room_for(uart):
    steps = uart("arrive=1,0", "arrive=2,0", "arrive=3,0", "waited", "service=2", "waited", "service=2")
    assert [step["received"] for step in (steps[4], steps[6])] == ["0102", "03"]


def test_the_line_is_idle_only_when_the_last_octet_has_left(uart):
    steps = uart("send=4", "idle", "emptied", "idle", "quiet", "idle")
    assert [step["idle"] for step in steps[1::2]] == ["no", "no", "yes"]


def test_a_stopped_uart_asks_for_nothing_and_drops_rts(uart):
    step = uart("quiet", "stop")[1]
    assert (step["enabled"], step["modem"]) == ("0", "0")


def test_an_interrupt_that_is_somebody_else_s_is_left_to_them(uart):
    step = uart(f"service={ROOM}")[0]
    assert (events(step), step["reads"]) == (0, "0")
