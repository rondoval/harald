# SPDX-License-Identifier: MPL-2.0
"""Discovery (core/discovery.c): the inquiry, the devices its three result events report, the names of the devices
that did not send one, stopping, and what ends a discovery that goes wrong."""
import struct

import pytest

from support import (DATA_COMPLETE_NAME, DATA_SHORTENED_NAME, INQUIRY, INQUIRY_CANCEL, REMOTE_NAME_REQUEST,
                     REMOTE_NAME_REQUEST_CANCEL, EVENT_INQUIRY_RESULT_WITH_RSSI, RESET_WAITED,
                     Controller, address, command, eir_field, event, events, extended_inquiry_result,
                     hardware_error, inquiry_complete, inquiry_response, inquiry_result, opcodes, packet,
                     remote_name_complete)

pytestmark = pytest.mark.logic

A, B, C, D = (f"aa:bb:cc:dd:ee:{number:02x}" for number in range(1, 5))
OK, NOT_RUNNING, BUSY = "0", "1", "2"       # CORE_OK, CORE_ERROR_NOT_RUNNING, CORE_ERROR_BUSY
UNSPECIFIED = "0x1f"                         # Unspecified Error: how a discovery ends that was given up
INQUIRY_TIMEOUT = 8 * 1280 + 5000            # CORE_INQUIRY_LENGTH * CORE_INQUIRY_UNIT + CORE_INQUIRY_GRACE
NAME_TIMEOUT = 8000                          # CORE_NAME_TIMEOUT
NAMES_BUDGET = 10240                         # CORE_NAMES_BUDGET
COMMAND_TIMEOUT = 2000                       # CORE_COMMAND_TIMEOUT
DEVICES_MAX = 32                             # CORE_DEVICES_MAX
GIAC_INQUIRY = bytes.fromhex("338b9e") + bytes([8, 0])      # LAP 0x9E8B33 least significant octet first, 8 * 1.28 s


def up(*steps):
    """A running controller whose answers let a discovery through (Command Status for Inquiry and Remote Name
    Request, Command Complete for the cancels), then @steps. An answer given before this call is used first."""
    return [*Controller().running(), "status=0401:00", "status=0419:00", "reply=0402:00", "reply=041a:00", *steps]


def inquiring(*steps):
    """A running controller that has started a discovery and has had its Inquiry accepted, then @steps."""
    return up("discover", "auto", *steps)


def request(device: str, page_scan: int = 1, clock_offset: int = 0) -> dict[str, str]:
    """The Remote Name Request a discovery sends for @device: Page_Scan_Repetition_Mode, a reserved octet and
    Clock_Offset with bit 15 (valid) set."""
    return packet(command(REMOTE_NAME_REQUEST,
                          address(device) + struct.pack("<BBH", page_scan, 0, clock_offset | 0x8000)))


def device(step) -> dict[str, str]:
    """The device a device=<index> step printed."""
    return step.group("device")


@pytest.mark.covers("core_discover")
def test_the_inquiry_is_for_the_general_access_code_with_length_8_and_no_limit_on_responses(core):
    steps = core(*up("discover"))
    assert steps[-1]["result"] == OK
    assert steps[-1].sent == [packet(command(INQUIRY, GIAC_INQUIRY))]


@pytest.mark.parametrize("before", [[], ["start"]], ids=["down", "starting"])
@pytest.mark.covers("core_discover")
def test_a_discovery_cannot_start_while_the_controller_is_not_running(core, before):
    steps = core(*Controller().answers(), *before, "discover")
    assert steps[-1]["result"] == NOT_RUNNING and INQUIRY not in opcodes(steps)


@pytest.mark.covers("core_discover")
def test_a_discovery_cannot_start_after_the_controller_was_stopped(core):
    steps = core(*up("stop", "discover"))
    assert steps[-1]["result"] == NOT_RUNNING


