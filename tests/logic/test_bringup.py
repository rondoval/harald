# SPDX-License-Identifier: MPL-2.0
"""Controller bring-up (core/bringup.c): the commands sent, in order and by what the controller has;
what a failure does; the wanted state written again when it changes."""
import pytest

from support import (BRINGUP, COMMAND_WRITE_DEFAULT_LINK_POLICY, FEATURE_BREDR_NOT_SUPPORTED,
                     FEATURE_EXTENDED_FEATURES, FEATURE_EXTENDED_INQUIRY, FEATURE_INQUIRY_RSSI, FEATURE_ROLE_SWITCH,
                     FEATURE_SNIFF, READ_BD_ADDR, READ_BUFFER_SIZE, READ_LOCAL_EXTENDED_FEATURES,
                     READ_LOCAL_SUPPORTED_COMMANDS, READ_LOCAL_SUPPORTED_FEATURES, READ_LOCAL_VERSION_INFORMATION,
                     RESET, RESET_WAIT, RESET_WAITED, SET_EVENT_MASK, WRITE_CLASS_OF_DEVICE,
                     WRITE_CONNECTION_ACCEPT_TIMEOUT,
                     WRITE_DEFAULT_LINK_POLICY_SETTINGS, WRITE_EXTENDED_INQUIRY_RESPONSE, WRITE_INQUIRY_MODE,
                     WRITE_LOCAL_NAME, WRITE_SCAN_ENABLE, Controller, bits, command, events, opcodes, packet)

pytestmark = pytest.mark.logic

ATTEMPTS = 3            # CORE_BRINGUP_ATTEMPTS_MAX
BRINGUP_TIMEOUT = 10000  # CORE_COMMAND_TIMEOUT_BRINGUP


def sent(steps, opcode):
    """The packets with @opcode sent over @steps."""
    return [entry for step in steps for entry, sent_opcode in zip([p for p in step.sent if p["hex"][:2] == "01"],
                                                                  step.opcodes) if sent_opcode == opcode]


@pytest.mark.covers("core_init", "core_start", "core_receive", "core_run", "core_event", "core_size",
                    "CORE_EVENT_STATE", "HCI_EVENT_COMMAND_COMPLETE", *[
                        "HCI_RESET", "HCI_READ_LOCAL_VERSION_INFORMATION", "HCI_READ_LOCAL_SUPPORTED_COMMANDS",
                        "HCI_READ_LOCAL_SUPPORTED_FEATURES", "HCI_READ_LOCAL_EXTENDED_FEATURES", "HCI_READ_BD_ADDR",
                        "HCI_READ_BUFFER_SIZE", "HCI_SET_EVENT_MASK", "HCI_WRITE_INQUIRY_MODE",
                        "HCI_WRITE_DEFAULT_LINK_POLICY_SETTINGS", "HCI_WRITE_CONNECTION_ACCEPT_TIMEOUT",
                        "HCI_WRITE_LOCAL_NAME", "HCI_WRITE_CLASS_OF_DEVICE", "HCI_WRITE_EXTENDED_INQUIRY_RESPONSE",
                        "HCI_WRITE_SCAN_ENABLE"])
def test_a_controller_that_needs_no_setup_is_brought_up_one_command_at_a_time(core):
    steps = core(*Controller().answers(), "start", "auto", *RESET_WAITED)
    start, auto = steps[-4], steps[-1]
    assert start.opcodes == [RESET] and start["unanswered"] == "1"
    assert start.events == ["state=starting"]
    assert opcodes(steps) == BRINGUP
    assert auto.state == "running" and auto["degraded"] == "0" and auto["unanswered"] == "0"
    assert auto.events == ["state=running"]


@pytest.mark.covers("HCI_SET_EVENT_MASK", "HCI_WRITE_INQUIRY_MODE", "HCI_WRITE_DEFAULT_LINK_POLICY_SETTINGS",
                    "HCI_WRITE_CONNECTION_ACCEPT_TIMEOUT", "HCI_WRITE_LOCAL_NAME", "HCI_WRITE_CLASS_OF_DEVICE",
                    "HCI_WRITE_EXTENDED_INQUIRY_RESPONSE", "HCI_WRITE_SCAN_ENABLE", "HCI_READ_LOCAL_EXTENDED_FEATURES")
