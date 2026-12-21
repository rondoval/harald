# SPDX-License-Identifier: MPL-2.0
"""Connections (core/link.c): paging a device, accepting and refusing one that pages us, the links' states, and
ending them."""
import struct

import pytest

from support import (HANDLE, RESET_WAITED, complete, linked,
                     ACCEPT_CONNECTION_REQUEST, CREATE_CONNECTION, DISCONNECT, REJECT_CONNECTION_REQUEST,
                     DATA_COMPLETE_NAME, Controller, address, command, connection_complete, connection_request,
                     disconnection_complete, eir_field, events, extended_inquiry_result, hardware_error,
                     inquiry_complete, inquiry_response, inquiry_result, opcodes, packet, remote_features)

pytestmark = pytest.mark.logic

A, B, C = (f"aa:bb:cc:dd:ee:{number:02x}" for number in range(1, 4))
OK, BUSY, UNKNOWN = "0", "2", "4"                       # CORE_OK, CORE_ERROR_BUSY, CORE_ERROR_UNKNOWN
NOT_RUNNING, ALREADY, FULL = "-1", "-2", "-3"           # core_connect(): a negated enum CoreResult
PAGE_TIMEOUT = "0x04"
UNSPECIFIED = "0x1f"
HANDLE = 0x0042
PLAIN = {"authenticated": "no", "encrypted": "no", "key_type": "0"}     # a link nothing secured yet
CONNECT_TIMEOUT = 30000         # CORE_CONNECT_TIMEOUT
DISCONNECT_TIMEOUT = 2000 + 2000    # CORE_DISCONNECT_TIMEOUT + CORE_COMMAND_TIMEOUT
LINKS_MAX = 8                   # CORE_LINKS_MAX
PACKET_TYPES = 0xCC18           # DM1 DH1 DM3 DH3 DM5 DH5 may be used (Volume 2 Part E, 7.1.5)
ROLE_PERIPHERAL = 1             # Accept_Connection_Request Role: remain Peripheral
LIMITED_RESOURCES = 0x0D        # Rejected due to Limited Resources
REMOTE_USER_TERMINATED = 0x13   # Remote User Terminated Connection
IDLE_TIME = 5000                # CORE_LINK_IDLE_TIME


def up(*steps):
    """A running controller that accepts Inquiry and every connection command (Command Status 0), then @steps."""
    answers = ["status=0401:00", "status=0405:00", "status=0406:00", "status=0409:00", "status=040a:00",
               "status=041b:00"]
    return [*Controller().running(), *answers, *steps]


def connected(*steps, device=A):
    """A running controller with a link up to @device (link 0, handle 0x42), then @steps."""
    return up(f"connect={device}", "auto", connection_complete(device, HANDLE), "auto", remote_features(HANDLE),
              *steps)


def create_connection(device: str, page_scan: int = 2, clock_offset: int = 0) -> dict[str, str]:
    """The Create Connection command: BD_ADDR, Packet_Type, Page_Scan_Repetition_Mode, a reserved octet,
    Clock_Offset, Allow_Role_Switch 1."""
    return packet(command(CREATE_CONNECTION, address(device) + struct.pack("<HBBHB", PACKET_TYPES, page_scan, 0,
                                                                         clock_offset, 1)))


def link(step) -> dict[str, str]:
    """The link a link=<number> step printed."""
    return step.group("link")


@pytest.mark.covers("core_connect", "core_link")
def test_connecting_to_an_unknown_device_pages_it_with_the_mode_that_suits_any_device(core):
    steps = core(*up(f"connect={A}", "link=0"))
    connect, state = steps[-2:]
    assert connect["result"] == "0" and connect.sent == [create_connection(A, page_scan=2, clock_offset=0)]
    assert link(state) == {"found": "yes", "address": A, "handle": "0", "state": "connecting", "incoming": "no",
                           **PLAIN}


@pytest.mark.covers("core_connect")
def test_connecting_to_a_discovered_device_uses_what_discovery_saw_of_it(core):
    found = extended_inquiry_result(A, eir_field(DATA_COMPLETE_NAME, b"Mouse"), page_scan=1, clock_offset=0x0123)
    steps = core(*up("discover", "auto", found, inquiry_complete(), f"connect={A}", "auto", f"connect={B}"))
    discovered, unknown = steps[-3], steps[-1]
    assert discovered.sent == [create_connection(A, page_scan=1, clock_offset=0x0123 | 0x8000)]    # bit 15: valid
    assert unknown.sent == [create_connection(B, page_scan=2, clock_offset=0)]


