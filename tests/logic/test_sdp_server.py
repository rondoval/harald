# SPDX-License-Identifier: MPL-2.0
"""The service discovery server (core/sdp_server.c): publishing and withdrawing records, the channel a device opens to
the server, the three requests and what they find, answers in several parts, and the error for every kind of bad
request. The test plays the device: its requests and its reading of the answers are written from the specification
(Volume 3 Part B) in sdpserversupport.py."""
import random
import struct

import pytest

from sdpserversupport import (ADVANCED_AUDIO, ALL, ATTRIBUTE_RESPONSE, AUDIO_RECORD, AUDIO_SOURCE, AVDTP,
                              BROWSE_LIST, CLASS_LIST, ERROR_RESPONSE, HID, HID_RECORD, HIDP, INVALID_CONTINUATION,
                              INVALID_HANDLE, INVALID_PDU_SIZE, INVALID_SYNTAX, L2CAP, PROFILE_LIST, PROTOCOL_LIST,
                              PUBLIC_BROWSE_ROOT, RFCOMM, SEARCH_ATTRIBUTE_RESPONSE, SEARCH_RESPONSE, SERIAL_PORT,
                              SERIAL_RECORD, SERVER_CLASS, SERVER_HANDLE, SERVER_PAIRS, SERVICE_NAME,
                              SUPPORTED_FEATURES, Conversation, ask_step, attribute_parts, attribute_request, contents,
                              error_code, id_list, lists, opened, pairs, pattern, published, publishing, roomy,
                              search_attribute_request, search_parts, search_request, serving, split)
from support import (DISCONNECTION_REQUEST, DISCONNECTION_RESPONSE, FEATURE_SIMPLE_PAIRING, FIRST_CID, HANDLE,
                     OTHER_HANDLE, PEER_CID, RESET_WAITED, SDP_BOOLEAN, SDP_NIL, SDP_PSM, SDP_SEQUENCE, SDP_TEXT,
                     SDP_UNSIGNED, SDP_UUID, Controller, alt, attributes, bits, boolean, connection_complete,
                     data_rx, element, hardware_error, linked, nil, remote_features, s16, s8, sdp_pdu,
                     secure_controller, seq, sig_configuration_request, sig_connection_request,
                     sig_connection_response, sig_disconnection, sig_out, sig_rx, text, two_links, u16, u32, u64, u8,
                     url, uuid128, uuid16, uuid32, DEVICE)

pytestmark = pytest.mark.logic

OK, UNKNOWN, BUSY = "0", "4", "2"                       # enum CoreResult, as withdraw and listen return it
NOT_RUNNING, FULL, ARGUMENT = "-1", "-3", "-5"          # and negated, as core_sdp_publish() returns it
RECORDS_MAX = 12                                        # CORE_SDP_RECORDS_MAX
RECORD_MAX = 512                                        # CORE_SDP_RECORD_MAX
DEPTH_MAX = 8                                           # CORE_SDP_DEPTH_MAX
CLASSES = (CLASS_LIST, seq(uuid16(SERIAL_PORT)))        # the one attribute every record must have


def nested(depth: int) -> bytes:
    """A value of @depth sequences one inside the other, a nil element innermost."""
    value = nil()
    for _ in range(depth):
        value = seq(value)
    return value


def sized(total: int) -> bytes:
    """A serial port record of exactly @total octets, made long by its service name."""
    for length in range(total):
        record = attributes(CLASSES, (SERVICE_NAME, text("x" * length)))
        if len(record) == total:
            return record
    raise AssertionError(f"no record of {total} octets")


def number(value: bytes) -> int:
    """The value of an unsigned integer element."""
    return int.from_bytes(value[1:], "big")


def handles_of(found: list[list[tuple[int, bytes]]]) -> list[int]:
    """The handle of each attribute list."""
    return [number(dict(record)[0x0000]) for record in found]


# Publishing and withdrawing ---------------------------------------------------------------------------------------


@pytest.mark.covers("core_sdp_publish", "core_sdp_withdraw")
def test_records_take_the_lowest_free_numbers_from_0(core):
    steps = core(*linked(*publishing(AUDIO_RECORD, SERIAL_RECORD, HID_RECORD), "withdraw=1",
                         *publishing(SERIAL_RECORD, AUDIO_RECORD)))
    assert [step["result"] for step in steps[-6:]] == ["0", "1", "2", OK, "1", "3"]


@pytest.mark.covers("core_sdp_publish")
def test_a_record_is_refused_while_the_controller_is_not_running(core):
    script = [*publishing(AUDIO_RECORD), *Controller().answers(), "start", *publishing(AUDIO_RECORD), "auto",
              *RESET_WAITED, *publishing(AUDIO_RECORD), "stop", *publishing(AUDIO_RECORD)]
    steps = core(*script)
    results = [step["result"] for step, line in zip(steps, script) if line.startswith("publish=")]
    assert results == [NOT_RUNNING, NOT_RUNNING, "0", NOT_RUNNING]


@pytest.mark.covers("core_sdp_publish")
def test_twelve_records_fill_the_table_and_the_thirteenth_finds_it_full(core):
    steps = core(*linked(*publishing(*[SERIAL_RECORD] * (RECORDS_MAX + 1))))
    assert [step["result"] for step in steps[-RECORDS_MAX - 1:]] == [str(n) for n in range(RECORDS_MAX)] + [FULL]