def test_the_commands_carry_what_the_controller_s_features_allow_and_the_wanted_state(core):
    steps = core(*Controller().running())
    name = b"Amiga"
    response = bytes([len(name) + 1, 0x09]) + name
    expected = {
        READ_LOCAL_EXTENDED_FEATURES: b"\x01",
        # the base mask, Inquiry Result with RSSI (bit 33), Read Remote Extended Features Complete (bit 34)
        # and Extended Inquiry Result (bit 46)
        SET_EVENT_MASK: bytes.fromhex("fffffbff06400000"),
        WRITE_INQUIRY_MODE: b"\x02",
        WRITE_DEFAULT_LINK_POLICY_SETTINGS: b"\x05\x00",     # role switch and sniff
        WRITE_CONNECTION_ACCEPT_TIMEOUT: b"\x00\x7d",
        WRITE_LOCAL_NAME: name.ljust(248, b"\0"),
        WRITE_CLASS_OF_DEVICE: b"\x04\x01\x00",              # computer, desktop
        WRITE_EXTENDED_INQUIRY_RESPONSE: b"\0" + response.ljust(240, b"\0"),
        WRITE_SCAN_ENABLE: b"\x02",                          # page scan: connectable
    }
    for opcode, parameters in expected.items():
        assert sent(steps, opcode) == [packet(command(opcode, parameters))], f"{opcode:04x}"


@pytest.mark.covers("core_info")
def test_what_the_controller_reported_is_kept(core):
    controller = Controller()
    info = core(*controller.running(), "info")[-1].group("info")
    assert info == {
        "hci_version": "6", "hci_revision": str(0x1234), "lmp_version": "6", "lmp_subversion": str(0x5678),
        "manufacturer": "10", "acl_length": "1021", "acl_packets": "8", "address": controller.address,
        "features0": controller.features.hex(), "features1": controller.features1.hex(), "setup": "none",
    }


@pytest.mark.covers("HCI_READ_LOCAL_SUPPORTED_COMMANDS", "HCI_SET_EVENT_MASK")
def test_a_1_1_controller_is_asked_neither_for_its_commands_nor_given_an_event_mask(core):
    controller = Controller()
    controller.hci_version = 1
    found = opcodes(core(*controller.running()))
    assert READ_LOCAL_SUPPORTED_COMMANDS not in found and SET_EVENT_MASK not in found
    # and without the supported commands, nothing that depends on one is sent
    assert WRITE_DEFAULT_LINK_POLICY_SETTINGS not in found


@pytest.mark.parametrize("missing, skipped", [
    (FEATURE_INQUIRY_RSSI, WRITE_INQUIRY_MODE),
    (FEATURE_EXTENDED_INQUIRY, WRITE_EXTENDED_INQUIRY_RESPONSE),
    (FEATURE_EXTENDED_FEATURES, READ_LOCAL_EXTENDED_FEATURES),
], ids=["inquiry-rssi", "extended-inquiry", "extended-features"])
@pytest.mark.covers("HCI_WRITE_INQUIRY_MODE", "HCI_WRITE_EXTENDED_INQUIRY_RESPONSE",
                    "HCI_READ_LOCAL_EXTENDED_FEATURES")
def test_a_command_is_sent_only_when_the_controller_has_its_feature(core, missing, skipped):
    controller = Controller()
    features = {FEATURE_ROLE_SWITCH, FEATURE_SNIFF, FEATURE_INQUIRY_RSSI, FEATURE_EXTENDED_INQUIRY,
                FEATURE_EXTENDED_FEATURES} - {missing}
    controller.features = bits(*features)
    steps = core(*controller.running())
    assert steps[-1].state == "running"
    assert opcodes(steps) == [opcode for opcode in BRINGUP if opcode != skipped]