@pytest.mark.covers("core_connect")
def test_a_device_the_discovery_saw_without_its_name_is_paged_with_its_values_too(core):
    steps = core(*up("reply=0402:00", "discover", "auto",
                     inquiry_result(inquiry_response(A, page_scan=0, clock_offset=0x7FFF)), f"connect={A}", "auto"))
    # the inquiry that still runs is cancelled first (Inquiry Cancel, 0x0402): a controller that inquires may
    # refuse to page
    assert steps[-2].sent == [packet(command(0x0402))]
    assert steps[-1].sent == [create_connection(A, page_scan=0, clock_offset=0xFFFF)]


@pytest.mark.covers("core_connect")
def test_connecting_while_the_controller_is_not_running_is_refused(core):
    steps = core(*Controller().answers(), f"connect={A}", "start", f"connect={A}")
    assert [step["result"] for step in (steps[-3], steps[-1])] == [NOT_RUNNING, NOT_RUNNING]
    assert opcodes(steps).count(CREATE_CONNECTION) == 0


@pytest.mark.covers("core_connect", "core_link")
def test_a_second_link_to_the_same_device_is_refused_whatever_state_the_first_is_in(core):
    steps = core(*up(f"connect={A}", f"connect={A}", "auto", connection_complete(A, HANDLE), f"connect={A}",
                     "link=1"))
    connecting, second, _, up_, third, free = steps[-6:]
    assert connecting["result"] == "0" and second["result"] == ALREADY
    assert third["result"] == ALREADY and link(free)["state"] == "free"
    assert opcodes(steps).count(CREATE_CONNECTION) == 1


@pytest.mark.covers("core_connect", "core_link")
def test_all_8_slots_in_use_refuses_a_ninth_link(core):
    devices = [f"aa:bb:cc:dd:ee:{number:02x}" for number in range(10, 10 + LINKS_MAX + 1)]
    steps = core(*up(*[f"connect={name}" for name in devices], "auto", "link=8"))
    results = [step["result"] for step in steps[-11:-2] if "result" in step]
    assert results == [str(number) for number in range(LINKS_MAX)] + [FULL]
    assert opcodes(steps).count(CREATE_CONNECTION) == LINKS_MAX
    assert link(steps[-1])["found"] == "no"


@pytest.mark.covers("core_connect", "CORE_EVENT_LINK_UP", "HCI_EVENT_CONNECTION_COMPLETE", "core_link")
def test_a_connection_complete_brings_the_link_up_with_its_handle(core):
    steps = core(*up(f"connect={A}", "auto", connection_complete(A, HANDLE), "link=0", "auto",
                     remote_features(HANDLE)))
    up_step, state = steps[-4], steps[-3]
    assert up_step.events == ["link_up=0,0x00"]
    assert link(state) == {"found": "yes", "address": A, "handle": str(HANDLE), "state": "up", "incoming": "no",
                           **PLAIN}
    # the device's features are read next: Read Remote Supported Features carries the handle
    assert up_step.sent == [packet(command(0x041B, struct.pack("<H", HANDLE)))]
    assert steps[-1]["wait"] == str(IDLE_TIME)                     # only the link's idle time is counted


@pytest.mark.covers("HCI_EVENT_CONNECTION_COMPLETE", "CORE_EVENT_LINK_UP")
def test_the_highest_connection_handle_is_taken(core):
    steps = core(*up(f"connect={A}", "auto", connection_complete(A, 0x0EFF)))
    assert steps[-1].events == ["link_up=0,0x00"]


@pytest.mark.covers("HCI_EVENT_CONNECTION_COMPLETE", "CORE_EVENT_LINK_DOWN", "core_link")
@pytest.mark.parametrize("code", [0x04, 0x08, 0x0D, 0x0F])      # Page Timeout, Connection Timeout, ...
def test_a_connection_complete_with_a_failure_status_takes_the_link_down_with_it(core, code):
    steps = core(*up(f"connect={A}", "auto", connection_complete(A, 0, code), "link=0", f"connect={A}"))
    assert steps[-3].events == [f"link_down=0,0x{code:02x}"]
    assert link(steps[-2])["state"] == "free" and link(steps[-2])["address"] == A   # what the slot held stays readable
    assert steps[-1]["result"] == "0"