@pytest.mark.covers("core_discover")
def test_a_discovery_cannot_start_while_another_runs_but_can_when_it_is_over(core):
    steps = core(*up("discover", "discover", "auto", "discover", inquiry_complete(), "discover"))
    results = [step["result"] for step in steps if "result" in step]
    assert results == [OK, BUSY, BUSY, OK]              # Inquiry Complete with no device found ends the discovery
    assert opcodes(steps).count(INQUIRY) == 2


@pytest.mark.covers("core_discover", "CORE_EVENT_DEVICE_FOUND", "HCI_EVENT_INQUIRY_RESULT", "core_device")
def test_an_inquiry_result_reports_the_device_with_what_it_says(core):
    response = inquiry_response(A, page_scan=2, device_class=b"\x04\x25\x00", clock_offset=0x1234)
    steps = core(*inquiring(inquiry_result(response), "device=0"))
    assert steps[-2].events == ["found=0,0x00"]
    assert device(steps[-1]) == {"found": "yes", "address": A, "class": "042500", "flags": "0", "rssi": "0",
                                 "page_scan_repetition": "2", "clock_offset": str(0x1234), "name": ""}


@pytest.mark.covers("CORE_EVENT_DEVICE_FOUND", "HCI_EVENT_INQUIRY_RESULT_WITH_RSSI", "core_device")
def test_an_inquiry_result_with_rssi_adds_the_signal_strength(core):
    response = inquiry_response(A, page_scan=1, device_class=b"\x04\x25\x00", clock_offset=0x7FFF, rssi=-40)
    steps = core(*inquiring(inquiry_result(response, code=EVENT_INQUIRY_RESULT_WITH_RSSI), "device=0"))
    assert steps[-2].events == ["found=0,0x00"]
    assert device(steps[-1]) == {"found": "yes", "address": A, "class": "042500", "flags": "1", "rssi": "-40",
                                 "page_scan_repetition": "1", "clock_offset": str(0x7FFF), "name": ""}


@pytest.mark.covers("CORE_EVENT_DEVICE_FOUND", "HCI_EVENT_INQUIRY_RESULT_WITH_RSSI")
def test_the_old_15_octet_form_of_the_rssi_result_is_read_too(core):
    first = inquiry_response(A, page_scan=2, device_class=b"\x04\x25\x00", clock_offset=0x1234, rssi=-33, old=True)
    second = inquiry_response(B, clock_offset=0x0222, rssi=-70, old=True)
    assert len(first) == len(second) == 15
    steps = core(*inquiring(inquiry_result(first, second, code=EVENT_INQUIRY_RESULT_WITH_RSSI), "device=0",
                            "device=1"))
    assert steps[-3].events == ["found=0,0x00", "found=1,0x00"]
    assert device(steps[-2]) | {"name": ""} == {"found": "yes", "address": A, "class": "042500", "flags": "1",
                                                 "rssi": "-33", "page_scan_repetition": "2",
                                                 "clock_offset": str(0x1234), "name": ""}
    assert (device(steps[-1])["address"], device(steps[-1])["rssi"], device(steps[-1])["clock_offset"]) == (
        B, "-70", str(0x0222))


@pytest.mark.covers("CORE_EVENT_DEVICE_FOUND", "HCI_EVENT_EXTENDED_INQUIRY_RESULT", "core_device")
def test_an_extended_inquiry_result_reports_the_device_and_its_name(core):
    data = eir_field(DATA_COMPLETE_NAME, b"Headset")
    steps = core(*inquiring(extended_inquiry_result(A, data, clock_offset=0x0101, rssi=-55,
                                                    device_class=b"\x04\x04\x24"), "device=0"))
    assert steps[-2].events == ["found=0,0x00"]
    # RSSI valid, a name, the name is complete, extended: 1 + 2 + 4 + 8
    assert device(steps[-1]) == {"found": "yes", "address": A, "class": "040424", "flags": "15", "rssi": "-55",
                                 "page_scan_repetition": "1", "clock_offset": str(0x0101), "name": "Headset"}