INVALID = {
    "not-a-sequence": uuid16(SERIAL_PORT),
    "an-alternative": alt(u16(CLASS_LIST), seq(uuid16(SERIAL_PORT))),
    "empty": seq(),
    "an-octet-after-it": attributes(CLASSES) + b"\x00",
    "cut-short": attributes(CLASSES)[:-1],
    "its-size-past-its-end": bytes([0x35, len(attributes(CLASSES)) - 1]) + attributes(CLASSES)[2:],
    "its-size-short-of-its-end": bytes([0x35, len(attributes(CLASSES)) - 3]) + attributes(CLASSES)[2:],
    "the-handle-in-it": attributes((0x0000, u32(0x00010000)), CLASSES),
    "ids-descending": attributes(CLASSES, (SERVICE_NAME, text("a")), (PROTOCOL_LIST, seq(seq(uuid16(L2CAP))))),
    "an-id-twice": attributes(CLASSES, (SERVICE_NAME, text("a")), (SERVICE_NAME, text("b"))),
    "an-id-of-8-bits": seq(u8(CLASS_LIST), seq(uuid16(SERIAL_PORT))),
    "an-id-of-32-bits": seq(u32(CLASS_LIST), seq(uuid16(SERIAL_PORT))),
    "an-id-that-is-a-uuid": seq(uuid16(CLASS_LIST), seq(uuid16(SERIAL_PORT))),
    "an-id-without-a-value": seq(u16(CLASS_LIST), seq(uuid16(SERIAL_PORT)), u16(SERVICE_NAME)),
    "no-class-list": attributes((PROTOCOL_LIST, seq(seq(uuid16(L2CAP))))),
    "a-class-list-that-is-a-uuid": attributes((CLASS_LIST, uuid16(SERIAL_PORT))),
    "an-empty-class-list": attributes((CLASS_LIST, seq())),
    "a-class-list-with-a-number": attributes((CLASS_LIST, seq(uuid16(SERIAL_PORT), u16(SERIAL_PORT)))),
    "a-class-list-that-is-an-alternative": attributes((CLASS_LIST, alt(uuid16(SERIAL_PORT)))),
    "a-uuid-of-8-octets": attributes((CLASS_LIST, seq(element(SDP_UUID, bytes(8), 3)))),
    "a-uuid-of-1-octet": attributes(CLASSES, (SERVICE_NAME, element(SDP_UUID, b"\x01", 0))),
    "a-reserved-type": attributes(CLASSES, (SERVICE_NAME, element(9, b"\x00", 0))),
    "an-integer-sized-in-an-octet": attributes(CLASSES, (SERVICE_NAME, element(SDP_UNSIGNED, b"\x01", 5))),
    "a-text-of-a-fixed-size": attributes(CLASSES, (SERVICE_NAME, element(SDP_TEXT, b"ab", 1))),
    "a-boolean-of-2-octets": attributes(CLASSES, (SERVICE_NAME, element(SDP_BOOLEAN, b"\x00\x01", 1))),
    "a-nil-with-a-size": attributes(CLASSES, (SERVICE_NAME, element(SDP_NIL, b"", 5))),
    "a-sequence-of-a-fixed-size": attributes(CLASSES, (SERVICE_NAME, element(SDP_SEQUENCE, b"\x00\x00", 1))),
    "a-value-past-the-list": seq(u16(CLASS_LIST), seq(uuid16(SERIAL_PORT)), u16(SERVICE_NAME), bytes([0x25, 10])),
    "an-element-past-its-sequence": attributes(CLASSES, (PROTOCOL_LIST, bytes([0x35, 2, 0x19, 0x01]))),
    "nested-one-too-deep": attributes(CLASSES, (SERVICE_NAME, nested(DEPTH_MAX + 1))),
    "one-octet-too-long": sized(RECORD_MAX + 1),
}

VALID = {
    "the-smallest": attributes(CLASSES),
    "nested-as-deep-as-allowed": attributes(CLASSES, (SERVICE_NAME, nested(DEPTH_MAX))),
    "every-type-and-size": attributes(CLASSES, (SERVICE_NAME, seq(
        nil(), u8(1), u16(2), u32(3), u64(4), element(SDP_UNSIGNED, bytes(16)), s8(-1), s16(-2), uuid32(5),
        uuid128(6), text("t"), text("u", size_index=6), boolean(True), alt(u8(1), u16(2)), url("v")))),
    "sizes-in-two-and-four-octets": seq(u16(CLASS_LIST), seq(uuid16(SERIAL_PORT), size_index=7), size_index=6),
    "as-long-as-allowed": sized(RECORD_MAX),
    "a-class-of-128-bits": attributes((CLASS_LIST, seq(uuid128(SERIAL_PORT)))),
}


@pytest.mark.parametrize("record", INVALID.values(), ids=INVALID.keys())
@pytest.mark.covers("core_sdp_publish", "core_sdp_valid")
def test_a_record_that_does_not_hold_together_is_refused_and_takes_no_number(core, record):
    steps = core(*linked(f"valid={record.hex()}", *publishing(record, SERIAL_RECORD)))
    assert steps[-3]["valid"] == "no"
    assert steps[-2]["result"] == ARGUMENT
    assert steps[-1]["result"] == "0"


@pytest.mark.parametrize("record", VALID.values(), ids=VALID.keys())
@pytest.mark.covers("core_sdp_valid", "core_sdp_publish")
def test_a_record_that_holds_together_is_valid_without_a_controller_and_is_served_octet_for_octet(core, record):
    talk = Conversation(core, [f"valid={record.hex()}", *serving(record)])
    (handle,), _ = talk.handles(pattern(SERIAL_PORT))
    assert talk.found[0]["valid"] == "yes"
    found, _ = talk.attributes(handle)
    assert found == published(record, handle)


@pytest.mark.parametrize("record", [0, RECORDS_MAX - 1, RECORDS_MAX, 1000])
@pytest.mark.covers("core_sdp_withdraw")
def test_withdrawing_a_number_that_holds_no_record_is_unknown(core, record):
    steps = core(*linked(f"withdraw={record}"))
    assert steps[-1]["result"] == UNKNOWN


@pytest.mark.covers("core_sdp_withdraw")
def test_a_record_is_withdrawn_once(core):
    steps = core(*linked(*publishing(AUDIO_RECORD), "withdraw=0", "withdraw=0"))
    assert [step["result"] for step in steps[-2:]] == [OK, UNKNOWN]