@pytest.mark.covers("HCI_WRITE_INQUIRY_MODE", "HCI_SET_EVENT_MASK", "HCI_WRITE_DEFAULT_LINK_POLICY_SETTINGS")
def test_without_extended_inquiry_results_come_with_rssi_and_the_mask_and_policy_follow_the_features(core):
    controller = Controller()
    controller.features = bits(FEATURE_INQUIRY_RSSI, FEATURE_SNIFF)
    steps = core(*controller.running())
    assert sent(steps, WRITE_INQUIRY_MODE) == [packet(command(WRITE_INQUIRY_MODE, b"\x01"))]
    assert sent(steps, SET_EVENT_MASK) == [packet(command(SET_EVENT_MASK, bytes.fromhex("fffffbff02000000")))]
    assert sent(steps, WRITE_DEFAULT_LINK_POLICY_SETTINGS) == [
        packet(command(WRITE_DEFAULT_LINK_POLICY_SETTINGS, b"\x04\x00"))]


@pytest.mark.covers("HCI_WRITE_DEFAULT_LINK_POLICY_SETTINGS")
def test_the_link_policy_is_written_only_when_the_command_is_supported(core):
    controller = Controller()
    controller.commands = bits(size=64)
    assert WRITE_DEFAULT_LINK_POLICY_SETTINGS not in opcodes(core(*controller.running()))
    assert COMMAND_WRITE_DEFAULT_LINK_POLICY == 44


@pytest.mark.parametrize("opcode", [RESET, READ_LOCAL_VERSION_INFORMATION, READ_LOCAL_SUPPORTED_FEATURES,
                                    READ_BD_ADDR, READ_BUFFER_SIZE, SET_EVENT_MASK],
                         ids=lambda opcode: f"{opcode:04x}")
@pytest.mark.covers("CORE_EVENT_STATE", "HCI_RESET", "HCI_READ_LOCAL_VERSION_INFORMATION",
                    "HCI_READ_LOCAL_SUPPORTED_FEATURES", "HCI_READ_BD_ADDR", "HCI_READ_BUFFER_SIZE",
                    "HCI_SET_EVENT_MASK")
def test_a_fatal_command_that_fails_starts_the_bring_up_again_and_the_third_failure_gives_up(core, opcode):
    controller = Controller()
    controller.failing = {opcode: 0x1F}
    steps = core(*controller.running(), *RESET_WAITED * (ATTEMPTS - 1))
    found = opcodes(steps)
    assert found.count(RESET) == ATTEMPTS and found.count(opcode) == ATTEMPTS
    assert found[-1] == opcode                      # nothing is sent after the last failure
    assert steps[-1].state == "failed" and steps[-1]["wait"] == str(0xFFFFFFFF)
    assert events(steps) == ["state=starting", "state=failed"]


@pytest.mark.parametrize("opcode", [READ_LOCAL_SUPPORTED_COMMANDS, READ_LOCAL_EXTENDED_FEATURES, WRITE_INQUIRY_MODE,
                                    WRITE_DEFAULT_LINK_POLICY_SETTINGS, WRITE_CONNECTION_ACCEPT_TIMEOUT,
                                    WRITE_LOCAL_NAME, WRITE_CLASS_OF_DEVICE, WRITE_EXTENDED_INQUIRY_RESPONSE,
                                    WRITE_SCAN_ENABLE], ids=lambda opcode: f"{opcode:04x}")
@pytest.mark.covers("HCI_READ_LOCAL_SUPPORTED_COMMANDS", "HCI_WRITE_INQUIRY_MODE", "HCI_WRITE_LOCAL_NAME",
                    "HCI_WRITE_CLASS_OF_DEVICE", "HCI_WRITE_SCAN_ENABLE")
def test_an_optional_command_that_fails_is_passed_over(core, opcode):
    controller = Controller()
    controller.failing = {opcode: 0x01}             # Unknown HCI Command
    steps = core(*controller.running())
    assert steps[-1].state == "running"
    assert opcodes(steps).count(RESET) == 1


@pytest.mark.covers("HCI_READ_LOCAL_SUPPORTED_FEATURES")
def test_a_controller_without_br_edr_is_not_brought_up(core):
    controller = Controller()
    controller.features = bits(FEATURE_BREDR_NOT_SUPPORTED)
    assert core(*controller.running(), *RESET_WAITED * (ATTEMPTS - 1))[-1].state == "failed"