@pytest.mark.covers("CORE_EVENT_DEVICE_FOUND", "core_device")
def test_several_responses_in_one_event_are_several_devices(core):
    responses = [inquiry_response(name, rssi=-40 - index) for index, name in enumerate((A, B, C))]
    steps = core(*inquiring(inquiry_result(*responses, code=EVENT_INQUIRY_RESULT_WITH_RSSI), "device=0", "device=1",
                            "device=2", "device=3"))
    assert steps[-5].events == ["found=0,0x00", "found=1,0x00", "found=2,0x00"]
    assert [device(step).get("address") for step in steps[-4:]] == [A, B, C, None]
    assert [device(step).get("rssi") for step in steps[-4:-1]] == ["-40", "-41", "-42"]
    assert device(steps[-1])["found"] == "no"


TRUNCATED = {
    "inquiry-result": (0x02, inquiry_response(A)),
    "inquiry-result-with-rssi": (0x22, inquiry_response(A, rssi=-40)),
    "extended-inquiry-result": (0x2F, inquiry_response(A, rssi=-40)),
}


@pytest.mark.parametrize("code, response", TRUNCATED.values(), ids=TRUNCATED.keys())
@pytest.mark.covers("HCI_EVENT_INQUIRY_RESULT", "HCI_EVENT_INQUIRY_RESULT_WITH_RSSI",
                    "HCI_EVENT_EXTENDED_INQUIRY_RESULT")
def test_a_result_that_ends_before_its_response_does_is_dropped(core, code, response):
    # the event is as long as its header says, but the one response it counts is not whole
    steps = core(*inquiring(event(code, b"\x01" + response[:-1]), "device=0"))
    assert steps[-2].events == [] and device(steps[-1])["found"] == "no"


@pytest.mark.covers("HCI_EVENT_INQUIRY_RESULT", "HCI_EVENT_INQUIRY_RESULT_WITH_RSSI")
@pytest.mark.parametrize("code", [0x02, 0x22])
def test_a_result_without_responses_does_nothing(core, code):
    steps = core(*inquiring(event(code, b"\x00"), "device=0"))
    assert steps[-2].events == [] and device(steps[-1])["found"] == "no"


@pytest.mark.covers("CORE_EVENT_DEVICE_FOUND", "CORE_EVENT_DEVICE_CHANGED", "core_device")
def test_the_same_device_reported_again_is_one_device_and_news_only_when_its_name_changes(core):
    first = extended_inquiry_result(A, eir_field(DATA_SHORTENED_NAME, b"Head"), rssi=-60)
    again = extended_inquiry_result(A, eir_field(DATA_SHORTENED_NAME, b"Head"), rssi=-45)
    longer = extended_inquiry_result(A, eir_field(DATA_COMPLETE_NAME, b"Headset"), rssi=-45)
    steps = core(*inquiring(first, again, "device=0", longer, longer, "device=0", "device=1"))
    assert [step.events for step in steps[-7:-5]] == [["found=0,0x00"], []]
    assert device(steps[-5])["rssi"] == "-45"              # what it says now is kept
    assert [step.events for step in steps[-4:-2]] == [["changed=0,0x00"], []]
    assert device(steps[-2])["name"] == "Headset" and device(steps[-1])["found"] == "no"


@pytest.mark.covers("CORE_EVENT_DEVICE_FOUND", "CORE_EVENT_DEVICE_CHANGED")
def test_a_device_reported_with_a_name_after_it_was_found_without_one_is_changed(core):
    plain = inquiry_result(inquiry_response(A))
    steps = core(*inquiring(plain, extended_inquiry_result(A, eir_field(DATA_COMPLETE_NAME, b"Mouse"))))
    assert steps[-2].events == ["found=0,0x00"] and steps[-1].events == ["changed=0,0x00"]