@pytest.mark.covers("core_sdp_publish", "core_sdp_withdraw")
def test_a_controller_brought_up_again_has_no_records_until_they_are_published_again(core):
    again = [f"connect={DEVICE}", "auto", connection_complete(DEVICE, HANDLE), "auto", remote_features(HANDLE)]
    script = linked(*publishing(AUDIO_RECORD, SERIAL_RECORD), hardware_error(), "auto", *RESET_WAITED, "withdraw=0",
                    *again,
                    *opened(), controller=roomy())
    talk = Conversation(core, script)
    found, _ = talk.handles(pattern(PUBLIC_BROWSE_ROOT))
    withdrawn = script.index("withdraw=0")
    assert talk.found[withdrawn - 1].state == "running"
    assert talk.found[withdrawn]["result"] == UNKNOWN
    assert found == [SERVER_HANDLE]
    talk.add(*publishing(SERIAL_RECORD))
    found, _ = talk.handles(pattern(PUBLIC_BROWSE_ROOT))
    assert len(found) == 2


# The channel ------------------------------------------------------------------------------------------------------


@pytest.mark.covers("core_sdp_publish")
def test_a_device_opens_a_channel_to_the_server_and_no_security_is_asked_for(core):
    steps = core(*linked(sig_rx(sig_connection_request(0x10, SDP_PSM, PEER_CID)), "channel=0",
                         controller=secure_controller(), features=bits(FEATURE_SIMPLE_PAIRING)))
    assert steps[-2].sent == [sig_out(sig_connection_response(0x10, FIRST_CID, PEER_CID)),
                              sig_out(sig_configuration_request(1, PEER_CID))]
    assert steps[-2].opcodes == [] and steps[-2].events == []
    assert steps[-1].group("channel") == {"found": "yes", "psm": str(SDP_PSM), "mtu": "672", "link": "0",
                                          "state": "opening", "incoming": "yes"}


@pytest.mark.covers("core_listen", "core_unlisten")
def test_the_sdp_psm_is_the_servers_and_the_platform_cannot_listen_on_it(core):
    steps = core(*linked(f"listen={SDP_PSM},0", f"unlisten={SDP_PSM}"))
    assert steps[-2]["result"] == BUSY and steps[-1]["result"] == UNKNOWN


@pytest.mark.covers("core_sdp_publish")
def test_the_platform_hears_nothing_of_a_channel_to_the_server_and_the_device_closes_it(core):
    steps = core(*serving(AUDIO_RECORD), "channel=0", ask_step(search_request(1, pattern(AUDIO_SOURCE))),
                 sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x40, FIRST_CID, PEER_CID)), "channel=0")
    assert all(step.events == [] for step in steps[-7:])
    assert steps[-4]["channel.state"] == "open"
    assert steps[-2].sent == [sig_out(sig_disconnection(DISCONNECTION_RESPONSE, 0x40, FIRST_CID, PEER_CID))]
    assert steps[-1]["channel.state"] == "free"


@pytest.mark.covers("core_sdp_publish")
def test_an_empty_payload_is_not_answered_and_the_next_request_is(core):
    steps = core(*serving(AUDIO_RECORD), data_rx(FIRST_CID, b""), ask_step(search_request(1, pattern(AUDIO_SOURCE))))
    assert steps[-2].sent == []
    assert steps[-1]["answers"] == "1"


@pytest.mark.covers("core_sdp_publish")
def test_two_devices_asking_at_once_each_get_their_own_answers(core):
    first = {"handle": HANDLE, "local": FIRST_CID, "peer": PEER_CID}
    second = {"handle": OTHER_HANDLE, "local": FIRST_CID + 1, "peer": PEER_CID}
    talk = Conversation(core, two_links(*publishing(AUDIO_RECORD, SERIAL_RECORD, HID_RECORD), *opened(),
                                        *opened(handle=OTHER_HANDLE, local=FIRST_CID + 1), controller=roomy()))
    handles, _ = talk.handles(pattern(L2CAP), **first)
    asks = {"lists": (lambda transaction, state: search_attribute_request(transaction, pattern(L2CAP), id_list(ALL),
                                                                          40, state), SEARCH_ATTRIBUTE_RESPONSE,
                      first),
            "server": (lambda transaction, state: attribute_request(transaction, SERVER_HANDLE, id_list(ALL), 7,
                                                                    state), ATTRIBUTE_RESPONSE, second)}
    data = {name: b"" for name in asks}
    states = {name: b"" for name in asks}
    rounds = {name: 0 for name in asks}
    while any(rounds[name] == 0 or states[name] for name in asks):
        for name, (build, kind, channel) in asks.items():
            if rounds[name] == 0 or states[name]:
                rounds[name] += 1
                part, states[name] = attribute_parts(talk.ask(build(rounds[name], states[name]), **channel), kind)
                data[name] += part
    assert min(rounds.values()) > 2
    assert lists(data["lists"]) == [published(record, handle)
                                    for record, handle in zip((AUDIO_RECORD, SERIAL_RECORD, HID_RECORD), handles)]
    assert pairs(data["server"]) == SERVER_PAIRS


@pytest.mark.covers("core_sdp_publish")
def test_a_device_may_ask_on_two_channels_at_once(core):
    talk = Conversation(core, serving(AUDIO_RECORD) + opened(local=FIRST_CID + 1, peer=PEER_CID + 1, identifier=2))
    other = {"local": FIRST_CID + 1, "peer": PEER_CID + 1}
    first = talk.ask(attribute_request(1, SERVER_HANDLE, id_list(ALL), 7))
    second = talk.ask(attribute_request(1, SERVER_HANDLE, id_list(ALL), 7), **other)
    assert attribute_parts(first, ATTRIBUTE_RESPONSE) == attribute_parts(second, ATTRIBUTE_RESPONSE)
    found, _ = talk.attributes(SERVER_HANDLE, maximum=7, **other)
    assert found == SERVER_PAIRS