@pytest.mark.covers("CORE_EVENT_LINK_DOWN", "core_connect")
def test_a_create_connection_the_controller_refuses_takes_the_link_down_with_its_status(core):
    steps = core("status=0405:0c", *up(f"connect={A}", "auto", "link=0"))      # Command Disallowed
    assert steps[-2].events == ["link_down=0,0x0c"] and link(steps[-1])["state"] == "free"
    assert steps[-2]["wait"] == str(0xFFFFFFFF)


@pytest.mark.covers("CORE_EVENT_LINK_DOWN", "core_connect")
def test_a_create_connection_the_controller_does_not_answer_takes_the_link_down(core):
    steps = core("silent=0405", *up(f"connect={A}", "auto", "tick=2000"))
    assert steps[-1].events == [f"link_down=0,{UNSPECIFIED}"]


@pytest.mark.covers("CORE_EVENT_LINK_DOWN", "core_wait")
def test_no_connection_complete_in_30_seconds_takes_the_link_down_with_page_timeout(core):
    steps = core(*up(f"connect={A}", "auto", f"tick={CONNECT_TIMEOUT - 1}", "tick=1", "link=0"))
    paging, almost, over, state = steps[-4:]
    assert paging["wait"] == str(CONNECT_TIMEOUT) and almost.events == []
    assert over.events == [f"link_down=0,{PAGE_TIMEOUT}"] and link(state)["state"] == "free"


IGNORED = {
    "sco": connection_complete(A, HANDLE, link_type=0),
    "esco": connection_complete(A, HANDLE, link_type=2),
}


@pytest.mark.parametrize("complete", IGNORED.values(), ids=IGNORED.keys())
@pytest.mark.covers("HCI_EVENT_CONNECTION_COMPLETE")
def test_a_connection_complete_that_is_not_for_a_link_coming_up_is_ignored(core, complete):
    steps = core(*up(f"connect={A}", "auto", complete, "link=0"))
    assert steps[-2].events == [] and link(steps[-1])["state"] == "connecting"
    assert steps[-2]["wait"] == str(CONNECT_TIMEOUT)


@pytest.mark.covers("HCI_EVENT_CONNECTION_COMPLETE")
def test_a_connection_nobody_waits_for_is_disconnected(core):
    # Disconnect: the handle, then the reason Remote User Terminated Connection (0x13)
    steps = core(*up(f"connect={A}", "auto", connection_complete(B, 0x0077), "link=0"))
    assert steps[-2].sent == [packet(command(DISCONNECT, bytes.fromhex("770013")))] and steps[-2].events == []
    assert link(steps[-1])["state"] == "connecting"


@pytest.mark.covers("HCI_EVENT_CONNECTION_COMPLETE", "core_connect")
def test_a_page_given_up_is_cancelled_and_a_connection_that_still_comes_up_is_disconnected(core):
    # Create Connection Cancel (0x0408) carries the address
    steps = core(*up(f"connect={A}", "auto", f"tick={CONNECT_TIMEOUT}", connection_complete(A, 0x0077)))
    assert steps[-2].sent == [packet(command(0x0408, address(A)))]
    assert steps[-1].sent == [] and steps[-1]["unanswered"] == "1"       # the cancel is still to be answered
    late = core(*up("reply=0408:00" + address(A).hex(), f"connect={A}", "auto", f"tick={CONNECT_TIMEOUT}", "auto",
                    connection_complete(A, 0x0077)))
    assert late[-1].sent == [packet(command(DISCONNECT, bytes.fromhex("770013")))] and late[-1].events == []


@pytest.mark.covers("HCI_EVENT_CONNECTION_COMPLETE")
def test_a_second_connection_complete_for_a_link_that_is_up_changes_nothing(core):
    steps = core(*connected(connection_complete(A, HANDLE), connection_complete(A, 0x0099, code=0x08), "link=0"))
    assert steps[-3].events == [] and steps[-2].events == []
    assert steps[-3].sent == [] and steps[-2].sent == []
    assert link(steps[-1])["state"] == "up" and link(steps[-1])["handle"] == str(HANDLE)


@pytest.mark.covers("HCI_EVENT_CONNECTION_COMPLETE", "CORE_EVENT_LINK_DOWN")
def test_a_connection_handle_above_the_highest_one_does_not_bring_a_link_up(core):
    steps = core(*up(f"connect={A}", "auto", connection_complete(A, 0x0F00), "link=0"))
    assert steps[-2].events == [f"link_down=0,{UNSPECIFIED}"] and link(steps[-1])["state"] == "free"