@pytest.mark.covers("CORE_EVENT_DEVICE_FOUND", "core_device")
def test_a_discovery_remembers_32_devices_and_no_more(core):
    batches = [[inquiry_response(f"aa:bb:cc:dd:{high:02x}:{low:02x}") for low in range(11)] for high in range(3)]
    steps = core(*inquiring(*[inquiry_result(*batch) for batch in batches], "device=31", "device=32",
                            inquiry_result(inquiry_response("aa:bb:cc:dd:00:00"))))
    found = [name for name in events(steps) if name.startswith("found=")]
    assert found == [f"found={index},0x00" for index in range(DEVICES_MAX)]
    assert device(steps[-3])["found"] == "yes" and device(steps[-2])["found"] == "no"
    assert steps[-1].events == []                   # a device known already is not new, and is not the 33rd


# The data of an extended inquiry response and the name it gives. Structures are Length (type and data), type, data.
RESPONSES = {
    "complete-name": (eir_field(DATA_COMPLETE_NAME, b"Amiga"), "Amiga", "15"),
    "shortened-name": (eir_field(DATA_SHORTENED_NAME, b"Ami"), "Ami", "11"),
    "other-fields-skipped": (eir_field(0x01, b"\x06") + eir_field(0x03, b"\x0b\x11\x0e\x11") +
                             eir_field(0x0A, b"\x00") + eir_field(DATA_COMPLETE_NAME, b"Pad") +
                             eir_field(0x19, b"\xc1\x03"), "Pad", "31"),
    "later-complete-name-wins": (eir_field(DATA_SHORTENED_NAME, b"Pa") + eir_field(DATA_COMPLETE_NAME, b"Pad"),
                                 "Pad", "15"),
    "no-name": (eir_field(0x01, b"\x06") + eir_field(0x0A, b"\x04"), "", "9"),
    "zero-length-ends-the-list": (eir_field(DATA_COMPLETE_NAME, b"First") + b"\0" +
                                  eir_field(DATA_COMPLETE_NAME, b"Second"), "First", "15"),
    "zero-length-at-the-start": (b"\0" + eir_field(DATA_COMPLETE_NAME, b"Never"), "", "9"),
}


@pytest.mark.parametrize("data, name, flags", RESPONSES.values(), ids=RESPONSES.keys())
@pytest.mark.covers("HCI_EVENT_EXTENDED_INQUIRY_RESULT", "core_device")
def test_the_name_comes_from_the_extended_inquiry_response(core, data, name, flags):
    steps = core(*inquiring(extended_inquiry_result(A, data), "device=0"))
    assert device(steps[-1])["name"] == name and device(steps[-1])["flags"] == flags


@pytest.mark.covers("HCI_EVENT_EXTENDED_INQUIRY_RESULT", "core_device")
def test_a_field_longer_than_what_is_left_of_the_response_is_ignored_without_harm(core):
    # the response is full: a name, a filler, and a structure that says 0x20 octets with 3 left
    filler = eir_field(0xFF, bytes(229))
    data = eir_field(DATA_COMPLETE_NAME, b"Ok") + filler + bytes([0x20, DATA_COMPLETE_NAME]) + b"AB"
    assert len(data) == 240 - 1
    steps = core(*inquiring(extended_inquiry_result(A, data + b"C"), "device=0"))
    assert steps[-2].events == ["found=0,0x00"]
    assert device(steps[-1])["name"] == "Ok" and device(steps[-1])["flags"] == "15"


@pytest.mark.covers("HCI_EVENT_EXTENDED_INQUIRY_RESULT", "core_device")
def test_a_response_cut_short_in_a_field_still_reports_the_device(core):
    data = eir_field(DATA_COMPLETE_NAME, b"Ok") + bytes([0x20, DATA_COMPLETE_NAME, 0x41])
    steps = core(*inquiring(extended_inquiry_result(A, data, padding=False), "device=0"))
    assert steps[-2].events == ["found=0,0x00"]
    assert device(steps[-1])["name"] == "Ok" and device(steps[-1])["flags"] == "15"