@pytest.mark.covers("core_sdp_publish")
def test_the_server_keeps_nothing_of_a_channel_so_a_continuation_state_goes_on_on_a_new_one(core):
    talk = Conversation(core, serving(AUDIO_RECORD))
    request = lambda transaction, state: attribute_request(transaction, SERVER_HANDLE, id_list(ALL), 7, state)
    head, state = attribute_parts(talk.ask(request(1, b"")), ATTRIBUTE_RESPONSE)
    talk.add(sig_rx(sig_disconnection(DISCONNECTION_REQUEST, 0x40, FIRST_CID, PEER_CID)),
             *opened(local=FIRST_CID, peer=PEER_CID + 1, identifier=2))
    rest, _ = talk.collect(lambda transaction, given: request(transaction, state if transaction == 1 else given),
                           ATTRIBUTE_RESPONSE, peer=PEER_CID + 1)
    assert pairs(head + rest) == SERVER_PAIRS


# Service Search ---------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("uuid, classes", [
    (AUDIO_SOURCE, [AUDIO_SOURCE]), (SERIAL_PORT, [SERIAL_PORT]), (L2CAP, [AUDIO_SOURCE, SERIAL_PORT, HID]),
    (PUBLIC_BROWSE_ROOT, [SERVER_CLASS, AUDIO_SOURCE, SERIAL_PORT]), (SERVER_CLASS, [SERVER_CLASS]),
    (AVDTP, [AUDIO_SOURCE]), (RFCOMM, [SERIAL_PORT]), (HIDP, [HID]), (ADVANCED_AUDIO, [AUDIO_SOURCE]),
    (0x1234, [])], ids=lambda value: f"{value:#06x}" if isinstance(value, int) else None)
@pytest.mark.covers("core_sdp_publish")
def test_a_service_search_gives_the_handle_of_each_record_with_the_uuid_anywhere_in_it(core, uuid, classes):
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD, HID_RECORD))
    found, _ = talk.handles(pattern(uuid))
    data, _ = talk.search_attributes(pattern(uuid), id_list(0x0000, CLASS_LIST))
    assert found == handles_of(lists(data))
    assert [dict(record)[CLASS_LIST] for record in lists(data)] == [seq(uuid16(value)) for value in classes]


@pytest.mark.covers("core_sdp_publish", "core_sdp_withdraw")
def test_handles_come_in_ascending_order_and_a_withdrawn_ones_is_not_given_again(core):
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD, HID_RECORD))
    before, _ = talk.handles(pattern(L2CAP))
    talk.add("withdraw=0", *publishing(AUDIO_RECORD))
    after, _ = talk.handles(pattern(L2CAP))
    assert before == sorted(set(before)) and len(before) == 3
    assert after == sorted(set(after)) and after[:2] == before[1:] and after[2] > before[2]
    assert all(handle > 0x0000FFFF for handle in before + after)


@pytest.mark.parametrize("form", [uuid16, uuid32, uuid128], ids=["16-bit", "32-bit", "128-bit"])
@pytest.mark.covers("core_sdp_publish")
def test_uuids_of_16_32_and_128_bits_compare_by_value(core, form):
    values = (SERIAL_PORT, AUDIO_SOURCE, HID)
    records = [attributes((CLASS_LIST, seq(made(value)))) for made, value in zip((uuid16, uuid32, uuid128), values)]
    talk = Conversation(core, serving(*records))
    found = [search_parts(answer[0])[1] for answer in
             talk.batch([search_request(index + 1, seq(form(value))) for index, value in enumerate(values)])]
    assert [len(handles) for handles in found] == [1, 1, 1]
    assert [handles[0] for handles in found] == sorted({handles[0] for handles in found})


@pytest.mark.covers("core_sdp_publish")
def test_a_128_bit_uuid_off_the_base_matches_only_itself(core):
    custom = bytes.fromhex("123456789abcdef0123456789abcdef0")
    talk = Conversation(core, serving(attributes((CLASS_LIST, seq(element(SDP_UUID, custom))))))
    found = talk.batch([search_request(1, seq(element(SDP_UUID, custom))), search_request(2, seq(uuid32(0x12345678))),
                        search_request(3, seq(uuid16(0x1234)))])
    assert [len(search_parts(answer[0])[1]) for answer in found] == [1, 0, 0]


@pytest.mark.parametrize("uuids, count", [
    ((AUDIO_SOURCE, L2CAP), 1), ((AUDIO_SOURCE, SERIAL_PORT), 0), ((AUDIO_SOURCE, AUDIO_SOURCE), 1),
    ((L2CAP, AVDTP, ADVANCED_AUDIO, PUBLIC_BROWSE_ROOT), 1), ((L2CAP, PUBLIC_BROWSE_ROOT), 2), ((L2CAP,), 3),
    (tuple([L2CAP] * 12), 3)], ids=["two-in-one", "one-in-each", "the-same-twice", "four-in-one", "two-in-two",
                                    "one-in-three", "twelve"])
@pytest.mark.covers("core_sdp_publish")
def test_a_record_matches_a_pattern_only_when_it_has_every_uuid_of_it(core, uuids, count):
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD, HID_RECORD))
    found, _ = talk.handles(pattern(*uuids))
    assert len(found) == count


@pytest.mark.covers("core_sdp_publish")
def test_a_uuid_is_found_at_any_depth_and_inside_an_alternative(core):
    deep = uuid16(0x2222)
    for _ in range(DEPTH_MAX - 1):
        deep = seq(deep)
    record = attributes(CLASSES, (PROTOCOL_LIST, alt(seq(seq(uuid16(L2CAP), u16(3))), seq(seq(uuid16(0x3333))))),
                        (0x0200, deep))
    talk = Conversation(core, serving(record))
    found = talk.batch([search_request(index + 1, pattern(uuid)) for index, uuid in enumerate((0x2222, 0x3333, L2CAP))])
    assert [len(search_parts(answer[0])[1]) for answer in found] == [1, 1, 1]


