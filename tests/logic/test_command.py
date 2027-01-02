# SPDX-License-Identifier: MPL-2.0
"""The HCI command queue (core/command.c) and the dispatch of received packets (core/core.c): one command in
flight, how an event ends it, the credits the controller gives, the timeouts, and what a malformed packet does."""
import pytest

from support import (RESET, RESET_WAITED, WRITE_EXTENDED_INQUIRY_RESPONSE, WRITE_LOCAL_NAME, WRITE_SCAN_ENABLE, BRINGUP,
                     INQUIRY, READ_BD_ADDR, READ_LOCAL_VERSION_INFORMATION, Controller, command, complete, events,
                     hardware_error, opcodes, packet, status)

pytestmark = pytest.mark.logic

COMMAND_TIMEOUT = 2000      # CORE_COMMAND_TIMEOUT
CREDIT_TIMEOUT = 4000       # CORE_CREDIT_TIMEOUT
TIMEOUTS_MAX = 3            # CORE_COMMAND_TIMEOUTS_MAX
COMMANDS_MAX = 16           # CORE_COMMANDS_MAX
FULL = 3                    # CORE_ERROR_FULL
ADDRESS = "aa:bb:cc:dd:ee:01"


def running(*steps):
    """A brought-up controller, then @steps."""
    return [*Controller().running(), *steps]


@pytest.mark.covers("core_receive", "HCI_EVENT_COMMAND_COMPLETE")
def test_a_second_command_is_not_sent_until_the_first_is_answered(core):
    steps = core(*running("name=X", complete(WRITE_LOCAL_NAME, b"\0")))
    first, second = steps[-2:]
    assert first.opcodes == [WRITE_LOCAL_NAME] and first["unanswered"] == "1"
    assert second.opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.covers("core_run", "core_wait")
def test_nothing_more_is_sent_as_time_passes_while_a_command_is_in_flight(core):
    steps = core(*running("name=X", "tick=1500"))
    assert steps[-1].opcodes == [] and steps[-1]["wait"] == str(COMMAND_TIMEOUT - 1500)


@pytest.mark.covers("HCI_EVENT_COMMAND_STATUS")
def test_a_command_status_completes_a_command_as_a_command_complete_does(core):
    steps = core(*running("name=X", status(WRITE_LOCAL_NAME)))
    assert steps[-1].opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.covers("HCI_EVENT_COMMAND_STATUS")
def test_a_command_status_that_refuses_the_command_completes_it_too(core):
    steps = core(*running("name=X", status(WRITE_LOCAL_NAME, 0x0C)))        # Command Disallowed
    assert steps[-1].opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.covers("HCI_EVENT_COMMAND_COMPLETE", "HCI_EVENT_COMMAND_STATUS")
@pytest.mark.parametrize("answer", [complete, status], ids=["complete", "status"])
def test_an_event_for_another_command_does_not_complete_the_one_in_flight(core, answer):
    returned = [b"\0"] if answer is complete else []
    steps = core(*running("name=X", answer(WRITE_SCAN_ENABLE, *returned), answer(WRITE_LOCAL_NAME, *returned)))
    other, own = steps[-2:]
    assert other.opcodes == [] and other["wait"] == str(COMMAND_TIMEOUT)    # the timer still runs for the name
    assert own.opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.covers("HCI_EVENT_COMMAND_COMPLETE")
def test_no_credit_holds_the_next_command_back_until_an_event_gives_one(core):
    steps = core(*running("name=X", complete(WRITE_LOCAL_NAME, b"\0", credits=0), "tick=1000",
                          complete(WRITE_SCAN_ENABLE, b"\0", credits=1)))
    held, later, credited = steps[-3:]
    assert held.opcodes == [] and later.opcodes == []
    assert credited.opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.covers("HCI_EVENT_COMMAND_COMPLETE")
def test_an_event_with_opcode_0_gives_a_credit_without_ending_a_command(core):
    # Command_Opcode 0x0000: the controller says only that it takes commands (Volume 4 Part E, 7.7.14)
    steps = core(*running("name=X", complete(WRITE_LOCAL_NAME, b"\0", credits=0), complete(0, b"", credits=1)))
    assert steps[-2].opcodes == [] and steps[-1].opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]
    assert steps[-1].state == "running"