def named(*devices):
    """The steps that report @devices, (address, rssi) or (address, None), then end the inquiry."""
    return [inquiry_result(inquiry_response(name, rssi=rssi, page_scan=2, clock_offset=0x0100 * (index + 1)),
                           code=EVENT_INQUIRY_RESULT_WITH_RSSI)
            for index, (name, rssi) in enumerate(devices)]


@pytest.mark.covers("HCI_EVENT_INQUIRY_COMPLETE", "HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE",
                    "CORE_EVENT_DEVICE_CHANGED", "CORE_EVENT_DISCOVERY_DONE")
def test_the_names_are_asked_for_one_at_a_time_the_strongest_signal_first(core):
    steps = core(*inquiring(
        inquiry_result(inquiry_response(A, rssi=-60, page_scan=2, clock_offset=0x1234), code=0x22),
        inquiry_result(inquiry_response(B, rssi=-40, page_scan=1, clock_offset=0x0010), code=0x22),
        inquiry_result(inquiry_response(D)),                                    # no signal strength: last
        extended_inquiry_result(C, eir_field(DATA_COMPLETE_NAME, b"Cee"), rssi=-30),    # has its name: not asked
        inquiry_complete(), "auto",
        remote_name_complete(B, "Bee"), "auto", remote_name_complete(A, "Ay"), "auto", remote_name_complete(D, "Dee"),
        "device=0", "device=1", "device=2", "device=3"))
    complete, _, named_b, _, named_a, _, named_d = steps[-11:-4]
    assert complete.sent == [request(B, 1, 0x0010)] and complete.events == []
    assert named_b.sent == [request(A, 2, 0x1234)] and named_b.events == ["changed=1,0x00"]
    assert named_a.sent == [request(D)] and named_a.events == ["changed=0,0x00"]
    assert named_d.sent == [] and named_d.events == ["changed=2,0x00", "discovery_done=0,0x00"]
    assert [device(step)["name"] for step in steps[-4:]] == ["Ay", "Bee", "Dee", "Cee"]
    # a name from a name request is a complete one; D has no signal strength, C sent an extended response
    assert [device(step)["flags"] for step in steps[-4:]] == ["7", "7", "6", "15"]


@pytest.mark.covers("HCI_EVENT_INQUIRY_COMPLETE", "CORE_EVENT_DISCOVERY_DONE")
def test_a_discovery_whose_devices_all_sent_their_names_ends_without_asking(core):
    steps = core(*inquiring(extended_inquiry_result(A, eir_field(DATA_COMPLETE_NAME, b"Ay")), inquiry_complete()))
    assert steps[-1].events == ["discovery_done=0,0x00"] and steps[-1].sent == []


@pytest.mark.covers("HCI_EVENT_INQUIRY_COMPLETE", "CORE_EVENT_DISCOVERY_DONE")
def test_a_discovery_that_found_nothing_ends_with_status_0(core):
    steps = core(*inquiring(inquiry_complete()))
    assert steps[-1].events == ["discovery_done=0,0x00"] and steps[-1].sent == []


@pytest.mark.covers("HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE", "CORE_EVENT_DISCOVERY_DONE")
def test_a_discovery_is_over_when_the_last_name_is_in_and_a_new_one_can_start(core):
    steps = core(*inquiring(*named((A, -50)), inquiry_complete(), "auto", remote_name_complete(A, "Ay"), "discover"))
    assert steps[-2].events == ["changed=0,0x00", "discovery_done=0,0x00"]
    assert steps[-1]["result"] == OK


@pytest.mark.covers("HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE", "CORE_EVENT_DEVICE_CHANGED")
def test_a_name_that_failed_changes_nothing_and_the_next_device_is_asked(core):
    steps = core(*inquiring(*named((A, -40), (B, -50)), inquiry_complete(), "auto",
                            remote_name_complete(A, "", code=0x04), "device=0"))        # Page Timeout
    assert steps[-2].events == [] and steps[-2].sent == [request(B, 2, 0x0200)]
    assert device(steps[-1])["name"] == "" and device(steps[-1])["flags"] == "1"