@pytest.mark.covers("core_sdp_publish")
def test_the_octets_of_a_uuid_inside_a_text_an_integer_or_a_url_are_no_uuid(core):
    record = attributes(CLASSES, (SERVICE_NAME, element(SDP_TEXT, uuid16(0x1234))), (0x0200, u32(0x19123400)),
                        (0x0201, element(8, uuid16(0x1234))))
    talk = Conversation(core, serving(record))
    found = talk.batch([search_request(1, pattern(0x1234)), search_request(2, pattern(SERIAL_PORT))])
    assert [len(search_parts(answer[0])[1]) for answer in found] == [0, 1]


@pytest.mark.parametrize("maximum, total", [(1, 1), (2, 2), (4, 4), (5, 4), (0xFFFF, 4)])
@pytest.mark.covers("core_sdp_publish")
def test_the_maximum_record_count_bounds_how_many_handles_are_given(core, maximum, total):
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD, AUDIO_RECORD))
    every, _ = talk.handles(pattern(PUBLIC_BROWSE_ROOT))
    count, handles, state = search_parts(talk.ask(search_request(2, pattern(PUBLIC_BROWSE_ROOT), maximum)))
    assert (count, handles, state) == (total, every[:total], b"")


@pytest.mark.covers("core_sdp_publish")
def test_a_service_search_that_finds_nothing_gives_no_handles(core):
    response = Conversation(core, serving(AUDIO_RECORD)).ask(search_request(1, pattern(0x1234)))
    assert response.pdu == SEARCH_RESPONSE and response.parameters == bytes.fromhex("0000" "0000" "00")


@pytest.mark.parametrize("mtu", [48, 60, 672])
@pytest.mark.covers("core_sdp_publish")
def test_handles_that_do_not_fit_one_response_are_continued_in_whole_handles(core, mtu):
    talk = Conversation(core, serving(*[SERIAL_RECORD] * RECORDS_MAX, mtu=mtu))
    found, responses = talk.handles(pattern(PUBLIC_BROWSE_ROOT))
    assert found == sorted(set(found)) and len(found) == RECORDS_MAX + 1 and found[0] == SERVER_HANDLE
    assert all(response.size <= mtu for response in responses)
    assert all(response.size + 4 > mtu for response in responses[:-1])
    assert (len(responses) > 1) == (mtu < 100)


# Service Attribute ------------------------------------------------------------------------------------------------


@pytest.mark.covers("core_sdp_publish")
def test_the_servers_own_record_has_handle_0_and_says_what_it_is(core):
    talk = Conversation(core, serving())
    found, _ = talk.attributes(SERVER_HANDLE)
    assert found == SERVER_PAIRS
    handles, _ = talk.handles(pattern(SERVER_CLASS))
    assert handles == [SERVER_HANDLE]


@pytest.mark.parametrize("index", [0, 1, 2], ids=["audio", "serial", "hid"])
@pytest.mark.covers("core_sdp_publish")
def test_a_service_attribute_request_gives_the_record_with_its_handle_first(core, index):
    records = (AUDIO_RECORD, SERIAL_RECORD, HID_RECORD)
    talk = Conversation(core, serving(*records))
    handles, _ = talk.handles(pattern(L2CAP))
    found, responses = talk.attributes(handles[index])
    assert found == published(records[index], handles[index]) and len(responses) == 1


@pytest.mark.parametrize("ids, wanted", [
    ((CLASS_LIST,), [CLASS_LIST]),
    ((0x0000,), [0x0000]),
    (((0x0000, 0x0004),), [0x0000, CLASS_LIST, PROTOCOL_LIST]),
    ((PROTOCOL_LIST, (PROFILE_LIST, SERVICE_NAME)), [PROTOCOL_LIST, PROFILE_LIST, SERVICE_NAME]),
    (((BROWSE_LIST, BROWSE_LIST),), [BROWSE_LIST]),
    (((0x0200, 0x02FF),), []),
    ((0x0002, 0x0003, 0x0006), []),
    ((SERVICE_NAME, CLASS_LIST), [CLASS_LIST, SERVICE_NAME]),
    (((0x0101, 0xFFFF),), [SUPPORTED_FEATURES]),
    ((ALL,), [0x0000, CLASS_LIST, PROTOCOL_LIST, BROWSE_LIST, PROFILE_LIST, SERVICE_NAME, SUPPORTED_FEATURES]),
], ids=["one-id", "the-handle", "a-range", "an-id-and-a-range", "a-range-of-one", "a-range-of-none",
        "ids-of-none", "out-of-order", "a-range-to-the-end", "every-id"])
@pytest.mark.covers("core_sdp_publish")
def test_an_attribute_id_list_picks_ids_and_ranges_and_the_answer_is_in_ascending_order(core, ids, wanted):
    talk = Conversation(core, serving(AUDIO_RECORD))
    (handle,), _ = talk.handles(pattern(AUDIO_SOURCE))
    found, _ = talk.attributes(handle, id_list(*ids))
    everything = dict(published(AUDIO_RECORD, handle))
    assert found == [(identifier, everything[identifier]) for identifier in wanted]


@pytest.mark.parametrize("handle", [0x00000001, 0x0000FFFF, 0x00012345, 0xFFFFFFFF])
@pytest.mark.covers("core_sdp_publish")
def test_a_handle_no_record_has_is_error_2(core, handle):
    response = Conversation(core, serving(AUDIO_RECORD)).ask(attribute_request(7, handle, id_list(ALL)))
    assert error_code(response) == INVALID_HANDLE and response.transaction == 7


@pytest.mark.covers("core_sdp_publish", "core_sdp_withdraw")
def test_the_handle_of_a_withdrawn_record_is_error_2(core):
    talk = Conversation(core, serving(AUDIO_RECORD))
    (handle,), _ = talk.handles(pattern(AUDIO_SOURCE))
    talk.add("withdraw=0", *publishing(AUDIO_RECORD))
    assert error_code(talk.ask(attribute_request(9, handle, id_list(ALL)))) == INVALID_HANDLE