@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST", "CORE_EVENT_LINK_UP", "core_link")
def test_a_device_that_pages_us_while_we_are_connectable_is_accepted_and_stays_peripheral(core):
    steps = core(*up(connection_request(A), "link=0", "auto", connection_complete(A, HANDLE), "link=0"))
    request, accepting, _, up_, state = steps[-5:]
    assert request.events == [] and request.sent == [
        packet(command(ACCEPT_CONNECTION_REQUEST, address(A) + bytes([ROLE_PERIPHERAL])))]
    assert link(accepting) == {"found": "yes", "address": A, "handle": "0", "state": "accepting", "incoming": "yes",
                               **PLAIN}
    assert up_.events == ["link_up=0,0x00"]
    assert link(state) == {"found": "yes", "address": A, "handle": str(HANDLE), "state": "up", "incoming": "yes",
                           **PLAIN}


@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST", "CORE_EVENT_LINK_DOWN")
def test_an_accepted_device_that_never_completes_is_given_up_after_30_seconds(core):
    steps = core(*up(connection_request(A), "auto", f"tick={CONNECT_TIMEOUT - 1}", "tick=1"))
    # Connection Accept Timeout Exceeded (0x10)
    assert steps[-2].events == [] and steps[-1].events == ["link_down=0,0x10"]


@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST", "CORE_EVENT_LINK_DOWN")
def test_an_accept_the_controller_refuses_takes_the_link_down_with_its_status(core):
    steps = core("status=0409:0c", *up(connection_request(A), "auto", "link=0"))
    assert steps[-2].events == ["link_down=0,0x0c"] and link(steps[-1])["state"] == "free"


@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST", "HCI_EVENT_CONNECTION_COMPLETE", "CORE_EVENT_LINK_DOWN")
def test_an_accepted_connection_that_fails_to_complete_is_down_with_the_status(core):
    steps = core(*up(connection_request(A), "auto", connection_complete(A, 0, 0x10)))      # Connection Accept Timeout
    assert steps[-1].events == ["link_down=0,0x10"]


@pytest.mark.parametrize("scan", ["0,0", "0,1"], ids=["not-visible", "discoverable-only"])
@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST", "core_link")
def test_a_device_that_pages_us_while_we_are_not_connectable_is_rejected(core, scan):
    steps = core(*up(f"scan={scan}", "auto", connection_request(A), "link=0"))
    assert steps[-2].sent == [packet(command(REJECT_CONNECTION_REQUEST, address(A) + bytes([LIMITED_RESOURCES])))]
    assert steps[-2].events == [] and link(steps[-1])["found"] == "yes" and link(steps[-1])["state"] == "free"


@pytest.mark.parametrize("link_type", [0, 2], ids=["sco", "esco"])
@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST")
def test_a_synchronous_connection_is_rejected_even_while_connectable(core, link_type):
    steps = core(*up(connection_request(A, link_type=link_type), "link=0"))
    assert steps[-2].sent == [packet(command(REJECT_CONNECTION_REQUEST, address(A) + bytes([LIMITED_RESOURCES])))]
    assert link(steps[-1])["state"] == "free"


@pytest.mark.parametrize("state", ["connecting", "up", "accepting"])
@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST", "core_link")
def test_a_request_from_a_device_that_has_a_link_is_rejected_and_the_link_is_left_alone(core, state):
    prepare = {"connecting": [f"connect={A}", "auto"],
               "up": [f"connect={A}", "auto", connection_complete(A, HANDLE), "auto", remote_features(HANDLE)],
               "accepting": [connection_request(A), "auto"]}[state]
    steps = core(*up(*prepare, connection_request(A), "link=0", "link=1"))
    request, first, second = steps[-3:]
    assert request.sent == [packet(command(REJECT_CONNECTION_REQUEST, address(A) + bytes([LIMITED_RESOURCES])))]
    assert link(first)["state"] == state and link(second)["state"] == "free"


@pytest.mark.covers("HCI_EVENT_CONNECTION_REQUEST", "core_link")
def test_a_request_is_rejected_when_all_slots_are_used(core):
    devices = [f"aa:bb:cc:dd:ee:{number:02x}" for number in range(10, 10 + LINKS_MAX)]
    steps = core(*up(*[f"connect={name}" for name in devices], "auto", connection_request(A), "auto"))
    assert steps[-2].sent == [packet(command(REJECT_CONNECTION_REQUEST, address(A) + bytes([LIMITED_RESOURCES])))]
    assert opcodes(steps).count(ACCEPT_CONNECTION_REQUEST) == 0