@pytest.mark.covers("HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE", "CORE_EVENT_DEVICE_CHANGED")
def test_a_name_event_without_the_name_changes_nothing_and_the_next_device_is_asked(core):
    short = event(0x07, bytes([0]) + address(A))                                 # Status and BD_ADDR only
    steps = core(*inquiring(*named((A, -40), (B, -50)), inquiry_complete(), "auto", short, "device=0"))
    assert steps[-2].events == [] and steps[-2].sent == [request(B, 2, 0x0200)]


@pytest.mark.covers("HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE")
def test_a_name_of_another_device_than_the_one_asked_is_ignored(core):
    steps = core(*inquiring(*named((A, -40), (B, -50)), inquiry_complete(), "auto", remote_name_complete(B, "Bee"),
                            "device=1"))
    assert steps[-2].events == [] and steps[-2].sent == []
    assert device(steps[-1])["name"] == ""


@pytest.mark.covers("HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE")
def test_a_name_with_no_discovery_under_way_is_ignored(core):
    steps = core(*up(remote_name_complete(A, "Ay"), "device=0"))
    assert steps[-2].events == [] and device(steps[-1])["found"] == "no"


@pytest.mark.covers("HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE", "CORE_EVENT_DEVICE_CHANGED")
def test_a_command_status_that_refuses_a_name_request_goes_on_to_the_next_device(core):
    steps = core("status=0419:0c", *inquiring(*named((A, -40), (B, -50)), inquiry_complete(), "auto", "auto"))
    assert [step.sent for step in steps[-3:]] == [[request(A, 2, 0x0100)], [request(B, 2, 0x0200)], []]
    assert steps[-1].events == [] and steps[-1].state == "running"


@pytest.mark.covers("HCI_EVENT_INQUIRY_COMPLETE", "CORE_EVENT_DISCOVERY_DONE")
def test_a_name_not_answered_in_time_goes_on_and_the_budget_for_all_names_ends_the_discovery(core):
    steps = core(*inquiring("tick=3000", *named((A, -40), (B, -50), (C, -60)), inquiry_complete(), "auto",
                            f"tick={NAME_TIMEOUT - 1}", "tick=1", "auto", "tick=2239", "tick=1",
                            remote_name_complete(C, "Cee")))
    waiting, almost, timed_out, next_one, almost_budget, budget_over, late = steps[-7:]
    assert waiting["wait"] == str(NAME_TIMEOUT) and almost["wait"] == "1"
    assert almost.sent == [] and almost.events == []
    # the request that was not answered is cancelled (Remote Name Request Cancel carries the address), then
    # the next device is asked
    assert timed_out.sent == [packet(command(REMOTE_NAME_REQUEST_CANCEL, address(A)))]
    assert next_one.sent == [request(B, 2, 0x0200)]
    # the budget of 10240 ms from Inquiry Complete leaves 2240 ms for the second request, and none for a third
    assert almost_budget["wait"] == "1" and almost_budget.events == []
    assert budget_over.events == ["discovery_done=0,0x00"]
    assert budget_over.sent == [packet(command(REMOTE_NAME_REQUEST_CANCEL, address(B)))]
    assert late.events == []                                    # a name that comes too late is ignored


@pytest.mark.covers("CORE_EVENT_DISCOVERY_DONE")
def test_the_second_name_request_gets_only_what_is_left_of_the_budget(core):
    steps = core(*inquiring(*named((A, -40), (B, -50)), inquiry_complete(), "auto", f"tick={NAME_TIMEOUT}", "auto"))
    assert steps[-1]["wait"] == str(NAMES_BUDGET - NAME_TIMEOUT)