@pytest.mark.parametrize("maximum", [7, 20, 41, 82, 83])
@pytest.mark.covers("core_sdp_publish")
def test_a_record_comes_in_parts_as_large_as_the_maximum_byte_count_allows_none_shorter_than_2(core, maximum):
    talk = Conversation(core, serving(AUDIO_RECORD))
    (handle,), _ = talk.handles(pattern(AUDIO_SOURCE))
    whole, _ = talk.collect(lambda transaction, state: attribute_request(transaction, handle, id_list(ALL), 0xFFFF,
                                                                         state), ATTRIBUTE_RESPONSE)
    data, responses = talk.collect(lambda transaction, state: attribute_request(transaction, handle, id_list(ALL),
                                                                                maximum, state), ATTRIBUTE_RESPONSE)
    parts = [attribute_parts(response, ATTRIBUTE_RESPONSE)[0] for response in responses]
    assert data == whole and pairs(data) == published(AUDIO_RECORD, handle)
    assert all(2 <= len(part) <= maximum for part in parts)
    assert [len(part) for part in parts[:-2]] == [maximum] * (len(parts) - 2)
    assert len(parts) == -(-len(whole) // maximum)


# Service Search Attribute -----------------------------------------------------------------------------------------


@pytest.mark.covers("core_sdp_publish")
def test_a_service_search_attribute_request_gives_a_list_for_each_record_that_matches(core):
    records = (AUDIO_RECORD, SERIAL_RECORD, HID_RECORD)
    talk = Conversation(core, serving(*records))
    handles, _ = talk.handles(pattern(L2CAP))
    data, responses = talk.search_attributes(pattern(L2CAP))
    assert lists(data) == [published(record, handle) for record, handle in zip(records, handles)]
    assert len(responses) == 1


@pytest.mark.covers("core_sdp_publish")
def test_a_record_with_none_of_the_attributes_asked_for_adds_no_list(core):
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD, HID_RECORD))
    data, _ = talk.search_attributes(pattern(L2CAP), id_list(SUPPORTED_FEATURES))
    assert lists(data) == [[(SUPPORTED_FEATURES, u16(0x0001))]]


@pytest.mark.covers("core_sdp_publish")
def test_a_service_search_attribute_request_that_finds_nothing_gives_an_empty_sequence(core):
    data, responses = Conversation(core, serving(AUDIO_RECORD)).search_attributes(pattern(0x1234))
    assert data == seq() and len(responses) == 1


@pytest.mark.parametrize("mtu, maximum", [(672, 200), (100, 0xFFFF)])
@pytest.mark.covers("core_sdp_publish")
def test_long_attribute_lists_take_a_two_octet_size_and_come_in_parts(core, mtu, maximum):
    long = attributes(CLASSES, (BROWSE_LIST, seq(uuid16(PUBLIC_BROWSE_ROOT))), (SERVICE_NAME, text("x" * 300)))
    talk = Conversation(core, serving(long, long, long, mtu=mtu))
    handles, _ = talk.handles(pattern(SERIAL_PORT))
    data, responses = talk.search_attributes(pattern(SERIAL_PORT), maximum=maximum)
    assert data[0] == 0x36 and int.from_bytes(data[1:3], "big") == len(data) - 3
    assert all(item[0] == 0x36 for item in split(contents(split(data)[0])))
    assert lists(data) == [published(long, handle) for handle in handles]
    parts = [attribute_parts(response, SEARCH_ATTRIBUTE_RESPONSE)[0] for response in responses]
    assert all(len(part) <= maximum and response.size <= mtu for part, response in zip(parts, responses))
    assert all(len(part) == maximum or response.size == mtu for part, response in zip(parts[:-1], responses))


# Continuation states ----------------------------------------------------------------------------------------------


def lists_request(maximum: int = 16):
    """A Service Search Attribute request for every attribute of the records with L2CAP, @maximum octets a part."""
    return lambda transaction, state: search_attribute_request(transaction, pattern(L2CAP), id_list(ALL), maximum,
                                                               state)


CONTINUED = {
    "search": (lambda transaction, state: search_request(transaction, pattern(PUBLIC_BROWSE_ROOT), 0xFFFF, state),
               SEARCH_RESPONSE, [SERIAL_RECORD] * RECORDS_MAX, 48),
    "attribute": (lambda transaction, state: attribute_request(transaction, SERVER_HANDLE, id_list(ALL), 7, state),
                  ATTRIBUTE_RESPONSE, [AUDIO_RECORD], None),
    "search-attribute": (lists_request(7), SEARCH_ATTRIBUTE_RESPONSE, [AUDIO_RECORD], None),
}


def state_of(response) -> bytes:
    """The continuation state a response ends with."""
    if response.pdu == SEARCH_RESPONSE:
        return search_parts(response)[2]
    return attribute_parts(response, response.pdu)[1]


def forgeries(state: bytes) -> list[bytes]:
    """States the server did not give: @state with one bit changed in each octet, and of other lengths and
    contents."""
    changed = [state[:at] + bytes([state[at] ^ bit]) + state[at + 1:] for at in range(len(state)) for bit in (1, 0x80)]
    return changed + [state[:-1], state + b"\x00", b"\x00" + state, bytes(len(state)), b"\xff" * len(state),
                      b"\x01", bytes(16), bytes(17), state * 2]


@pytest.mark.parametrize("kind", CONTINUED)
@pytest.mark.covers("core_sdp_publish")
def test_a_continuation_state_the_server_did_not_give_is_error_5_and_the_true_one_still_goes_on(core, kind):
    build, pdu, records, mtu = CONTINUED[kind]
    talk = Conversation(core, serving(*records, mtu=mtu))
    state = state_of(talk.ask(build(1, b"")))
    assert state
    false = forgeries(state)
    answers = talk.batch([build(index + 2, forged) for index, forged in enumerate(false)] + [build(99, state)])
    assert [(answer[0].transaction, error_code(answer[0])) for answer in answers[:-1]] == \
        [(index + 2, INVALID_CONTINUATION) for index in range(len(false))]
    assert answers[-1][0].pdu == pdu and answers[-1][0].transaction == 99