@pytest.mark.covers("core_disconnect", "CORE_EVENT_LINK_DOWN", "HCI_EVENT_DISCONNECTION_COMPLETE", "core_link")
def test_disconnecting_sends_the_handle_and_the_reason_and_the_completion_takes_the_link_down(core):
    steps = core(*connected("disconnect=0", "link=0", "auto", disconnection_complete(HANDLE, reason=0x16), "link=0"))
    disconnect, state, _, down, after = steps[-5:]
    assert disconnect["result"] == "0"
    assert disconnect.sent == [packet(command(DISCONNECT, struct.pack("<HB", HANDLE, REMOTE_USER_TERMINATED)))]
    assert link(state)["state"] == "disconnecting"
    assert down.events == ["link_down=0,0x16"] and link(after)["state"] == "free"


@pytest.mark.covers("HCI_EVENT_DISCONNECTION_COMPLETE", "CORE_EVENT_LINK_DOWN")
def test_the_remote_device_ending_a_link_takes_it_down_with_the_reason_it_gave(core):
    steps = core(*connected(disconnection_complete(HANDLE, reason=0x13), "link=0"))
    assert steps[-2].events == ["link_down=0,0x13"] and link(steps[-1])["state"] == "free"


@pytest.mark.covers("HCI_EVENT_DISCONNECTION_COMPLETE")
def test_a_disconnection_complete_with_a_failure_status_changes_nothing(core):
    steps = core(*connected("disconnect=0", "auto", disconnection_complete(HANDLE, reason=0x16, code=0x0C), "link=0"))
    assert steps[-2].events == [] and link(steps[-1])["state"] == "disconnecting"


@pytest.mark.covers("HCI_EVENT_DISCONNECTION_COMPLETE")
def test_a_disconnection_complete_for_a_handle_nobody_has_is_ignored(core):
    steps = core(*connected(disconnection_complete(HANDLE + 1), "link=0"))
    assert steps[-2].events == [] and link(steps[-1])["state"] == "up"


@pytest.mark.covers("HCI_EVENT_DISCONNECTION_COMPLETE")
def test_a_disconnection_complete_for_a_link_still_coming_up_is_ignored(core):
    steps = core(*up(f"connect={A}", "auto", disconnection_complete(0), "link=0"))
    assert steps[-2].events == [] and link(steps[-1])["state"] == "connecting"


@pytest.mark.covers("core_disconnect", "CORE_EVENT_LINK_DOWN")
def test_a_disconnect_that_never_completes_takes_the_link_down_after_the_timeouts(core):
    steps = core(*connected("disconnect=0", "auto", f"tick={DISCONNECT_TIMEOUT - 1}", "tick=1", "link=0"))
    waiting, almost, over, state = steps[-4:]
    assert waiting["wait"] == str(DISCONNECT_TIMEOUT) and almost.events == []
    assert len(over.events) == 1 and over.events[0].startswith("link_down=0,0x")
    assert link(state)["state"] == "free"


@pytest.mark.covers("core_disconnect", "CORE_EVENT_LINK_DOWN")
def test_a_disconnect_the_controller_refuses_leaves_the_link_to_its_timeout(core):
    steps = core("status=0406:0c", *connected("disconnect=0", "auto", "link=0", f"tick={DISCONNECT_TIMEOUT}"))
    assert steps[-3].events == [] and link(steps[-2])["state"] == "disconnecting"
    assert len(steps[-1].events) == 1 and steps[-1].events[0].startswith("link_down=0,0x")


@pytest.mark.covers("core_disconnect", "core_link")
def test_core_disconnect_says_why_it_cannot(core):
    steps = core(*up(f"connect={A}", "disconnect=0", "disconnect=1", "disconnect=8", "disconnect=1000", "auto",
                     connection_complete(A, HANDLE), "auto", remote_features(HANDLE), "disconnect=0",
                     "disconnect=0"))
    connecting, free, out_of_range, far = [step["result"] for step in steps[-10:-6]]
    assert (connecting, free, out_of_range, far) == (BUSY, UNKNOWN, UNKNOWN, UNKNOWN)
    first, second = steps[-2]["result"], steps[-1]["result"]
    assert (first, second) == ("0", BUSY)                     # a link that is being disconnected is busy too
    assert opcodes(steps).count(DISCONNECT) == 1