@pytest.mark.covers("HCI_EVENT_INQUIRY_COMPLETE", "CORE_EVENT_DISCOVERY_DONE")
@pytest.mark.parametrize("code", [0x0C, 0x1F])
def test_an_inquiry_complete_with_a_failure_status_ends_the_discovery_with_it(core, code):
    steps = core(*inquiring(*named((A, -40)), inquiry_complete(code), "discover"))
    assert steps[-2].events == [f"discovery_done=0,0x{code:02x}"] and steps[-2].sent == []
    assert steps[-1]["result"] == OK


@pytest.mark.covers("CORE_EVENT_DISCOVERY_DONE", "core_discover")
def test_an_inquiry_the_controller_refuses_ends_the_discovery_with_its_status(core):
    steps = core("status=0401:0c", *up("discover", "auto", "discover"))     # Command Disallowed
    assert steps[-2].events == ["discovery_done=0,0x0c"] and steps[-2].state == "running"
    assert steps[-1]["result"] == OK


@pytest.mark.covers("CORE_EVENT_DISCOVERY_DONE")
def test_an_inquiry_the_controller_does_not_answer_ends_the_discovery(core):
    steps = core("silent=0401", *up("discover", "auto", f"tick={COMMAND_TIMEOUT - 1}", "tick=1"))
    assert steps[-2].events == [] and steps[-1].events == [f"discovery_done=0,{UNSPECIFIED}"]


@pytest.mark.covers("CORE_EVENT_DISCOVERY_DONE", "core_wait")
def test_an_inquiry_that_never_completes_is_given_up_after_its_length_and_a_grace(core):
    steps = core(*inquiring(f"tick={INQUIRY_TIMEOUT - 1}", "tick=1", "discover"))
    waiting, almost, over, again = steps[-4:]
    assert waiting["wait"] == str(INQUIRY_TIMEOUT) and almost.events == []
    assert over.events == [f"discovery_done=0,{UNSPECIFIED}"] and again["result"] == OK
    assert over.sent == [packet(command(INQUIRY_CANCEL))]        # the controller may still be inquiring


@pytest.mark.covers("core_discover_stop", "CORE_EVENT_DISCOVERY_DONE")
def test_stopping_during_the_inquiry_cancels_it_and_the_cancel_ends_the_discovery(core):
    steps = core(*inquiring("discover_stop", "auto", "discover_stop", "discover"))
    stop, answered, idle, again = steps[-4:]
    assert stop["result"] == OK and stop.sent == [packet(command(INQUIRY_CANCEL))]
    assert answered.events == ["discovery_done=0,0x00"]
    assert idle["result"] == BUSY and again["result"] == OK


@pytest.mark.covers("core_discover_stop", "CORE_EVENT_DISCOVERY_DONE")
def test_a_cancel_the_controller_refuses_with_command_disallowed_ends_the_discovery_all_the_same(core):
    steps = core("reply=0402:0c", *inquiring("discover_stop", "auto"))
    assert steps[-1].events == ["discovery_done=0,0x00"]


@pytest.mark.covers("core_discover_stop", "CORE_EVENT_DISCOVERY_DONE")
def test_a_cancel_not_answered_ends_the_discovery_after_the_command_timeout(core):
    steps = core("silent=0402", *inquiring("discover_stop", "auto", f"tick={COMMAND_TIMEOUT}"))
    assert steps[-2].events == [] and steps[-1].events == ["discovery_done=0,0x00"]


@pytest.mark.covers("core_discover_stop", "core_wait")
def test_the_inquiry_is_cancelled_after_it_was_accepted_when_it_is_stopped_before(core):
    steps = core(*up("discover", "discover_stop", "auto"))
    assert opcodes(steps[-3:]) == [INQUIRY, INQUIRY_CANCEL]
    assert steps[-1].events == ["discovery_done=0,0x00"]