@pytest.mark.covers("core_sdp_publish")
def test_the_same_continuation_state_asked_for_again_gets_the_same_part_again(core):
    talk = Conversation(core, serving(AUDIO_RECORD))
    _, state = attribute_parts(talk.ask(lists_request()(1, b"")), SEARCH_ATTRIBUTE_RESPONSE)
    again = talk.batch([lists_request()(2, state), lists_request()(3, state)])
    second, third = (attribute_parts(answer[0], SEARCH_ATTRIBUTE_RESPONSE) for answer in again)
    assert second == third and second[0] != b""


@pytest.mark.covers("core_sdp_publish")
def test_a_continuation_state_given_for_another_request_is_error_5(core):
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD))
    _, state = attribute_parts(talk.ask(lists_request(7)(1, b"")), SEARCH_ATTRIBUTE_RESPONSE)
    others = [search_attribute_request(2, pattern(SERIAL_PORT), id_list(ALL), 7, state),
              search_attribute_request(3, pattern(L2CAP), id_list(CLASS_LIST), 7, state),
              search_attribute_request(4, pattern(L2CAP), id_list(ALL), 8, state),
              attribute_request(5, SERVER_HANDLE, id_list(ALL), 7, state),
              search_request(6, pattern(L2CAP), 0xFFFF, state)]
    assert [error_code(answer[0]) for answer in talk.batch(others)] == [INVALID_CONTINUATION] * len(others)


@pytest.mark.parametrize("change", [publishing(HID_RECORD), ["withdraw=1"]], ids=["published", "withdrawn"])
@pytest.mark.covers("core_sdp_publish", "core_sdp_withdraw")
def test_a_continuation_state_is_stale_once_a_record_is_published_or_withdrawn(core, change):
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD))
    _, state = attribute_parts(talk.ask(lists_request()(1, b"")), SEARCH_ATTRIBUTE_RESPONSE)
    talk.add(*change)
    assert error_code(talk.ask(lists_request()(2, state))) == INVALID_CONTINUATION
    data, _ = talk.collect(lists_request(), SEARCH_ATTRIBUTE_RESPONSE)
    assert len(lists(data)) == (3 if change != ["withdraw=1"] else 1)


# Bad requests -----------------------------------------------------------------------------------------------------


STATE = bytes(6)            # a continuation state of the length the server gives, to cut requests inside it
GOOD = {
    "search": search_request(1, pattern(L2CAP), 0xFFFF, STATE),
    "attribute": attribute_request(1, SERVER_HANDLE, id_list(ALL), 0xFFFF, STATE),
    "search-attribute": search_attribute_request(1, pattern(L2CAP), id_list(ALL), 0xFFFF, STATE),
}


def with_length(request: bytes, length: int) -> bytes:
    """@request with its ParameterLength set to @length."""
    return request[:3] + struct.pack(">H", length) + request[5:]


@pytest.mark.parametrize("kind", GOOD)
@pytest.mark.covers("core_sdp_publish")
def test_a_parameter_length_that_is_not_the_parameters_length_is_error_4(core, kind):
    request = GOOD[kind]
    size = len(request) - 5
    bad = [with_length(request, length) for length in (0, size - 1, size + 1, 0xFFFF)]
    bad += [request + b"\x00", with_length(request + b"\x00", size + 1)]
    answers = Conversation(core, serving(AUDIO_RECORD)).batch(bad)
    assert [(answer[0].transaction, error_code(answer[0])) for answer in answers] == [(1, INVALID_PDU_SIZE)] * len(bad)


@pytest.mark.parametrize("kind", GOOD)
@pytest.mark.covers("core_sdp_publish")
def test_a_request_cut_short_anywhere_is_error_4_also_when_its_length_says_so(core, kind):
    request = GOOD[kind]
    cuts = [with_length(request[:5 + length], length) for length in range(len(request) - 5)]
    answers = Conversation(core, serving(AUDIO_RECORD)).batch(cuts)
    assert [error_code(answer[0]) for answer in answers] == [INVALID_PDU_SIZE] * len(cuts)


@pytest.mark.covers("core_sdp_publish")
def test_a_pdu_shorter_than_its_header_is_error_4_with_what_transaction_id_it_has(core):
    short = [b"\x02", b"\x06\x12", b"\x06\x12\x34", b"\x04\x12\x34\x00"]
    answers = Conversation(core, serving(AUDIO_RECORD)).batch(short)
    assert [(answer[0].transaction, error_code(answer[0])) for answer in answers] == \
        [(0, INVALID_PDU_SIZE), (0, INVALID_PDU_SIZE), (0x1234, INVALID_PDU_SIZE), (0x1234, INVALID_PDU_SIZE)]