@pytest.mark.covers("core_run", "core_wait", "CORE_EVENT_STATE")
def test_no_credit_for_the_credit_timeout_brings_the_controller_up_again(core):
    steps = core(*running("name=X", complete(WRITE_LOCAL_NAME, b"\0", credits=0), f"tick={CREDIT_TIMEOUT - 1}",
                          "tick=1"))
    held, almost, late = steps[-3:]
    assert held["wait"] == str(CREDIT_TIMEOUT) and almost["wait"] == "1"
    assert almost.events == [] and almost.opcodes == []
    assert late.events == ["state=starting"] and late.opcodes == [RESET]


@pytest.mark.covers("core_run", "core_wait")
def test_a_credit_in_time_ends_the_wait_for_one(core):
    steps = core(*running("name=X", complete(WRITE_LOCAL_NAME, b"\0", credits=0), "tick=3999",
                          complete(0, b"", credits=1), f"tick={CREDIT_TIMEOUT}"))
    assert steps[-1].events == [] and steps[-1].state == "running"
    assert steps[-2].opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.covers("core_run", "core_wait")
def test_a_command_not_answered_times_out_and_the_queue_carries_on(core):
    steps = core(*running("name=X", f"tick={COMMAND_TIMEOUT - 1}", "tick=1"))
    waiting, almost, late = steps[-3:]
    assert waiting["wait"] == str(COMMAND_TIMEOUT) and almost.opcodes == []
    assert late.opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE] and late.state == "running" and late.events == []


@pytest.mark.covers("core_run", "CORE_EVENT_STATE")
def test_three_commands_in_a_row_not_answered_bring_the_controller_up_again(core):
    steps = core(*running("name=X", "scan=1,1", f"tick={COMMAND_TIMEOUT}", f"tick={COMMAND_TIMEOUT}",
                          f"tick={COMMAND_TIMEOUT}"))
    first, second, third = steps[-3:]
    assert first.opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]
    assert second.opcodes == [WRITE_SCAN_ENABLE] and second.events == []
    assert third.opcodes == [RESET] and third.events == ["state=starting"]
    assert TIMEOUTS_MAX == 3


@pytest.mark.covers("core_run", "HCI_EVENT_COMMAND_COMPLETE")
def test_an_answer_between_timeouts_starts_the_count_again(core):
    # queued: name, EIR, scan, scan; the third one is answered
    steps = core(*running("name=X", "scan=1,1", "scan=0,0", f"tick={COMMAND_TIMEOUT}", f"tick={COMMAND_TIMEOUT}",
                          complete(WRITE_SCAN_ENABLE, b"\0"), f"tick={COMMAND_TIMEOUT}"))
    assert steps[-1].state == "running" and steps[-1].events == []
    assert opcodes(steps[-4:]) == [WRITE_EXTENDED_INQUIRY_RESPONSE, WRITE_SCAN_ENABLE, WRITE_SCAN_ENABLE]


# The program calls core_run() at the end of every step, which tries a refused packet once more: refuse=2 makes
# the transport refuse the call that queued it and that one.
@pytest.mark.covers("core_writable")
def test_a_packet_the_transport_refuses_stays_queued_until_it_is_writable(core):
    steps = core(*running("refuse=2", "scan=1,1", "writable"))
    refused, writable = steps[-2:]
    assert refused.sent == [] and refused["unanswered"] == "0"
    assert writable.sent == [packet(command(WRITE_SCAN_ENABLE, b"\x03"))]


@pytest.mark.covers("core_writable")
def test_a_packet_refused_after_an_answer_is_sent_when_the_transport_is_writable_again(core):
    steps = core(*running("name=X", "refuse=2", complete(WRITE_LOCAL_NAME, b"\0"), "writable"))
    refused, writable = steps[-2:]
    assert refused.sent == [] and writable.opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.covers("core_writable")
def test_a_refused_packet_does_not_arm_the_command_timer(core):
    steps = core(*running("refuse=2", "scan=1,1"))
    assert steps[-1]["wait"] == str(0xFFFFFFFF)


@pytest.mark.covers("HCI_EVENT_HARDWARE_ERROR", "CORE_EVENT_STATE")
def test_a_hardware_error_while_running_brings_the_controller_up_again(core):
    steps = core(*running(hardware_error(0x10), "auto", *RESET_WAITED))
    error, auto = steps[-4], steps[-1]
    assert error.events == ["state=starting"] and error.opcodes == [RESET]
    assert auto.state == "running" and auto.events == ["state=running"]
    assert opcodes(steps[-4:]) == BRINGUP


@pytest.mark.covers("HCI_EVENT_HARDWARE_ERROR")
def test_a_hardware_error_forgets_the_commands_queued(core):
    steps = core(*running("name=X", "scan=1,1", hardware_error(), "auto", *RESET_WAITED))
    assert opcodes(steps[-4:]) == BRINGUP            # the name and the scan mode once, as the bring-up writes them
    assert steps[-1]["unanswered"] == "0"