@pytest.mark.covers("core_link")
def test_core_link_knows_8_slots_and_no_more(core):
    steps = core(*up("link=7", "link=8", "link=1000"))
    assert [link(step)["found"] for step in steps[-3:]] == ["yes", "no", "no"]
    assert link(steps[-3])["state"] == "free"


@pytest.mark.covers("CORE_EVENT_LINK_DOWN", "HCI_EVENT_HARDWARE_ERROR", "core_connect")
def test_a_controller_reset_reports_every_link_down_and_frees_the_slots(core):
    steps = core(*up(f"connect={A}", f"connect={B}", "auto", connection_complete(A, HANDLE), connection_request(C),
                     "auto", hardware_error(), "link=0", "link=1", "link=2", "auto",
                     *RESET_WAITED, f"connect={C}"))
    reset, (first, second, third) = steps[-8], steps[-7:-4]
    assert reset.events == [f"link_down=0,{UNSPECIFIED}", f"link_down=1,{UNSPECIFIED}", f"link_down=2,{UNSPECIFIED}",
                            "state=starting"]
    assert [link(step)["state"] for step in (first, second, third)] == ["free"] * 3
    assert steps[-1]["result"] == "0"


@pytest.mark.covers("core_connect", "CORE_EVENT_LINK_DOWN")
def test_a_freed_slot_is_used_again_lowest_first(core):
    steps = core(*up(f"connect={A}", f"connect={B}", "auto", connection_complete(A, 0, 0x04),
                     f"connect={C}", "connect=aa:bb:cc:dd:ee:09", "link=0", "link=1"))
    third, fourth, first_slot, second_slot = steps[-4:]
    assert (third["result"], fourth["result"]) == ("0", "2")
    assert link(first_slot)["address"] == C and link(second_slot)["address"] == B
    assert events(steps[:-4]).count("link_down=0,0x04") == 1


@pytest.mark.covers("core_connect", "CORE_EVENT_LINK_DOWN")
def test_a_link_nothing_uses_is_ended_after_5_seconds(core):
    steps = core(*connected(f"tick={IDLE_TIME - 1}", "tick=1", "auto", disconnection_complete(HANDLE, reason=0x16)))
    early, idle, _, down = steps[-4:]
    assert early.sent == [] and early["wait"] == "1"
    assert idle.sent == [packet(command(DISCONNECT, struct.pack("<HB", HANDLE, 0x13)))]
    assert down.events == ["link_down=0,0x16"]


# The signal of a link ----------------------------------------------------------------------------------------------

READ_RSSI = 0x1405              # HCI_Read_RSSI (Volume 4 Part E 7.5.4)


def rssi_answer(value: int, handle: int = HANDLE, code: int = 0) -> str:
    """Command Complete of Read RSSI: Status, Handle, RSSI (signed)."""
    return complete(READ_RSSI, struct.pack("<BHb", code, handle, value))


@pytest.mark.covers("core_link_measure", "core_link", "CORE_EVENT_LINK_CHANGED")
def test_a_links_signal_is_read_from_the_controller_and_told_when_it_changes(core):
    steps = core(*linked("link=0", "measure=0", "measure=0", rssi_answer(-12), "link=0", "measure=0", rssi_answer(-12),
                         "measure=0", rssi_answer(3), "link=0"))[-10:]
    before, asked, again, answered, after, same, unchanged, third, changed, last = steps
    assert "link.rssi" not in before
    assert asked["result"] == "0" and asked.sent == [packet(command(READ_RSSI, struct.pack("<H", HANDLE)))]
    assert again["result"] == "2" and again.sent == []           # one answer is awaited at a time
    assert answered.events == ["link_changed=0,0x00"] and after["link.rssi"] == str(-12 & 0xFF)
    assert same["result"] == "0" and unchanged.events == []      # the same signal is no news
    assert third["result"] == "0" and changed.events == ["link_changed=0,0x00"] and last["link.rssi"] == "3"


@pytest.mark.covers("core_link_measure")
def test_a_signal_is_not_read_of_a_link_that_is_not_up_and_a_failed_or_foreign_answer_is_dropped(core):
    steps = core(*linked("measure=3", "measure=8", "measure=0", rssi_answer(-5, code=0x0C), "link=0", "measure=0",
                         rssi_answer(-5, handle=HANDLE + 1), "link=0"))[-8:]
    free, beyond, _, refused, after, _, foreign, still = steps
    assert free["result"] == "4" and beyond["result"] == "4"
    assert refused.events == [] and "link.rssi" not in after
    assert foreign.events == [] and "link.rssi" not in still