SYNTAX = {
    "a-pattern-that-is-a-uuid": search_request(1, uuid16(L2CAP)),
    "a-pattern-that-is-an-alternative": search_request(1, alt(uuid16(L2CAP))),
    "an-empty-pattern": search_request(1, seq()),
    "a-pattern-of-13-uuids": search_request(1, pattern(*range(0x1101, 0x110E))),
    "a-pattern-with-an-integer": search_request(1, seq(uuid16(L2CAP), u16(1))),
    "a-pattern-with-a-uuid-of-1-octet": search_request(1, seq(element(SDP_UUID, b"\x01", 0))),
    "a-pattern-with-a-uuid-of-8-octets": search_request(1, seq(element(SDP_UUID, bytes(8), 3))),
    "a-pattern-with-a-uuid-sized-in-an-octet": search_request(1, seq(element(SDP_UUID, b"\x01\x00", 5))),
    "a-pattern-with-a-sequence": search_request(1, seq(seq(uuid16(L2CAP)))),
    "a-pattern-element-past-its-sequence": search_request(1, bytes([0x35, 2, 0x19, 0x01])),
    "a-pattern-of-a-fixed-size": search_request(1, element(SDP_SEQUENCE, b"\x00", 0)),
    "no-handles-wanted": search_request(1, pattern(L2CAP), 0),
    "an-id-list-that-is-a-range": attribute_request(1, SERVER_HANDLE, u32(0x0000FFFF)),
    "an-empty-id-list": attribute_request(1, SERVER_HANDLE, seq()),
    "an-id-list-with-an-8-bit-id": attribute_request(1, SERVER_HANDLE, seq(u8(1))),
    "an-id-list-with-a-64-bit-range": attribute_request(1, SERVER_HANDLE, seq(u64(0xFFFF))),
    "an-id-list-with-a-signed-id": attribute_request(1, SERVER_HANDLE, seq(s16(1))),
    "an-id-list-with-a-uuid": attribute_request(1, SERVER_HANDLE, seq(uuid16(1))),
    "an-id-list-with-a-range-backwards": attribute_request(1, SERVER_HANDLE, seq(u32(0x00050001))),
    "an-id-list-in-a-sequence": attribute_request(1, SERVER_HANDLE, seq(seq(u16(1)))),
    "an-id-list-element-past-its-sequence": attribute_request(1, SERVER_HANDLE, bytes([0x35, 2, 0x09, 0x00])),
    "an-id-list-that-is-an-alternative": attribute_request(1, SERVER_HANDLE, alt(u16(1))),
    **{f"a-maximum-of-{maximum}-octets": attribute_request(1, SERVER_HANDLE, id_list(ALL), maximum)
       for maximum in range(7)},
    "a-search-attribute-maximum-of-6-octets": search_attribute_request(1, pattern(L2CAP), id_list(ALL), 6),
    "a-search-attribute-empty-pattern": search_attribute_request(1, seq(), id_list(ALL)),
    "a-search-attribute-empty-id-list": search_attribute_request(1, pattern(L2CAP), seq()),
    "bad-syntax-for-a-handle-there-is-not": attribute_request(1, 0x12345678, seq()),
    "bad-syntax-with-a-false-continuation-state": search_request(1, seq(), 0xFFFF, b"\x01\x02"),
}


@pytest.mark.covers("core_sdp_publish")
def test_parameters_that_are_not_what_the_request_needs_are_error_3(core):
    answers = Conversation(core, serving(AUDIO_RECORD)).batch(list(SYNTAX.values()))
    found = {name: error_code(answer[0]) for name, answer in zip(SYNTAX, answers)}
    assert found == {name: INVALID_SYNTAX for name in SYNTAX}


@pytest.mark.parametrize("pdu", [0x00, ERROR_RESPONSE, SEARCH_RESPONSE, ATTRIBUTE_RESPONSE, SEARCH_ATTRIBUTE_RESPONSE,
                                 0x08, 0x80, 0xFF], ids=lambda value: f"{value:#04x}")
@pytest.mark.covers("core_sdp_publish")
def test_a_pdu_that_is_no_request_is_error_3_with_its_transaction_id(core, pdu):
    response = Conversation(core, serving(AUDIO_RECORD)).ask(sdp_pdu(pdu, 0x4242, GOOD["search"][5:]))
    assert error_code(response) == INVALID_SYNTAX and response.transaction == 0x4242


@pytest.mark.parametrize("transaction", [0x0000, 0x0001, 0xABCD, 0xFFFF])
@pytest.mark.covers("core_sdp_publish")
def test_every_answer_carries_the_transaction_id_of_its_request(core, transaction):
    requests = [search_request(transaction, pattern(L2CAP)), search_request(transaction, seq()),
                attribute_request(transaction, 0x12345678, id_list(ALL)),
                search_attribute_request(transaction, pattern(L2CAP), id_list(ALL), 7, STATE),
                with_length(search_request(transaction, pattern(L2CAP)), 0)]
    answers = Conversation(core, serving(AUDIO_RECORD)).batch(requests)
    assert [answer[0].transaction for answer in answers] == [transaction] * len(requests)
    assert [answer[0].pdu for answer in answers] == [SEARCH_RESPONSE] + [ERROR_RESPONSE] * 4


def mutated(rng: random.Random, request: bytes) -> bytes:
    """@request with a few octets changed, cut short or lengthened."""
    data = bytearray(request)
    for _ in range(rng.randrange(1, 4)):
        data[rng.randrange(len(data))] = rng.randrange(256)
    if rng.random() < 0.3:
        data = data[:rng.randrange(1, len(data))]
    elif rng.random() < 0.3:
        data += bytes(rng.randrange(256) for _ in range(rng.randrange(1, 8)))
    return bytes(data)


@pytest.mark.covers("core_sdp_publish")
def test_whatever_a_device_sends_gets_one_answer_and_the_server_answers_as_before_after_it(core):
    rng = random.Random(20261120)
    garbage = [bytes(rng.randrange(256) for _ in range(rng.randrange(1, 60))) for _ in range(100)]
    garbage += [mutated(rng, request) for request in GOOD.values() for _ in range(40)]
    talk = Conversation(core, serving(AUDIO_RECORD, SERIAL_RECORD, HID_RECORD))
    answers = talk.batch(garbage)
    for payload, answer in zip(garbage, answers):
        assert len(answer) == 1, payload.hex()
        response = answer[0]
        if len(payload) >= 3:
            assert response.transaction == int.from_bytes(payload[1:3], "big"), payload.hex()
        if response.pdu == ERROR_RESPONSE:
            assert error_code(response) in (INVALID_HANDLE, INVALID_SYNTAX, INVALID_PDU_SIZE, INVALID_CONTINUATION)
        else:
            assert response.pdu == payload[0] + 1, payload.hex()
    data, _ = talk.search_attributes(pattern(L2CAP))
    assert len(lists(data)) == 3