@pytest.mark.covers("HCI_EVENT_HARDWARE_ERROR")
def test_a_hardware_error_before_the_start_is_ignored(core):
    steps = core(hardware_error())
    assert steps[-1].state == "down" and steps[-1].events == [] and steps[-1].sent == []


@pytest.mark.covers("HCI_EVENT_HARDWARE_ERROR", "core_receive")
def test_octets_past_the_length_an_event_gives_are_ignored(core):
    steps = core(*running("rx=04100110ff"))
    assert steps[-1].events == ["state=starting"]


# Packets that carry a Hardware Error or a completion but are not whole, or are not events at all: none does anything.
MALFORMED = {
    "shorter-than-its-header-says": "041001",
    "shorter-than-the-handler-needs": "041000",
    "no-event-header": "04",
    "event-header-cut": "0410",
    "zero-length": "",
    "unknown-packet-type": "0910" "0110",
    "acl-data": "02100110",
    "command-from-the-controller": "0110010110",
    "unknown-event-code": "04ff0110",
    "complete-without-its-opcode": "040e020113",
    "status-without-its-opcode": "040f03000113",
}


@pytest.mark.parametrize("hex_packet", MALFORMED.values(), ids=MALFORMED.keys())
@pytest.mark.covers("core_receive", "HCI_EVENT_HARDWARE_ERROR", "HCI_EVENT_COMMAND_COMPLETE",
                    "HCI_EVENT_COMMAND_STATUS")
def test_a_malformed_packet_is_dropped_whole(core, hex_packet):
    steps = core(*running("name=X", f"rx={hex_packet}", complete(WRITE_LOCAL_NAME, b"\0")))
    dropped, answered = steps[-2:]
    assert dropped.state == "running" and dropped.events == [] and dropped.sent == []
    assert dropped["wait"] == str(COMMAND_TIMEOUT)                          # the name is still in flight
    assert answered.opcodes == [WRITE_EXTENDED_INQUIRY_RESPONSE]


@pytest.mark.parametrize("opcode", [RESET, READ_LOCAL_VERSION_INFORMATION, READ_BD_ADDR],
                         ids=lambda opcode: f"{opcode:04x}")
@pytest.mark.covers("HCI_EVENT_COMMAND_COMPLETE", "CORE_EVENT_STATE")
def test_a_command_complete_without_return_parameters_is_a_failure_of_the_command(core, opcode):
    answers = [step for step in Controller().answers() if not step.startswith(f"reply={opcode:04x}:")]
    steps = core(*answers, f"reply={opcode:04x}:", "start", "auto", *RESET_WAITED * 3)
    found = opcodes(steps)
    assert found.count(opcode) == 3 and steps[-1].state == "failed"         # CORE_BRINGUP_ATTEMPTS_MAX
    assert events(steps) == ["state=starting", "state=failed"]


@pytest.mark.covers("core_discover", "core_connect", "core_set_scan")
def test_the_queue_holds_16_commands_and_a_call_that_needs_one_more_says_so(core):
    up = running()
    scans = ["scan=1,1", "scan=0,0"] * (COMMANDS_MAX // 2) + ["scan=1,1"]       # 17 wanted, the one in flight included
    steps = core(*up, "status=0401:00", *scans, "discover", "connect=" + ADDRESS, "link=0", "auto", "discover")
    full, connect, link, auto, again = steps[-5:]
    assert full["result"] == str(FULL) and connect["result"] == str(-FULL)
    assert link["link.state"] == "free"
    # the 17th was dropped: every scan mode written after the bring-up is one of the first 16
    assert opcodes(steps[len(up):]).count(WRITE_SCAN_ENABLE) == COMMANDS_MAX
    assert auto.state == "running" and auto["unanswered"] == "0" and auto.events == []
    assert again["result"] == "0" and again.opcodes == [INQUIRY]


@pytest.mark.covers("core_time", "core_wait")
def test_what_is_started_after_a_long_wait_is_timed_from_the_time_the_core_was_told(core):
    # the stack slept 17 s; told the time first, the core gives the next command its full 2 s
    steps = core(*Controller().running(), "wait=17000", "scan=1,1", "tick=1999", "tick=1")
    scan, almost, over = steps[-3:]
    assert scan["wait"] == "2000" and almost["wait"] == "1" and over["wait"] == str(0xFFFFFFFF)