@pytest.mark.parametrize("field", ["acl_length", "acl_packets"])
@pytest.mark.covers("HCI_READ_BUFFER_SIZE")
def test_a_controller_with_no_room_for_data_is_not_brought_up(core, field):
    controller = Controller()
    setattr(controller, field, 0)
    assert core(*controller.running(), *RESET_WAITED * (ATTEMPTS - 1))[-1].state == "failed"


@pytest.mark.covers("HCI_READ_BD_ADDR", "core_info")
def test_a_controller_without_an_address_runs_but_is_marked(core):
    controller = Controller()
    controller.address = "00:00:00:00:00:00"
    last = core(*controller.running())[-1]
    assert last.state == "running" and last["degraded"] == "2"


@pytest.mark.covers("HCI_READ_LOCAL_VERSION_INFORMATION")
def test_a_return_shorter_than_the_command_s_is_a_failure(core):
    controller = Controller()
    answers = [step for step in controller.answers() if not step.startswith("reply=1001:")]
    steps = core(*answers, "reply=1001:" + controller.version()[:-1].hex(), "start", "auto",
                 *RESET_WAITED * ATTEMPTS)
    assert steps[-1].state == "failed"


@pytest.mark.covers("core_run", "core_wait")
def test_a_command_the_controller_does_not_answer_times_out_and_the_bring_up_starts_again(core):
    controller = Controller()
    answers = [step for step in controller.answers() if not step.startswith("reply=1003:")]
    steps = core(*answers, "silent=1003", "start", "auto", *RESET_WAITED,
                 f"tick={BRINGUP_TIMEOUT - 1}", "tick=1", "auto", *RESET_WAITED, f"tick={BRINGUP_TIMEOUT}", "auto",
                 *RESET_WAITED, f"tick={BRINGUP_TIMEOUT}")
    waiting, early, late = steps[-11], steps[-10], steps[-9]
    assert waiting["wait"] == str(BRINGUP_TIMEOUT) and waiting.state == "starting"
    assert early.opcodes == [] and early["wait"] == "1"
    assert late.opcodes == [RESET]                                  # the second attempt
    assert steps[-1].state == "failed" and opcodes(steps).count(RESET) == ATTEMPTS


@pytest.mark.covers("core_run", "core_wait", "HCI_RESET")
def test_after_reset_the_bring_up_waits_before_its_next_command(core):
    steps = core(*Controller().answers(), "start", "auto", f"tick={RESET_WAIT - 1}", "tick=1")
    answered, early, late = steps[-3:]
    assert answered.sent == [] and answered["wait"] == str(RESET_WAIT)
    assert early.sent == [] and early["wait"] == "1"
    assert late.opcodes == [READ_LOCAL_VERSION_INFORMATION]


@pytest.mark.covers("core_stop")
def test_a_stop_during_the_wait_after_reset_sends_nothing_when_the_wait_would_have_ended(core):
    steps = core(*Controller().answers(), "start", "auto", "silent=0c03", "stop", f"tick={RESET_WAIT}")
    assert steps[-2].opcodes == [RESET] and steps[-2].state == "stopping"
    assert steps[-1].sent == []


@pytest.mark.covers("core_start")
def test_a_controller_that_was_given_up_can_be_started_again(core):
    controller = Controller()
    controller.failing = {RESET: 0x1F}
    working = Controller().answers()
    steps = core(*controller.running(), *working, "start", "auto")
    # the answers given later are used once the earlier ones for Reset are used up: the last repeats
    assert steps[len(controller.running()) - 1].state == "failed"
    assert steps[-2].events == ["state=starting"]