@pytest.mark.covers("core_discover_stop", "CORE_EVENT_DISCOVERY_DONE")
def test_stopping_during_the_names_cancels_the_request_for_the_name_being_asked(core):
    steps = core(*inquiring(*named((A, -40), (B, -50)), inquiry_complete(), "auto", "discover_stop", "auto",
                            remote_name_complete(A, "Ay")))
    stop, answered, late = steps[-3:]
    assert stop["result"] == OK
    assert stop.sent == [packet(command(REMOTE_NAME_REQUEST_CANCEL, address(A)))]
    assert answered.events == ["discovery_done=0,0x00"]
    assert late.events == [] and late.sent == []


@pytest.mark.covers("core_discover_stop")
def test_stopping_when_nothing_runs_is_busy_and_so_is_stopping_twice(core):
    steps = core(*up("discover_stop", "discover", "auto", "discover_stop", "discover_stop"))
    idle, _, _, first, second = steps[-5:]
    assert (idle["result"], first["result"], second["result"]) == (BUSY, OK, BUSY)
    assert opcodes(steps).count(INQUIRY_CANCEL) == 1


@pytest.mark.covers("core_discover_stop")
def test_stopping_is_refused_while_the_controller_is_down(core):
    assert core("discover_stop")[-1]["result"] == BUSY


@pytest.mark.parametrize("kind", ["result", "complete", "name"])
@pytest.mark.covers("HCI_EVENT_INQUIRY_RESULT", "HCI_EVENT_INQUIRY_COMPLETE", "HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE",
                    "core_device")
def test_events_of_a_discovery_that_does_not_run_are_ignored(core, kind):
    steps = core(*up(
        {"result": inquiry_result(inquiry_response(A)), "complete": inquiry_complete(),
         "name": remote_name_complete(A, "Ay")}[kind], "device=0"))
    assert steps[-2].events == [] and steps[-2].sent == [] and device(steps[-1])["found"] == "no"


@pytest.mark.covers("HCI_EVENT_INQUIRY_RESULT", "HCI_EVENT_EXTENDED_INQUIRY_RESULT")
def test_results_that_come_after_the_inquiry_complete_are_ignored(core):
    steps = core(*inquiring(*named((A, -40)), inquiry_complete(), inquiry_result(inquiry_response(B)),
                            extended_inquiry_result(C), "device=1"))
    assert steps[-3].events == [] and steps[-2].events == [] and device(steps[-1])["found"] == "no"


@pytest.mark.covers("HCI_EVENT_INQUIRY_COMPLETE")
def test_an_inquiry_complete_while_the_names_are_asked_does_nothing(core):
    steps = core(*inquiring(*named((A, -40)), inquiry_complete(), "auto", inquiry_complete()))
    assert steps[-1].events == [] and steps[-1].sent == []


@pytest.mark.covers("core_discover", "core_device")
def test_a_new_discovery_forgets_the_devices_of_the_last(core):
    steps = core(*inquiring(*named((A, -40)), inquiry_complete(), "auto", remote_name_complete(A, "Ay"), "device=0",
                            "discover", "device=0", "auto", inquiry_result(inquiry_response(B)), "device=0"))
    assert device(steps[-6])["found"] == "yes"
    assert device(steps[-4])["found"] == "no"
    assert steps[-2].events == ["found=0,0x00"] and device(steps[-1])["address"] == B


@pytest.mark.parametrize("phase", ["inquiring", "naming"])
@pytest.mark.covers("CORE_EVENT_DISCOVERY_DONE", "HCI_EVENT_HARDWARE_ERROR", "core_discover")
def test_a_controller_reset_ends_a_discovery_and_the_controller_is_brought_up_again(core, phase):
    until = [] if phase == "inquiring" else [*named((A, -40)), inquiry_complete(), "auto"]
    steps = core(*inquiring(*until, hardware_error(), "discover", "auto", *RESET_WAITED, "discover"))
    reset, refused, running = steps[-6], steps[-5], steps[-1]
    assert reset.events == [f"discovery_done=0,{UNSPECIFIED}", "state=starting"]
    assert refused["result"] == NOT_RUNNING
    assert running["result"] == OK