@pytest.mark.covers("core_set_name", "HCI_WRITE_LOCAL_NAME", "HCI_WRITE_EXTENDED_INQUIRY_RESPONSE")
def test_a_new_name_is_written_at_once_while_the_controller_runs(core):
    steps = core(*Controller().running(), "name=Amiga 1200", "auto")
    name = b"Amiga 1200"
    response = bytes([len(name) + 1, 0x09]) + name
    assert steps[-2].sent == [packet(command(WRITE_LOCAL_NAME, name.ljust(248, b"\0")))]
    assert steps[-1].sent == [packet(command(WRITE_EXTENDED_INQUIRY_RESPONSE, b"\0" + response.ljust(240, b"\0")))]


@pytest.mark.covers("core_set_name")
def test_a_name_set_before_the_start_is_the_one_written_and_a_long_one_is_shortened_in_the_response(core):
    name = "N" * 248
    steps = core(f"name={name}xyz", *Controller().running())
    response = bytes([239, 0x08]) + name[:238].encode()            # 0x08: a shortened name
    assert sent(steps, WRITE_LOCAL_NAME) == [packet(command(WRITE_LOCAL_NAME, name.encode()))]
    assert sent(steps, WRITE_EXTENDED_INQUIRY_RESPONSE) == [
        packet(command(WRITE_EXTENDED_INQUIRY_RESPONSE, b"\0" + response))]


@pytest.mark.parametrize("operands, value", [("0,0", 0), ("1,0", 2), ("0,1", 1), ("1,1", 3)])
@pytest.mark.covers("core_set_scan", "HCI_WRITE_SCAN_ENABLE")
def test_the_scan_mode_is_written_when_it_changes(core, operands, value):
    steps = core(*Controller().running(), f"scan={operands}")
    assert steps[-1].sent == [packet(command(WRITE_SCAN_ENABLE, bytes([value])))]


@pytest.mark.covers("core_set_scan")
def test_a_scan_mode_set_before_the_start_is_the_one_the_bring_up_writes(core):
    steps = core("scan=1,1", *Controller().running())
    assert sent(steps, WRITE_SCAN_ENABLE) == [packet(command(WRITE_SCAN_ENABLE, b"\x03"))]


@pytest.mark.covers("core_stop", "CORE_EVENT_STATE")
def test_stopping_resets_the_controller_and_is_down_once_that_is_answered(core):
    steps = core(*Controller().running(), "stop", "stop", "auto", "rx=040e0401030c00", "auto", "stop")
    stop, again, answered = steps[-6], steps[-5], steps[-4]
    assert stop.sent == [packet(command(RESET))] and stop.events == ["state=stopping"]
    assert stop.state == "stopping" and stop["wait"] == "1000"
    assert again.sent == [] and again.events == []                 # a second stop changes nothing
    assert answered.state == "down" and answered.events == ["state=down"]
    assert answered["wait"] == str(0xFFFFFFFF)
    assert steps[-1].sent == [] and steps[-1].events == [] and steps[-1].state == "down"


@pytest.mark.covers("core_stop")
def test_a_controller_that_does_not_answer_the_last_reset_is_down_after_a_second(core):
    controller = Controller()
    working = controller.answers()
    steps = core(*working, "start", "auto", "silent=0c03", "stop", "auto", "tick=999", "tick=1")
    assert steps[-2].state == "stopping" and steps[-2].events == []
    assert steps[-1].state == "down" and steps[-1].events == ["state=down"]


@pytest.mark.covers("core_stop", "core_start")
def test_a_stop_during_the_bring_up_ends_it_and_a_start_while_stopping_is_ignored(core):
    steps = core(*Controller().answers(), "start", "stop", "start", "auto")
    assert steps[-3].events == ["state=stopping"] and steps[-2].sent == [] and steps[-2].events == []
    assert steps[-1].state == "down"


@pytest.mark.covers("core_set_class", "HCI_WRITE_CLASS_OF_DEVICE")
def test_a_new_class_of_device_is_written_at_once_and_one_set_before_the_start_by_the_bring_up(core):
    steps = core("class=0x002540", *Controller().running(), "class=0x000104")
    assert sent(steps[:-1], WRITE_CLASS_OF_DEVICE) == [packet(command(WRITE_CLASS_OF_DEVICE, b"\x40\x25\x00"))]
    assert steps[-1].sent == [packet(command(WRITE_CLASS_OF_DEVICE, b"\x04\x01\x00"))]
