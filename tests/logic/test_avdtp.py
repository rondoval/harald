# SPDX-License-Identifier: MPL-2.0
"""The audio source (audio/source.h): AVDTP 1.3 signalling in both roles as GAVDP 1.3 and A2DP 1.4.1 profile it,
the SBC configuration, the media packet's headers and the service record. LogicAvdtp (tests/logic/avdtp.c) is the
platform; what a signal must look like comes from avdtpsupport.py, which builds it from the specifications."""
import pytest

from avdtpsupport import (
    ABORT, ACCEPT, ALL_ALLOCATIONS, ALL_BLOCKS, ALL_FREQUENCIES, ALL_MODES, ALL_SINK, ANSWER_MS, AAC, AUDIO, B4,
    B8, B12, B16, BAD_ACP_SEID, BAD_CP_FORMAT, BAD_LENGTH, BAD_MEDIA_TRANSPORT_FORMAT, BAD_PAYLOAD_FORMAT,
    BAD_SERV_CATEGORY, BAD_STATE, CHOSEN, CLOSE, CONTENT_PROTECTION, CONTINUE, DELAY_REPORT, DELAY_REPORTING,
    DISCOVER, DUAL, END, F16000, F32000, F44100, F48000, FOREVER, GENERAL_REJECT, GET_ALL_CAPABILITIES,
    GET_CAPABILITIES, GET_CONFIGURATION, GRACE_MS, HEADER_COMPRESSION, INVALID_ALLOCATION_METHOD,
    INVALID_BLOCK_LENGTH, INVALID_CAPABILITIES, INVALID_CHANNEL_MODE, INVALID_CODEC_TYPE, INVALID_CP_TYPE,
    INVALID_MAXIMUM_BITPOOL, INVALID_MINIMUM_BITPOOL, INVALID_SAMPLING_FREQUENCY, INVALID_SUBBANDS, JOINT,
    LOUDNESS, MEDIA, MEDIA_CODEC, MEDIA_TRANSPORT, MODE_MONO, MODE_STEREO, MONO, MPEG12, MTU, MULTIPLEXING,
    NOT_SUPPORTED_CHANNEL_MODE, NOT_SUPPORTED_CODEC_TYPE, NOT_SUPPORTED_COMMAND, NOT_SUPPORTED_MINIMUM_BITPOOL,
    NOT_SUPPORTED_SAMPLING_FREQUENCY, NOT_SUPPORTED_SUBBANDS, OPEN, PSM, RATE_48000, RECONFIGURE, RECOVERY, REJECT,
    REPORTING, SB4, SB8, SECURITY_CONTROL, SEID, SEP_IN_USE, SEP_NOT_IN_USE, SETUP_MS, SET_CONFIGURATION, SIGNALING,
    SINK_MS, SNR, SOURCE_CAPABILITIES, SRC, START, START_STREAM, STEREO, SUSPEND, SUSPEND_MS, UNSUPPORTED_CONFIGURATION,
    VENDOR, VIDEO, accept, block, by_sink, calls, capability, codec, command, data, endpoint, fragment,
    general_reject, incoming, media_header, open_call, opened, parse, play, present, reassemble, reject,
    sbc_capabilities, sbc_info, sdp_attributes, seid, sends, sent, started, to_configured, to_open, to_streaming,
    transport)

pytestmark = pytest.mark.logic

SINK_CHANNEL, SINK_MEDIA = 7, 8          # the channels by_sink() has the sink open


def state(avdtp, *script: str) -> dict[str, str]:
    """audio_source_device() of the first device after @script."""
    return avdtp(*script, "device=0")[-1].group("device")


def answers(steps, channel: int = SINK_CHANNEL) -> list[bytes]:
    """The messages the source sent on @channel over @steps, reassembled."""
    return [reassemble([packet]) for packet in sends(steps, channel)]


# The source sets up a stream ----------------------------------------------------------------------------------------


@pytest.mark.covers("audio_source_size", "audio_source_init", "audio_source_present", "audio_source_play",
                    "AudioSourceOps.open")
def test_playing_to_a_sink_opens_a_signalling_channel_on_the_avdtp_psm_with_medium_security(avdtp):
    steps = avdtp(present(1, block()), play())
    assert steps[0].calls == [] and steps[0].devices == 1
    assert steps[1].calls == [open_call(1, SIGNALING)] and steps[1].wait == FOREVER


@pytest.mark.covers("audio_source_channel_opened", "audio_source_channel_data", "AudioSourceOps.send")
def test_the_source_discovers_asks_for_all_capabilities_configures_and_opens(avdtp):
    steps = avdtp(*to_configured(), "device=0")
    assert steps[2].calls == [sent(SIGNALING, command(0, DISCOVER))] and steps[2].wait == ANSWER_MS
    assert steps[3].calls == [sent(SIGNALING, command(1, GET_ALL_CAPABILITIES, seid(1)))]
    assert steps[4].calls == [sent(SIGNALING, command(2, SET_CONFIGURATION, seid(1) + seid(SEID) + transport()
                                                      + codec(CHOSEN)))]
    assert steps[5].calls == [sent(SIGNALING, command(3, OPEN, seid(1)))]
    assert steps[6].group("device") | {"version": ""} == {
        "found": "yes", "id": "1", "state": "configured", "signaling": str(SIGNALING), "media": "0", "version": "",
        "remote": "1", "waiting": str(OPEN), "initiator": "yes"}


@pytest.mark.covers("AudioSourceOps.started", "AudioSourceOps.open")
def test_an_accepted_open_opens_the_media_channel_and_once_it_is_open_the_stream_is_started(avdtp):
    steps = avdtp(*to_streaming(media_mtu=895), "device=0")
    assert steps[6].calls == [open_call(1, MEDIA)] and steps[6].wait == FOREVER
    assert steps[7].calls == [sent(SIGNALING, command(4, START_STREAM, seid(1)))]
    assert steps[8].calls == [started(1, mtu=895)] and steps[8].wait == FOREVER
    assert steps[9].group("device")["state"] == "streaming" and steps[9].group("device")["media"] == str(MEDIA)


@pytest.mark.covers("audio_source_pause", "AUDIO_SOURCE_NOTICE_SUSPENDED")
def test_pause_suspends_the_stream_and_play_starts_it_again_with_the_same_configuration(avdtp):
    steps = avdtp(*to_streaming(), "pause=1", data(SIGNALING, accept(5, SUSPEND)), play(),
                  data(SIGNALING, accept(6, START_STREAM)))
    assert steps[9].calls == [sent(SIGNALING, command(5, SUSPEND, seid(1)))] and steps[9].wait == SUSPEND_MS
    assert steps[10].calls == ["notify 1 suspended"]
    assert steps[11].calls == [sent(SIGNALING, command(6, START_STREAM, seid(1)))]
    assert steps[12].calls == [started(1)]


CHOSEN_48000 = sbc_info(F48000, JOINT, B16, SB8, LOUDNESS, 2, 51)    # the source's choice from ALL_SINK at 48 kHz


@pytest.mark.covers("audio_source_play", "AUDIO_SOURCE_NOTICE_ENDED")
def test_play_at_another_rate_closes_the_stream_and_sets_it_up_anew_at_that_rate(avdtp):
    """Headphones connected to before a player starts have a stream at 44.1 kHz; the player plays at 48 kHz."""
    steps = avdtp(*to_streaming(), "pause=1", data(SIGNALING, accept(5, SUSPEND)), play(rate=RATE_48000),
                  data(SIGNALING, accept(6, CLOSE)), data(SIGNALING, accept(7, DISCOVER, endpoint(1))),
                  data(SIGNALING, accept(8, GET_ALL_CAPABILITIES, ALL_SINK)),
                  data(SIGNALING, accept(9, SET_CONFIGURATION)), data(SIGNALING, accept(10, OPEN)),
                  opened(MEDIA + 1), data(SIGNALING, accept(11, START_STREAM)))
    assert steps[11].calls == [sent(SIGNALING, command(6, CLOSE, seid(1)))]
    assert steps[12].calls == [f"close {MEDIA}", "notify 1 ended", sent(SIGNALING, command(7, DISCOVER))]
    assert steps[14].calls == [sent(SIGNALING, command(9, SET_CONFIGURATION, seid(1) + seid(SEID) + transport()
                                                       + codec(CHOSEN_48000)))]
    assert steps[16].calls == [open_call(1, MEDIA + 1)]
    assert steps[18].calls == [started(1, channel=MEDIA + 1, rate=RATE_48000, bitpool=51, maximum=51)]


@pytest.mark.covers("audio_source_play")
def test_a_streaming_stream_at_another_rate_is_closed_at_once_when_play_names_the_new_rate(avdtp):
    steps = avdtp(*to_streaming(), play(rate=RATE_48000))
    assert steps[9].calls == [sent(SIGNALING, command(5, CLOSE, seid(1)))]


@pytest.mark.covers("audio_source_play")
def test_a_stream_is_set_up_anew_once_for_a_rate_the_sink_does_not_offer(avdtp):
    only_44100 = sbc_capabilities(F44100, ALL_MODES, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 53)
    again = [data(SIGNALING, accept(6, DISCOVER, endpoint(1))),
             data(SIGNALING, accept(7, GET_ALL_CAPABILITIES, only_44100)),
             data(SIGNALING, accept(8, SET_CONFIGURATION)), data(SIGNALING, accept(9, OPEN)), opened(MEDIA + 1),
             data(SIGNALING, accept(10, START_STREAM))]
    steps = avdtp(*to_streaming(capabilities=only_44100), play(rate=RATE_48000), data(SIGNALING, accept(5, CLOSE)),
                  *again, play(rate=RATE_48000), "device=0")
    assert steps[9].calls == [sent(SIGNALING, command(5, CLOSE, seid(1)))]
    assert steps[16].calls == [started(1, channel=MEDIA + 1)]
    assert steps[17].calls == [] and steps[18].group("device")["state"] == "streaming"


@pytest.mark.covers("audio_source_play", "AudioSourceOps.started")
def test_a_stream_that_starts_at_another_rate_than_play_asked_for_meanwhile_is_set_up_anew_and_not_told(avdtp):
    """The service connects at 44.1 kHz when the stack starts; a player at 48 kHz starts during the set-up."""
    steps = avdtp(*to_open(), play(rate=RATE_48000), data(SIGNALING, accept(4, START_STREAM)))
    assert steps[8].calls == []
    assert steps[9].calls == [sent(SIGNALING, command(5, CLOSE, seid(1)))]


@pytest.mark.covers("audio_source_play")
def test_play_at_the_streams_own_rate_leaves_the_stream_as_it_is(avdtp):
    steps = avdtp(*to_streaming(rate=RATE_48000), play(rate=RATE_48000), "device=0")
    assert steps[9].calls == [] and steps[10].group("device")["state"] == "streaming"


@pytest.mark.covers("audio_source_release", "AudioSourceOps.close", "AUDIO_SOURCE_NOTICE_ENDED")
def test_release_closes_the_stream_then_its_media_channel_then_the_signalling_channel(avdtp):
    steps = avdtp(*to_streaming(), "release=1", data(SIGNALING, accept(5, CLOSE)), "device=0")
    assert steps[9].calls == [sent(SIGNALING, command(5, CLOSE, seid(1)))]
    assert steps[10].calls == [f"close {MEDIA}", "notify 1 ended", f"close {SIGNALING}"]
    assert steps[11].group("device")["state"] == "idle" and steps[11].group("device")["signaling"] == "0"
    assert steps[11].devices == 1


@pytest.mark.covers("audio_source_release")
def test_release_of_a_paused_stream_closes_it_as_well(avdtp):
    steps = avdtp(*to_streaming(), "pause=1", data(SIGNALING, accept(5, SUSPEND)), "release=1",
                  data(SIGNALING, accept(6, CLOSE)))
    assert steps[11].calls == [sent(SIGNALING, command(6, CLOSE, seid(1)))]
    assert steps[12].calls == [f"close {MEDIA}", "notify 1 ended", f"close {SIGNALING}"]


@pytest.mark.covers("audio_source_release")
def test_release_during_the_set_up_waits_for_the_answer_then_closes_what_was_made(avdtp):
    steps = avdtp(*to_configured(), "release=1", data(SIGNALING, accept(3, OPEN)), opened(MEDIA),
                  data(SIGNALING, accept(4, CLOSE)))
    assert steps[6].calls == []
    assert steps[7].calls == [open_call(1, MEDIA), sent(SIGNALING, command(4, CLOSE, seid(1)))]
    assert steps[8].calls == []
    assert steps[9].calls == [f"close {MEDIA}", "notify 1 ended", f"close {SIGNALING}"]


@pytest.mark.covers("audio_source_release", "audio_source_play")
def test_release_of_a_sink_without_a_stream_closes_its_signalling_channel_and_play_opens_it_again(avdtp):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), "release=1", play())
    assert steps[2].calls == [f"close {SINK_CHANNEL}"]
    assert steps[3].calls == [open_call(1, SIGNALING)]


@pytest.mark.covers("audio_source_pause")
def test_pause_during_the_set_up_stops_at_an_open_stream_and_play_starts_it(avdtp):
    steps = avdtp(*to_configured(), "pause=1", data(SIGNALING, accept(3, OPEN)), opened(MEDIA), play(),
                  data(SIGNALING, accept(4, START_STREAM)))
    assert steps[8].calls == [] and steps[8].wait == FOREVER
    assert steps[9].calls == [sent(SIGNALING, command(4, START_STREAM, seid(1)))]
    assert steps[10].calls == [started(1)]


@pytest.mark.covers("audio_source_pause")
def test_pause_without_a_stream_sets_nothing_up(avdtp):
    steps = avdtp(present(1, block()), "pause=1", incoming(1, SINK_CHANNEL), "pause=1")
    assert calls(steps) == []


@pytest.mark.covers("AudioSourceOps.send")
def test_transaction_labels_count_up_by_one_a_command_and_wrap_after_fifteen(avdtp):
    script = list(to_streaming())
    for label in range(5, 21, 2):
        script += ["pause=1", data(SIGNALING, accept(label % 16, SUSPEND)), play(),
                   data(SIGNALING, accept((label + 1) % 16, START_STREAM))]
    steps = avdtp(*script)
    labels = [parse(packet)["label"] for packet in sends(steps)]
    assert labels == [label % 16 for label in range(len(labels))]
    assert len(labels) == 21


@pytest.mark.parametrize("rate, info, expected", [
    (44100, ALL_SINK, started(1)),
    (48000, ALL_SINK, started(1, rate=48000, bitpool=51, maximum=51)),
    (48000, sbc_capabilities(F44100, ALL_MODES, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 53), started(1)),
    (44100, sbc_capabilities(F48000, ALL_MODES, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 53),
     started(1, rate=48000, bitpool=51, maximum=51)),
    (44100, sbc_capabilities(F44100, STEREO | MONO, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 53),
     started(1, mode=MODE_STEREO)),
    (44100, sbc_capabilities(F44100, MONO | DUAL, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 53),
     started(1, mode=MODE_MONO, bitpool=31, maximum=31)),
    (44100, sbc_capabilities(F44100, JOINT, B4 | B8 | B12, SB8, ALL_ALLOCATIONS, 2, 53), started(1, blocks=12)),
    (44100, sbc_capabilities(F44100, JOINT, B4, SB8, ALL_ALLOCATIONS, 2, 53), started(1, blocks=4)),
    (44100, sbc_capabilities(F44100, JOINT, B16, SB8 | SB4, SNR, 2, 53), started(1, allocation=1)),
    (44100, sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 2, 35), started(1, bitpool=35, maximum=35)),
    (44100, sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 60, 94),
     started(1, bitpool=60, minimum=60, maximum=60)),
    (44100, sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 53, 53),
     started(1, bitpool=53, minimum=53, maximum=53)),
    (44100, sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 0, 250), started(1)),
    (44100, sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 250, 255),
     started(1, bitpool=250, minimum=250, maximum=250)),
    (44100, sbc_capabilities(F44100, MONO, B16, SB8, LOUDNESS, 2, 250), started(1, mode=MODE_MONO, bitpool=31,
                                                                                  maximum=31)),
], ids=["everything-44100", "everything-48000", "no-48000", "no-44100", "stereo-not-joint", "mono-and-dual-only",
        "no-16-blocks", "only-4-blocks", "snr-only", "maximum-35", "minimum-above-the-default", "fixed-53",
        "minimum-0-maximum-250", "edge-250", "mono-up-to-250"])
@pytest.mark.covers("audio_source_play", "AudioSourceOps.started")
def test_the_configuration_is_chosen_as_the_header_says_from_what_the_sink_offers(avdtp, rate, info, expected):
    steps = avdtp(*to_streaming(capabilities=info, rate=rate))
    assert steps[-1].calls == [expected]
    configured = parse(sends(steps)[2])["parameters"]
    assert configured[:2] == seid(1) + seid(SEID) and configured[2:4] == transport()


@pytest.mark.covers("audio_source_play")
def test_the_platforms_bitpool_ceiling_caps_the_configuration_and_never_goes_below_the_sinks_minimum(avdtp):
    low = avdtp(*to_streaming(bitpool=30))
    assert parse(sends(low)[2])["parameters"][-2:] == bytes([2, 30]) and low[-1].calls == [started(1, bitpool=30,
                                                                                                 maximum=30)]
    high = avdtp(*to_streaming(bitpool=80, capabilities=sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 40,
                                                                          64)))
    assert high[-1].calls == [started(1, bitpool=64, minimum=40, maximum=64)]
    under = avdtp(*to_streaming(bitpool=20, capabilities=sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 40,
                                                                           64)))
    assert under[-1].calls == [started(1, bitpool=40, minimum=40, maximum=40)]


@pytest.mark.covers("audio_source_play", "AUDIO_SOURCE_NOTICE_REFUSED")
@pytest.mark.parametrize("info", [
    sbc_capabilities(F16000 | F32000, ALL_MODES, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 53),
    sbc_capabilities(F44100, DUAL, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 53),
    sbc_capabilities(F44100, JOINT, ALL_BLOCKS, SB4, ALL_ALLOCATIONS, 2, 53),
    sbc_capabilities(F44100, JOINT, 0, SB8, ALL_ALLOCATIONS, 2, 53),
    sbc_capabilities(F44100, JOINT, B16, SB8, 0, 2, 53),
    sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 60, 50),
    sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 251, 255),
    sbc_capabilities(F44100, JOINT, B16, SB8, LOUDNESS, 0, 1),
    sbc_capabilities(F44100, MONO, B16, SB8, LOUDNESS, 129, 200),
    transport() + codec(bytes(6), codec_type=AAC),
    transport() + codec(sbc_info(F44100, JOINT, B16, SB8, LOUDNESS, 2, 53), media=VIDEO),
    transport() + capability(MEDIA_CODEC, bytes([AUDIO << 4, 0]) + bytes(3)),
    transport(),
    transport() + bytes([MEDIA_CODEC, 8, 0, 0, 0x21]),
    b"",
], ids=["16000-and-32000-only", "dual-channel-only", "4-subbands-only", "no-block-length", "no-allocation",
        "minimum-above-maximum", "minimum-above-250", "maximum-below-2", "mono-minimum-above-128", "aac",
        "video", "short-information", "no-codec", "truncated", "nothing"])
def test_a_sink_whose_only_endpoint_offers_nothing_usable_is_refused_and_nothing_is_configured(avdtp, info):
    steps = avdtp(present(1, block()), play(), opened(SIGNALING), data(SIGNALING, accept(0, DISCOVER, endpoint(1))),
                  data(SIGNALING, accept(1, GET_ALL_CAPABILITIES, info)), "device=0")
    assert steps[4].calls == ["notify 1 refused"]
    assert steps[5].group("device")["state"] == "idle" and steps[5].group("device")["signaling"] == str(SIGNALING)


@pytest.mark.covers("audio_source_channel_data")
def test_unknown_service_categories_in_a_sinks_capabilities_are_passed_over(avdtp):
    info = (capability(0x0B, b"\x01\x02") + capability(DELAY_REPORTING) + capability(CONTENT_PROTECTION, b"\x02\x00")
            + ALL_SINK + capability(0x3F))
    steps = avdtp(*to_streaming(capabilities=info))
    assert steps[-1].calls == [started(1)]


@pytest.mark.covers("audio_source_channel_data")
def test_endpoints_in_use_not_sinks_or_not_audio_are_never_asked_and_the_rest_are_tried_in_order(avdtp):
    listing = (endpoint(1, in_use=True) + endpoint(2, tsep=SRC) + endpoint(3, media=VIDEO) + endpoint(4)
               + endpoint(5) + endpoint(0) + endpoint(0x3F))
    steps = avdtp(present(1, block()), play(), opened(SIGNALING), data(SIGNALING, accept(0, DISCOVER, listing)),
                  data(SIGNALING, accept(1, GET_ALL_CAPABILITIES, transport() + codec(bytes(6), codec_type=AAC))),
                  data(SIGNALING, reject(2, GET_ALL_CAPABILITIES, bytes([BAD_ACP_SEID]))))
    assert steps[3].calls == [sent(SIGNALING, command(1, GET_ALL_CAPABILITIES, seid(4)))]
    assert steps[4].calls == [sent(SIGNALING, command(2, GET_ALL_CAPABILITIES, seid(5)))]
    assert steps[5].calls == ["notify 1 refused"]


@pytest.mark.covers("audio_source_channel_data")
def test_the_second_sink_endpoint_is_configured_when_the_first_offers_no_sbc(avdtp):
    steps = avdtp(present(1, block()), play(), opened(SIGNALING),
                  data(SIGNALING, accept(0, DISCOVER, endpoint(1) + endpoint(2))),
                  data(SIGNALING, accept(1, GET_ALL_CAPABILITIES, transport() + codec(bytes(6), codec_type=MPEG12))),
                  data(SIGNALING, accept(2, GET_ALL_CAPABILITIES, ALL_SINK)))
    assert steps[5].calls == [sent(SIGNALING, command(3, SET_CONFIGURATION, seid(2) + seid(SEID) + transport()
                                                      + codec(CHOSEN)))]


@pytest.mark.parametrize("listing", [b"", endpoint(1)[:1], endpoint(1) + b"\x04"], ids=["empty", "odd", "ragged"])
@pytest.mark.covers("AUDIO_SOURCE_NOTICE_FAILED")
def test_a_discover_answer_that_is_no_list_of_endpoints_fails_the_play(avdtp, listing):
    steps = avdtp(present(1, block()), play(), opened(SIGNALING), data(SIGNALING, accept(0, DISCOVER, listing)))
    assert steps[3].calls == ["notify 1 failed"]


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_REFUSED")
def test_a_sink_without_an_endpoint_worth_trying_is_refused(avdtp):
    steps = avdtp(present(1, block()), play(), opened(SIGNALING),
                  data(SIGNALING, accept(0, DISCOVER, endpoint(1, in_use=True) + endpoint(2, tsep=SRC))))
    assert steps[3].calls == ["notify 1 refused"]


@pytest.mark.parametrize("answer", [reject(0, DISCOVER, bytes([BAD_LENGTH])), general_reject(0, DISCOVER)],
                         ids=["reject", "general-reject"])
@pytest.mark.covers("AUDIO_SOURCE_NOTICE_FAILED")
def test_a_refused_discover_fails_the_play(avdtp, answer):
    steps = avdtp(present(1, block()), play(), opened(SIGNALING), data(SIGNALING, answer), "tick=10000")
    assert steps[3].calls == ["notify 1 failed"] and steps[3].wait == FOREVER and steps[4].calls == []


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_FAILED")
def test_a_refused_open_fails_the_play_and_aborts_the_stream(avdtp):
    steps = avdtp(*to_configured(), data(SIGNALING, reject(3, OPEN, bytes([BAD_STATE]))),
                  data(SIGNALING, accept(4, ABORT)))
    assert steps[6].calls == ["notify 1 failed", "notify 1 ended", sent(SIGNALING, command(4, ABORT, seid(1)))]
    assert steps[7].calls == []


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_FAILED")
def test_a_refused_start_fails_the_play_and_keeps_the_stream_open_until_the_platform_plays_again(avdtp):
    steps = avdtp(*to_open(), data(SIGNALING, reject(4, START_STREAM, seid(1) + bytes([BAD_STATE]))), "tick=60000",
                  play(), data(SIGNALING, accept(5, START_STREAM)))
    assert steps[8].calls == ["notify 1 failed"] and steps[8].wait == FOREVER
    assert steps[9].calls == []
    assert steps[10].calls == [sent(SIGNALING, command(5, START_STREAM, seid(1)))]
    assert steps[11].calls == [started(1)]


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_FAILED")
def test_a_refused_suspend_fails_the_pause_and_the_stream_streams_on(avdtp):
    steps = avdtp(*to_streaming(), "pause=1", data(SIGNALING, reject(5, SUSPEND, seid(1) + bytes([BAD_STATE]))),
                  "tick=60000", "device=0")
    assert steps[10].calls == ["notify 1 failed"]
    assert steps[11].calls == [] and steps[12].group("device")["state"] == "streaming"


@pytest.mark.parametrize("answer", [reject(3, SET_CONFIGURATION, bytes([MEDIA_CODEC, NOT_SUPPORTED_SAMPLING_FREQUENCY])),
                                    reject(3, SET_CONFIGURATION, b""), general_reject(3, SET_CONFIGURATION)],
                         ids=["codec-refused", "reject-without-code", "general-reject"])
@pytest.mark.covers("AUDIO_SOURCE_NOTICE_REFUSED")
def test_a_set_configuration_refused_for_another_reason_than_a_collision_tries_the_next_endpoint(avdtp, answer):
    steps = avdtp(present(1, block()), play(), opened(SIGNALING),
                  data(SIGNALING, accept(0, DISCOVER, endpoint(1) + endpoint(2))),
                  data(SIGNALING, accept(1, GET_ALL_CAPABILITIES, transport() + codec(bytes(6), codec_type=AAC))),
                  data(SIGNALING, accept(2, GET_ALL_CAPABILITIES, ALL_SINK)), data(SIGNALING, answer), "tick=60000")
    assert steps[5].calls == [sent(SIGNALING, command(3, SET_CONFIGURATION, seid(2) + seid(SEID) + transport()
                                                      + codec(CHOSEN)))]
    assert steps[6].calls == ["notify 1 refused"] and steps[7].calls == []


@pytest.mark.covers("audio_source_release")
def test_a_refused_close_aborts_the_stream(avdtp):
    steps = avdtp(*to_streaming(), "release=1", data(SIGNALING, reject(5, CLOSE, bytes([BAD_STATE]))),
                  data(SIGNALING, accept(6, ABORT)))
    assert steps[10].calls == ["notify 1 ended", sent(SIGNALING, command(6, ABORT, seid(1)))]
    assert steps[11].calls == [f"close {MEDIA}", f"close {SIGNALING}"]


# The sink's AVDTP version ------------------------------------------------------------------------------------------


def sink_record(version: int | None, profile: int = 0x0104) -> bytes:
    """An Audio Sink record's attribute list (A2DP Table 5.7); None leaves the AVDTP version out."""
    from support import attributes, seq, u16, uuid16
    avdtp_entry = seq(uuid16(0x0019), u16(version)) if version is not None else seq(uuid16(0x0019))
    return attributes((0x0001, seq(uuid16(0x110B))), (0x0004, seq(seq(uuid16(0x0100), u16(PSM)), avdtp_entry)),
                      (0x0009, seq(seq(uuid16(0x110D), u16(profile)))))


def services(device: int, *records: bytes) -> str:
    from support import seq
    return f"services={device}:{seq(*records).hex()}"


@pytest.mark.covers("AudioSourceOps.query", "audio_source_services", "AudioSourceOps.store")
def test_a_sink_without_a_kept_block_is_asked_for_its_record_and_its_version_is_kept_with_the_bond(avdtp):
    steps = avdtp(present(1), play(), services(1, sink_record(0x0103)), opened(SIGNALING),
                  data(SIGNALING, accept(0, DISCOVER, endpoint(1))), "device=0")
    assert steps[0].calls == ["query 1"]
    assert steps[1].calls == []
    assert steps[2].calls == [f"store 1 {block(0x0103).hex()}", open_call(1, SIGNALING)]
    assert steps[4].calls == [sent(SIGNALING, command(1, GET_ALL_CAPABILITIES, seid(1)))]
    assert steps[5].group("device")["version"] == str(0x0103)


@pytest.mark.parametrize("version, asked", [(0x0100, GET_CAPABILITIES), (0x0102, GET_CAPABILITIES),
                                            (0x0103, GET_ALL_CAPABILITIES), (0x0104, GET_ALL_CAPABILITIES)])
@pytest.mark.covers("audio_source_present")
def test_get_all_capabilities_is_asked_of_avdtp_1_3_and_later_and_get_capabilities_of_older_sinks(avdtp, version,
                                                                                                    asked):
    steps = avdtp(*to_configured(version=version))
    assert steps[3].calls == [sent(SIGNALING, command(1, asked, seid(1)))]


@pytest.mark.parametrize("answer", ["no_services=1", None, "record-without-version", "uuid128"],
                         ids=["query-failed", "no-record", "no-version", "uuid128"])
@pytest.mark.covers("audio_source_services")
def test_a_sink_whose_version_cannot_be_read_is_asked_with_get_capabilities_and_nothing_is_kept(avdtp, answer):
    from support import element, seq, u16, attributes, SDP_UUID
    if answer is None:
        step = services(1)
    elif answer == "record-without-version":
        step = services(1, sink_record(None))
    elif answer == "uuid128":
        wrong = element(SDP_UUID, bytes.fromhex("00000019") + bytes(12))
        step = services(1, attributes((0x0004, seq(seq(wrong, u16(0x0103))))))
    else:
        step = answer
    steps = avdtp(present(1), play(), step, opened(SIGNALING), data(SIGNALING, accept(0, DISCOVER, endpoint(1))))
    assert steps[2].calls == [open_call(1, SIGNALING)]
    assert steps[4].calls == [sent(SIGNALING, command(1, GET_CAPABILITIES, seid(1)))]


@pytest.mark.parametrize("form", ["uuid32", "uuid128"])
@pytest.mark.covers("audio_source_services")
def test_the_avdtp_uuid_is_taken_in_every_size(avdtp, form):
    from support import attributes, seq, u16, uuid32, uuid128
    entry = (uuid32 if form == "uuid32" else uuid128)(0x0019)
    record = attributes((0x0004, seq(seq(uuid32(0x0100), u16(PSM)), seq(entry, u16(0x0103)))))
    steps = avdtp(present(1), services(1, sink_record(None), record))
    assert steps[1].calls == [f"store 1 {block(0x0103).hex()}"]


@pytest.mark.covers("AudioSourceOps.query")
def test_a_sink_whose_record_cannot_be_asked_for_is_asked_with_get_capabilities(avdtp):
    steps = avdtp("no_query=1", present(1), play(), opened(SIGNALING),
                  data(SIGNALING, accept(0, DISCOVER, endpoint(1))))
    assert steps[1].calls == ["query 1"] and steps[2].calls == [open_call(1, SIGNALING)]
    assert steps[4].calls == [sent(SIGNALING, command(1, GET_CAPABILITIES, seid(1)))]


@pytest.mark.parametrize("kept", [b"\x02\x01\x03", b"\x01\x01", b"\x01\x00\x00", b"\x01\x01\x03\x00"],
                         ids=["other-format", "short", "version-0", "long"])
@pytest.mark.covers("audio_source_present")
def test_a_block_that_is_not_the_sources_has_the_record_asked_for(avdtp, kept):
    steps = avdtp(present(1, kept))
    assert steps[0].calls == ["query 1"]


@pytest.mark.covers("audio_source_channel_data")
def test_a_general_reject_of_get_all_capabilities_is_answered_with_get_capabilities(avdtp):
    steps = avdtp(present(1, block()), play(), opened(SIGNALING), data(SIGNALING, accept(0, DISCOVER, endpoint(1))),
                  data(SIGNALING, general_reject(1, GET_ALL_CAPABILITIES)),
                  data(SIGNALING, accept(2, GET_CAPABILITIES, ALL_SINK)))
    assert steps[4].calls == [sent(SIGNALING, command(2, GET_CAPABILITIES, seid(1)))]
    assert parse(steps[5].sent()[0])["signal"] == SET_CONFIGURATION


@pytest.mark.covers("audio_source_services")
def test_an_answer_to_a_query_the_source_did_not_make_is_ignored(avdtp):
    steps = avdtp(present(1, block()), services(1, sink_record(0x0100)), "device=0")
    assert steps[1].calls == [] and steps[2].group("device")["version"] == str(0x0103)


# The sink sets up a stream -----------------------------------------------------------------------------------------


@pytest.mark.covers("audio_source_channel_incoming", "AudioSourceOps.started")
def test_a_sink_that_connects_and_sets_up_a_stream_is_answered_at_every_step(avdtp):
    steps = avdtp(*by_sink(), data(SINK_CHANNEL, command(5, START_STREAM, seid(SEID))), "device=0")
    assert steps[1].calls == []
    assert steps[2].calls == [sent(SINK_CHANNEL, accept(0, DISCOVER, endpoint(SEID, tsep=SRC)))]
    assert steps[3].calls == [sent(SINK_CHANNEL, accept(1, GET_ALL_CAPABILITIES, SOURCE_CAPABILITIES))]
    assert steps[4].calls == [sent(SINK_CHANNEL, accept(2, SET_CONFIGURATION))]
    assert steps[5].calls == [sent(SINK_CHANNEL, accept(3, OPEN))] and steps[5].wait == SINK_MS
    assert steps[6].calls == [] and steps[6].wait == FOREVER
    assert steps[7].calls == [sent(SINK_CHANNEL, accept(5, START_STREAM)), started(1, channel=SINK_MEDIA)]
    assert steps[8].group("device") == {
        "found": "yes", "id": "1", "state": "streaming", "signaling": str(SINK_CHANNEL), "media": str(SINK_MEDIA),
        "version": str(0x0103), "remote": "2", "waiting": "0", "initiator": "no"}


@pytest.mark.covers("audio_source_channel_data")
def test_get_capabilities_answers_the_same_basic_capabilities_as_get_all_capabilities(avdtp):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  data(SINK_CHANNEL, command(9, GET_CAPABILITIES, seid(SEID))))
    assert steps[2].calls == [sent(SINK_CHANNEL, accept(9, GET_CAPABILITIES, SOURCE_CAPABILITIES))]


@pytest.mark.covers("audio_source_channel_data")
def test_get_configuration_answers_the_configuration_the_sink_set_and_fails_while_idle(avdtp):
    info = sbc_info(F48000, MONO, B8, SB8, SNR, 10, 40)
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  data(SINK_CHANNEL, command(0, GET_CONFIGURATION, seid(SEID))),
                  data(SINK_CHANNEL, command(1, SET_CONFIGURATION, seid(SEID) + seid(3) + transport() + codec(info))),
                  data(SINK_CHANNEL, command(2, GET_CONFIGURATION, seid(SEID))))
    assert steps[2].calls == [sent(SINK_CHANNEL, reject(0, GET_CONFIGURATION, bytes([BAD_STATE])))]
    assert steps[4].calls == [sent(SINK_CHANNEL, accept(2, GET_CONFIGURATION, transport() + codec(info)))]


@pytest.mark.covers("audio_source_channel_data")
def test_get_configuration_of_a_stream_the_source_configured_answers_the_sources_choice(avdtp):
    steps = avdtp(*to_configured(), data(SIGNALING, command(9, GET_CONFIGURATION, seid(SEID))))
    assert steps[6].calls == [sent(SIGNALING, accept(9, GET_CONFIGURATION, transport() + codec(CHOSEN)))]


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_SUSPENDED")
def test_the_sinks_suspend_is_told_and_the_platform_plays_again_to_restart(avdtp):
    steps = avdtp(*to_streaming(), data(SIGNALING, command(0, SUSPEND, seid(SEID))), "tick=60000", play())
    assert steps[9].calls == [sent(SIGNALING, accept(0, SUSPEND)), "notify 1 suspended"]
    assert steps[10].calls == []
    assert steps[11].calls == [sent(SIGNALING, command(5, START_STREAM, seid(1)))]


@pytest.mark.covers("AudioSourceOps.started")
def test_a_stream_the_sink_starts_while_the_platform_pauses_is_started_and_paused_when_asked_again(avdtp):
    steps = avdtp(*to_streaming(), "pause=1", data(SIGNALING, accept(5, SUSPEND)),
                  data(SIGNALING, command(0, START_STREAM, seid(SEID))), "pause=1")
    assert steps[11].calls == [sent(SIGNALING, accept(0, START_STREAM)), started(1)]
    assert steps[12].calls == [sent(SIGNALING, command(6, SUSPEND, seid(1)))]


@pytest.mark.covers("AudioSourceOps.started")
def test_a_reconfigured_stream_starts_with_its_new_configuration(avdtp):
    info = sbc_info(F48000, MONO, B8, SB8, SNR, 10, 40)
    steps = avdtp(*by_sink(), data(SINK_CHANNEL, command(5, RECONFIGURE, seid(SEID) + codec(info))),
                  data(SINK_CHANNEL, command(6, START_STREAM, seid(SEID))),
                  data(SINK_CHANNEL, command(7, GET_CONFIGURATION, seid(SEID))))
    assert steps[7].calls == [sent(SINK_CHANNEL, accept(5, RECONFIGURE))]
    assert steps[8].calls[1] == started(1, channel=SINK_MEDIA, rate=RATE_48000, blocks=8, mode=MODE_MONO,
                                        allocation=1, bitpool=29, minimum=10, maximum=40)
    assert steps[9].calls == [sent(SINK_CHANNEL, accept(7, GET_CONFIGURATION, transport() + codec(info)))]


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_ENDED")
def test_the_sinks_close_ends_the_stream_and_the_sink_closes_the_media_channel(avdtp):
    steps = avdtp(*by_sink(), data(SINK_CHANNEL, command(5, CLOSE, seid(SEID))), f"closed={SINK_MEDIA}", "device=0")
    assert steps[7].calls == [sent(SINK_CHANNEL, accept(5, CLOSE)), "notify 1 ended"] and steps[7].wait == SINK_MS
    assert steps[8].calls == [] and steps[8].wait == FOREVER
    assert steps[9].group("device")["state"] == "idle"


@pytest.mark.covers("audio_source_time")
def test_a_media_channel_the_sink_does_not_close_after_its_close_is_aborted_after_three_seconds(avdtp):
    steps = avdtp(*by_sink(), data(SINK_CHANNEL, command(5, CLOSE, seid(SEID))), f"tick={SINK_MS - 1}", "tick=1",
                  data(SINK_CHANNEL, accept(0, ABORT)))
    assert steps[8].calls == [] and steps[8].wait == 1
    assert steps[9].calls == [sent(SINK_CHANNEL, command(0, ABORT, seid(2)))]
    assert steps[10].calls == [f"close {SINK_MEDIA}"]


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_ENDED")
def test_the_sinks_abort_closes_the_media_channel_and_ends_the_stream(avdtp):
    steps = avdtp(*to_streaming(), data(SIGNALING, command(0, ABORT, seid(SEID))), "device=0", play())
    assert steps[9].calls == [sent(SIGNALING, accept(0, ABORT)), "notify 1 ended", f"close {MEDIA}"]
    assert steps[10].group("device")["state"] == "idle"
    assert steps[11].calls == [sent(SIGNALING, command(5, DISCOVER))]


@pytest.mark.covers("audio_source_channel_data")
def test_an_abort_in_idle_is_answered_and_one_for_another_endpoint_or_of_another_length_is_not(avdtp):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), data(SINK_CHANNEL, command(0, ABORT, seid(SEID))),
                  data(SINK_CHANNEL, command(1, ABORT, seid(2))), data(SINK_CHANNEL, command(2, ABORT)),
                  data(SINK_CHANNEL, command(3, ABORT, seid(SEID) + b"\x00")))
    assert steps[2].calls == [sent(SINK_CHANNEL, accept(0, ABORT))]
    assert calls(steps[3:]) == []


@pytest.mark.parametrize("identifier, parameters", [(SECURITY_CONTROL, seid(SEID) + b"\x01\x02"),
                                                    (SECURITY_CONTROL, seid(SEID)),
                                                    (DELAY_REPORT, seid(SEID) + b"\x01\x2c")],
                         ids=["security-control", "security-control-without-data", "delay-report"])
@pytest.mark.covers("audio_source_channel_data")
def test_security_control_and_delay_report_are_refused_as_not_supported(avdtp, identifier, parameters):
    steps = avdtp(*by_sink(), data(SINK_CHANNEL, command(5, identifier, parameters)))
    assert steps[7].calls == [sent(SINK_CHANNEL, reject(5, identifier, bytes([NOT_SUPPORTED_COMMAND])))]


@pytest.mark.parametrize("identifier", [0x0E, 0x20, 0x3F])
@pytest.mark.covers("audio_source_channel_data")
def test_a_command_with_a_signal_identifier_avdtp_does_not_define_gets_a_general_reject(avdtp, identifier):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), data(SINK_CHANNEL, command(4, identifier, b"\x04")))
    assert steps[2].calls == [sent(SINK_CHANNEL, general_reject(4, identifier))]


@pytest.mark.covers("audio_source_channel_data")
def test_a_message_with_the_reserved_signal_identifier_or_without_one_gets_no_answer(avdtp):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), data(SINK_CHANNEL, command(4, 0)),
                  data(SINK_CHANNEL, b"\x40"), data(SINK_CHANNEL, b""), data(SINK_CHANNEL, accept(4, DISCOVER)))
    assert calls(steps[2:]) == []


@pytest.mark.covers("audio_source_channel_data")
def test_the_rfa_bits_of_the_signal_octet_and_of_a_seid_are_ignored(avdtp):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  data(SINK_CHANNEL, bytes([0x50, 0xC0 | GET_CAPABILITIES, SEID << 2 | 3])))
    assert steps[2].calls == [sent(SINK_CHANNEL, accept(5, GET_CAPABILITIES, SOURCE_CAPABILITIES))]


# Each command's rejects ---------------------------------------------------------------------------------------------


@pytest.mark.parametrize("identifier", [GET_CAPABILITIES, GET_ALL_CAPABILITIES, GET_CONFIGURATION, OPEN, CLOSE])
@pytest.mark.covers("audio_source_channel_data")
def test_a_command_for_one_endpoint_of_the_wrong_length_or_for_another_endpoint_is_refused(avdtp, identifier):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), data(SINK_CHANNEL, command(1, identifier)),
                  data(SINK_CHANNEL, command(2, identifier, seid(SEID) + b"\x00")),
                  data(SINK_CHANNEL, command(3, identifier, seid(2))))
    assert answers(steps) == [reject(1, identifier, bytes([BAD_LENGTH])), reject(2, identifier, bytes([BAD_LENGTH])),
                              reject(3, identifier, bytes([BAD_ACP_SEID]))]


@pytest.mark.parametrize("identifier", [START_STREAM, SUSPEND])
@pytest.mark.covers("audio_source_channel_data")
def test_start_and_suspend_name_the_first_endpoint_that_fails(avdtp, identifier):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), data(SINK_CHANNEL, command(1, identifier)),
                  data(SINK_CHANNEL, command(2, identifier, seid(SEID) + seid(5) + seid(6))),
                  data(SINK_CHANNEL, command(3, identifier, seid(SEID))))
    assert answers(steps) == [reject(1, identifier, bytes([0, BAD_LENGTH])),
                              reject(2, identifier, seid(5) + bytes([BAD_ACP_SEID])),
                              reject(3, identifier, seid(SEID) + bytes([BAD_STATE]))]


@pytest.mark.covers("audio_source_channel_data")
def test_discover_with_parameters_is_refused_as_too_long(avdtp):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), data(SINK_CHANNEL, command(1, DISCOVER, b"\x00")))
    assert steps[2].calls == [sent(SINK_CHANNEL, reject(1, DISCOVER, bytes([BAD_LENGTH])))]


@pytest.mark.parametrize("script, identifier, expected", [
    ([], OPEN, bytes([BAD_STATE])),
    (["configured"], START_STREAM, seid(SEID) + bytes([BAD_STATE])),
    (["configured"], CLOSE, bytes([BAD_STATE])),
    (["configured"], RECONFIGURE, bytes([0, BAD_STATE])),
    (["opened"], OPEN, bytes([BAD_STATE])),
    (["opened"], SUSPEND, seid(SEID) + bytes([BAD_STATE])),
    (["media"], SUSPEND, seid(SEID) + bytes([BAD_STATE])),
    (["opened"], START_STREAM, seid(SEID) + bytes([BAD_STATE])),
    (["media", "started"], START_STREAM, seid(SEID) + bytes([BAD_STATE])),
    (["media", "started"], RECONFIGURE, bytes([0, BAD_STATE])),
    ([], RECONFIGURE, bytes([0, SEP_NOT_IN_USE])),
    ([], CLOSE, bytes([BAD_STATE])),
], ids=["open-idle", "start-configured", "close-configured", "reconfigure-configured", "open-open",
        "suspend-open", "suspend-open-with-media", "start-without-media", "start-streaming",
        "reconfigure-streaming", "reconfigure-idle", "close-idle"])
@pytest.mark.covers("audio_source_channel_data")
def test_a_command_in_the_wrong_state_is_refused_with_its_error(avdtp, script, identifier, expected):
    steps_of = {
        "configured": data(SINK_CHANNEL, command(0, SET_CONFIGURATION, seid(SEID) + seid(2) + transport()
                                                 + codec(CHOSEN))),
        "opened": data(SINK_CHANNEL, command(1, OPEN, seid(SEID))),
        "media": incoming(1, SINK_MEDIA),
        "started": data(SINK_CHANNEL, command(2, START_STREAM, seid(SEID))),
    }
    prefix = [present(1, block()), incoming(1, SINK_CHANNEL)] + [steps_of["configured"]] * bool(script)
    prefix += [steps_of["opened"]] * ("opened" in script or "media" in script)
    prefix += [steps_of[name] for name in script if name in ("media", "started")]
    parameters = seid(SEID) + (codec(CHOSEN) if identifier == RECONFIGURE else b"")
    steps = avdtp(*prefix, data(SINK_CHANNEL, command(9, identifier, parameters)))
    assert steps[-1].calls[:1] == [sent(SINK_CHANNEL, reject(9, identifier, expected))]


GOOD = sbc_info(F44100, JOINT, B16, SB8, LOUDNESS, 2, 53)


def good_codec(**changes) -> bytes:
    """The media codec capability of a valid configuration, with fields replaced as named."""
    fields = dict(frequencies=F44100, modes=JOINT, blocks=B16, subbands=SB8, allocations=LOUDNESS, minimum=2,
                  maximum=53) | changes
    return codec(sbc_info(**fields))


@pytest.mark.parametrize("parameters, category, error", [
    (b"", 0, BAD_LENGTH),
    (seid(SEID), 0, BAD_LENGTH),
    (seid(3) + seid(2) + transport() + codec(GOOD), 0, BAD_ACP_SEID),
    (seid(SEID) + seid(0) + transport() + codec(GOOD), 0, BAD_PAYLOAD_FORMAT),
    (seid(SEID) + seid(0x3F) + transport() + codec(GOOD), 0, BAD_PAYLOAD_FORMAT),
    (seid(SEID) + seid(2) + transport() + codec(GOOD) + capability(0x09), 0x09, BAD_SERV_CATEGORY),
    (seid(SEID) + seid(2) + capability(0) + transport() + codec(GOOD), 0, BAD_SERV_CATEGORY),
    (seid(SEID) + seid(2) + capability(MEDIA_TRANSPORT, b"\x00") + codec(GOOD), MEDIA_TRANSPORT,
     BAD_MEDIA_TRANSPORT_FORMAT),
    (seid(SEID) + seid(2) + transport() + capability(REPORTING) + codec(GOOD), REPORTING, UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport() + capability(RECOVERY, b"\x01\x02\x02") + codec(GOOD), RECOVERY,
     UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport() + capability(HEADER_COMPRESSION, b"\xC0") + codec(GOOD),
     HEADER_COMPRESSION, UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport() + capability(MULTIPLEXING, b"\x00\x08\x08") + codec(GOOD), MULTIPLEXING,
     UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport() + codec(GOOD) + capability(DELAY_REPORTING), DELAY_REPORTING,
     UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport() + capability(CONTENT_PROTECTION, b"\x02\x00") + codec(GOOD),
     CONTENT_PROTECTION, INVALID_CP_TYPE),
    (seid(SEID) + seid(2) + transport() + capability(CONTENT_PROTECTION, b"\x02") + codec(GOOD),
     CONTENT_PROTECTION, BAD_CP_FORMAT),
    (seid(SEID) + seid(2) + codec(GOOD), MEDIA_TRANSPORT, UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport(), MEDIA_CODEC, UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport() + transport() + codec(GOOD), MEDIA_TRANSPORT, BAD_PAYLOAD_FORMAT),
    (seid(SEID) + seid(2) + transport() + codec(GOOD) + codec(GOOD), MEDIA_CODEC, BAD_PAYLOAD_FORMAT),
    (seid(SEID) + seid(2) + transport() + codec(GOOD)[:-1], MEDIA_CODEC, BAD_LENGTH),
    (seid(SEID) + seid(2) + transport() + bytes([MEDIA_CODEC]), MEDIA_CODEC, BAD_LENGTH),
    (seid(SEID) + seid(2) + transport() + codec(GOOD, media=VIDEO), MEDIA_CODEC, UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + seid(2) + transport() + codec(bytes(6), codec_type=AAC), MEDIA_CODEC, NOT_SUPPORTED_CODEC_TYPE),
    (seid(SEID) + seid(2) + transport() + codec(bytes(4), codec_type=VENDOR), MEDIA_CODEC, NOT_SUPPORTED_CODEC_TYPE),
    (seid(SEID) + seid(2) + transport() + codec(bytes(4), codec_type=0x10), MEDIA_CODEC, INVALID_CODEC_TYPE),
    (seid(SEID) + seid(2) + transport() + capability(MEDIA_CODEC, b"\x00"), MEDIA_CODEC, BAD_LENGTH),
    (seid(SEID) + seid(2) + transport() + codec(GOOD[:3]), MEDIA_CODEC, BAD_LENGTH),
    (seid(SEID) + seid(2) + transport() + codec(GOOD + b"\x00"), MEDIA_CODEC, BAD_LENGTH),
    (seid(SEID) + seid(2) + transport() + good_codec(frequencies=0), MEDIA_CODEC, INVALID_SAMPLING_FREQUENCY),
    (seid(SEID) + seid(2) + transport() + good_codec(frequencies=F44100 | F48000), MEDIA_CODEC,
     INVALID_SAMPLING_FREQUENCY),
    (seid(SEID) + seid(2) + transport() + good_codec(frequencies=F32000), MEDIA_CODEC,
     NOT_SUPPORTED_SAMPLING_FREQUENCY),
    (seid(SEID) + seid(2) + transport() + good_codec(modes=0), MEDIA_CODEC, INVALID_CHANNEL_MODE),
    (seid(SEID) + seid(2) + transport() + good_codec(modes=JOINT | STEREO), MEDIA_CODEC, INVALID_CHANNEL_MODE),
    (seid(SEID) + seid(2) + transport() + good_codec(modes=DUAL), MEDIA_CODEC, NOT_SUPPORTED_CHANNEL_MODE),
    (seid(SEID) + seid(2) + transport() + good_codec(blocks=0), MEDIA_CODEC, INVALID_BLOCK_LENGTH),
    (seid(SEID) + seid(2) + transport() + good_codec(blocks=B4 | B8), MEDIA_CODEC, INVALID_BLOCK_LENGTH),
    (seid(SEID) + seid(2) + transport() + good_codec(subbands=0), MEDIA_CODEC, INVALID_SUBBANDS),
    (seid(SEID) + seid(2) + transport() + good_codec(subbands=SB4 | SB8), MEDIA_CODEC, INVALID_SUBBANDS),
    (seid(SEID) + seid(2) + transport() + good_codec(subbands=SB4), MEDIA_CODEC, NOT_SUPPORTED_SUBBANDS),
    (seid(SEID) + seid(2) + transport() + good_codec(allocations=0), MEDIA_CODEC, INVALID_ALLOCATION_METHOD),
    (seid(SEID) + seid(2) + transport() + good_codec(allocations=SNR | LOUDNESS), MEDIA_CODEC,
     INVALID_ALLOCATION_METHOD),
    (seid(SEID) + seid(2) + transport() + good_codec(minimum=1), MEDIA_CODEC, INVALID_MINIMUM_BITPOOL),
    (seid(SEID) + seid(2) + transport() + good_codec(minimum=251, maximum=251), MEDIA_CODEC,
     INVALID_MINIMUM_BITPOOL),
    (seid(SEID) + seid(2) + transport() + good_codec(minimum=40, maximum=39), MEDIA_CODEC, INVALID_MAXIMUM_BITPOOL),
    (seid(SEID) + seid(2) + transport() + good_codec(maximum=251), MEDIA_CODEC, INVALID_MAXIMUM_BITPOOL),
    (seid(SEID) + seid(2) + transport() + good_codec(modes=MONO, minimum=129, maximum=200), MEDIA_CODEC,
     NOT_SUPPORTED_MINIMUM_BITPOOL),
], ids=["empty", "no-initiator-seid", "other-endpoint", "initiator-seid-0", "initiator-seid-3f",
        "category-9", "category-0", "transport-with-value", "reporting", "recovery", "header-compression",
        "multiplexing", "delay-reporting", "content-protection", "content-protection-short", "no-transport",
        "no-codec", "transport-twice", "codec-twice", "codec-runs-past-the-end", "category-without-length",
        "video", "aac", "vendor", "unassigned-codec", "codec-without-type", "information-short",
        "information-long", "no-frequency", "two-frequencies", "32000", "no-mode", "two-modes", "dual-channel",
        "no-block-length", "two-block-lengths", "no-subbands", "both-subbands", "4-subbands", "no-allocation",
        "both-allocations", "minimum-1", "minimum-251", "maximum-below-minimum", "maximum-251",
        "mono-minimum-above-128"])
@pytest.mark.covers("audio_source_channel_data")
def test_a_set_configuration_the_source_cannot_take_is_refused_naming_the_category_and_the_error(avdtp, parameters,
                                                                                                category, error):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  data(SINK_CHANNEL, command(6, SET_CONFIGURATION, parameters)), "device=0")
    assert steps[2].calls == [sent(SINK_CHANNEL, reject(6, SET_CONFIGURATION, bytes([category, error])))]
    assert steps[3].group("device")["state"] == "idle"


@pytest.mark.parametrize("info", [sbc_info(F48000, MONO, B4, SB8, SNR, 2, 2),
                                  sbc_info(F44100, STEREO, B12, SB8, LOUDNESS, 250, 250),
                                  sbc_info(F44100, MONO, B8, SB8, LOUDNESS, 128, 250)],
                         ids=["lowest", "highest", "mono-at-its-limit"])
@pytest.mark.covers("audio_source_channel_data")
def test_a_set_configuration_at_the_edges_of_the_sources_capabilities_is_taken(avdtp, info):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  data(SINK_CHANNEL, command(6, SET_CONFIGURATION, seid(SEID) + seid(2) + transport() + codec(info))))
    assert steps[2].calls == [sent(SINK_CHANNEL, accept(6, SET_CONFIGURATION))]


@pytest.mark.parametrize("parameters, category, error", [
    (b"", 0, BAD_LENGTH),
    (seid(2) + codec(GOOD), 0, BAD_ACP_SEID),
    (seid(SEID) + transport() + codec(GOOD), MEDIA_TRANSPORT, INVALID_CAPABILITIES),
    (seid(SEID) + codec(GOOD) + capability(DELAY_REPORTING), DELAY_REPORTING, INVALID_CAPABILITIES),
    (seid(SEID) + capability(RECOVERY, b"\x01\x02\x02"), RECOVERY, INVALID_CAPABILITIES),
    (seid(SEID) + capability(CONTENT_PROTECTION, b"\x02\x00") + codec(GOOD), CONTENT_PROTECTION, INVALID_CP_TYPE),
    (seid(SEID) + capability(0x0A) + codec(GOOD), 0x0A, BAD_SERV_CATEGORY),
    (seid(SEID), MEDIA_CODEC, UNSUPPORTED_CONFIGURATION),
    (seid(SEID) + good_codec(frequencies=F16000), MEDIA_CODEC, NOT_SUPPORTED_SAMPLING_FREQUENCY),
    (seid(SEID) + good_codec(minimum=0), MEDIA_CODEC, INVALID_MINIMUM_BITPOOL),
], ids=["empty", "other-endpoint", "media-transport", "delay-reporting", "recovery", "content-protection",
        "category-10", "no-codec", "16000", "minimum-0"])
@pytest.mark.covers("audio_source_channel_data")
def test_a_reconfigure_the_source_cannot_take_is_refused_and_the_configuration_stays(avdtp, parameters, category,
                                                                                    error):
    steps = avdtp(*by_sink(), data(SINK_CHANNEL, command(5, RECONFIGURE, parameters)),
                  data(SINK_CHANNEL, command(6, GET_CONFIGURATION, seid(SEID))))
    assert steps[7].calls == [sent(SINK_CHANNEL, reject(5, RECONFIGURE, bytes([category, error])))]
    assert steps[8].calls == [sent(SINK_CHANNEL, accept(6, GET_CONFIGURATION, transport() + codec(CHOSEN)))]


# One stream at a time ----------------------------------------------------------------------------------------------


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_BUSY", "audio_source_play")
def test_a_second_sink_sees_the_endpoint_in_use_and_cannot_configure_it_and_play_to_it_is_busy(avdtp):
    steps = avdtp(*to_streaming(), present(2, block()), incoming(2, 20), data(20, command(0, DISCOVER)),
                  data(20, command(1, SET_CONFIGURATION, seid(SEID) + seid(1) + transport() + codec(GOOD))),
                  play(2), "device=1")
    assert steps[11].calls == [sent(20, accept(0, DISCOVER, endpoint(SEID, in_use=True, tsep=SRC)))]
    assert steps[12].calls == [sent(20, reject(1, SET_CONFIGURATION, bytes([0, SEP_IN_USE])))]
    assert steps[13].calls == ["notify 2 busy"]
    assert steps[14].group("device")["state"] == "idle"


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_BUSY")
def test_play_to_a_second_sink_while_the_first_is_being_set_up_is_busy(avdtp):
    steps = avdtp(present(1, block()), present(2, block()), play(1), play(2))
    assert steps[3].calls == ["notify 2 busy"]


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_BUSY")
def test_a_sink_that_takes_the_endpoint_while_the_source_discovers_another_makes_that_play_busy(avdtp):
    steps = avdtp(present(1, block()), play(1), opened(SIGNALING), present(2, block()), incoming(2, 20),
                  data(20, command(0, SET_CONFIGURATION, seid(SEID) + seid(1) + transport() + codec(GOOD))),
                  data(SIGNALING, accept(0, DISCOVER, endpoint(1))),
                  data(SIGNALING, accept(1, GET_ALL_CAPABILITIES, ALL_SINK)))
    assert steps[5].calls == [sent(20, accept(0, SET_CONFIGURATION))]
    assert steps[7].calls == ["notify 1 busy"]


@pytest.mark.covers("audio_source_play")
def test_after_the_first_sink_is_released_the_second_can_be_played_to(avdtp):
    steps = avdtp(*to_streaming(), present(2, block()), "release=1", data(SIGNALING, accept(5, CLOSE)), play(2))
    assert steps[12].calls == [open_call(2, MEDIA + 1)]


@pytest.mark.covers("audio_source_present", "AUDIO_SOURCE_NOTICE_REFUSED")
def test_a_fifth_sink_is_refused_and_a_sink_told_twice_is_kept_once(avdtp):
    steps = avdtp(*(present(device, block()) for device in (1, 2, 3, 4)), present(1, block()), present(5, block()))
    assert steps[4].calls == [] and steps[4].devices == 4
    assert steps[5].calls == ["notify 5 refused"] and steps[5].devices == 4


@pytest.mark.covers("audio_source_play", "AudioSourceOps.notify", "AUDIO_SOURCE_NOTICE_FAILED")
def test_play_to_a_sink_the_source_was_not_told_of_fails(avdtp):
    steps = avdtp(play(9))
    assert steps[0].calls == ["notify 9 failed"] and steps[0].devices == 0


# Collisions --------------------------------------------------------------------------------------------------------


@pytest.mark.covers("audio_source_time", "audio_source_wait")
def test_a_set_configuration_of_the_sink_that_crosses_the_sources_own_is_refused_and_the_source_tries_again(avdtp):
    script = to_configured()[:-1]
    steps = avdtp(*script, "tick=1234",
                  data(SIGNALING, command(0, SET_CONFIGURATION, seid(SEID) + seid(1) + transport() + codec(GOOD))),
                  data(SIGNALING, reject(2, SET_CONFIGURATION, bytes([0, SEP_IN_USE]))), "tick=1")
    delay = 500 + 1234 % 1000
    assert steps[6].calls == [sent(SIGNALING, reject(0, SET_CONFIGURATION, bytes([0, BAD_STATE])))]
    assert steps[7].calls == [] and steps[7].wait == delay
    steps = avdtp(*script, "tick=1234",
                  data(SIGNALING, command(0, SET_CONFIGURATION, seid(SEID) + seid(1) + transport() + codec(GOOD))),
                  data(SIGNALING, reject(2, SET_CONFIGURATION, bytes([0, SEP_IN_USE]))), f"tick={delay - 1}",
                  "tick=1", data(SIGNALING, accept(3, SET_CONFIGURATION)))
    assert steps[8].calls == []
    assert steps[9].calls == [sent(SIGNALING, command(3, SET_CONFIGURATION, seid(1) + seid(SEID) + transport()
                                                      + codec(CHOSEN)))]
    assert steps[10].calls == [sent(SIGNALING, command(4, OPEN, seid(1)))]


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_FAILED")
def test_set_configuration_is_tried_again_three_times_after_collisions_and_then_the_play_fails(avdtp):
    script = to_configured()[:-1]
    for label in (2, 3, 4):
        script += [data(SIGNALING, reject(label, SET_CONFIGURATION, bytes([0, BAD_STATE]))), "tick=1500"]
    steps = avdtp(*script, data(SIGNALING, reject(5, SET_CONFIGURATION, bytes([0, BAD_STATE]))))
    assert [parse(packet)["signal"] for packet in sends(steps)][-3:] == [SET_CONFIGURATION] * 3
    assert steps[-1].calls == ["notify 1 failed"] and steps[-1].wait == FOREVER


@pytest.mark.covers("audio_source_channel_data")
def test_a_configuration_the_sink_makes_during_the_collision_delay_is_taken_and_the_retry_dropped(avdtp):
    script = to_configured()[:-1]
    steps = avdtp(*script, data(SIGNALING, reject(2, SET_CONFIGURATION, bytes([0, SEP_IN_USE]))),
                  data(SIGNALING, command(0, SET_CONFIGURATION, seid(SEID) + seid(1) + transport() + codec(GOOD))),
                  "tick=1600", data(SIGNALING, command(1, OPEN, seid(SEID))), incoming(1, 30), "tick=999",
                  "tick=1", data(SIGNALING, accept(3, START_STREAM)))
    assert steps[5].wait == 500
    assert steps[6].calls == [sent(SIGNALING, accept(0, SET_CONFIGURATION))] and steps[6].wait == SINK_MS
    assert steps[7].calls == []
    assert steps[8].calls == [sent(SIGNALING, accept(1, OPEN))]
    assert steps[9].calls == [] and steps[9].wait == GRACE_MS
    assert steps[11].calls == [sent(SIGNALING, command(3, START_STREAM, seid(1)))]
    assert steps[12].calls == [started(1, channel=30)]


@pytest.mark.covers("AudioSourceOps.started")
def test_a_start_of_the_sink_that_crosses_the_sources_own_is_taken_and_the_reject_of_the_sources_ignored(avdtp):
    steps = avdtp(*to_open(), data(SIGNALING, command(0, START_STREAM, seid(SEID))),
                  data(SIGNALING, reject(4, START_STREAM, seid(1) + bytes([BAD_STATE]))))
    assert steps[8].calls == [sent(SIGNALING, accept(0, START_STREAM)), started(1)]
    assert steps[9].calls == []


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_SUSPENDED")
def test_a_suspend_of_the_sink_that_crosses_the_sources_own_is_taken_once(avdtp):
    steps = avdtp(*to_streaming(), "pause=1", data(SIGNALING, command(0, SUSPEND, seid(SEID))),
                  data(SIGNALING, accept(5, SUSPEND)))
    assert steps[10].calls == [sent(SIGNALING, accept(0, SUSPEND)), "notify 1 suspended"]
    assert steps[11].calls == []


@pytest.mark.covers("AUDIO_SOURCE_NOTICE_ENDED")
def test_a_close_of_the_sink_that_crosses_the_sources_own_ends_the_stream_once(avdtp):
    steps = avdtp(*to_streaming(), "release=1", data(SIGNALING, command(0, CLOSE, seid(SEID))),
                  data(SIGNALING, reject(5, CLOSE, bytes([BAD_STATE]))))
    assert steps[10].calls == [sent(SIGNALING, accept(0, CLOSE)), "notify 1 ended"]
    assert steps[11].calls == [f"close {MEDIA}", f"close {SIGNALING}"]


@pytest.mark.covers("audio_source_channel_data")
def test_an_open_of_the_sink_that_crosses_the_sources_own_is_refused(avdtp):
    steps = avdtp(*to_configured(), data(SIGNALING, command(0, OPEN, seid(SEID))))
    assert steps[6].calls == [sent(SIGNALING, reject(0, OPEN, bytes([BAD_STATE])))]


@pytest.mark.covers("audio_source_channel_incoming")
def test_a_signalling_channel_the_sink_opens_while_the_sources_is_opening_wins(avdtp):
    steps = avdtp(present(1, block()), play(), incoming(1, SINK_CHANNEL), opened(SIGNALING), "device=0")
    assert steps[2].calls == [f"close {SIGNALING}"]
    assert steps[3].calls == []
    assert steps[4].group("device")["signaling"] == str(SINK_CHANNEL)


@pytest.mark.parametrize("script", [[], ["configured"], ["streaming"]], ids=["idle", "configured", "streaming"])
@pytest.mark.covers("audio_source_channel_incoming")
def test_a_channel_the_sink_opens_when_no_media_channel_is_waited_for_is_closed(avdtp, script):
    prefix = list(to_streaming()) if script == ["streaming"] else list(to_configured()) if script else [
        present(1, block()), incoming(1, SINK_CHANNEL)]
    steps = avdtp(*prefix, incoming(1, 40), incoming(1, 41, psm=0x0017), incoming(9, 42))
    assert calls(steps[-3:]) == ["close 40", "close 41", "close 42"]


# Fragmentation ------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("mtu", [4, 5, 6, 7, 11, 13])
@pytest.mark.covers("AudioSourceOps.send")
def test_a_set_configuration_longer_than_the_mtu_goes_out_in_start_continue_and_end_packets(avdtp, mtu):
    steps = avdtp(*to_configured(mtu=mtu))
    packets = steps[4].sent()
    expected = command(2, SET_CONFIGURATION, seid(1) + seid(SEID) + transport() + codec(CHOSEN))
    assert packets == fragment(expected, mtu)
    assert reassemble(packets) == expected
    assert all(len(packet) <= mtu for packet in packets) and len(packets) > 1


@pytest.mark.covers("AudioSourceOps.send")
def test_a_message_that_fits_the_mtu_exactly_goes_out_as_one_packet(avdtp):
    steps = avdtp(*to_configured(mtu=14))
    assert steps[4].sent() == [command(2, SET_CONFIGURATION, seid(1) + seid(SEID) + transport() + codec(CHOSEN))]


@pytest.mark.parametrize("mtu", [5, 8, 12])
@pytest.mark.covers("AudioSourceOps.send")
def test_the_sources_answers_are_fragmented_to_the_sinks_mtu(avdtp, mtu):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL, mtu),
                  data(SINK_CHANNEL, command(3, GET_ALL_CAPABILITIES, seid(SEID))))
    assert reassemble(steps[2].sent(SINK_CHANNEL)) == accept(3, GET_ALL_CAPABILITIES, SOURCE_CAPABILITIES)
    assert steps[2].sent(SINK_CHANNEL) == fragment(accept(3, GET_ALL_CAPABILITIES, SOURCE_CAPABILITIES), mtu)


@pytest.mark.parametrize("mtu", [4, 5, 9, 16])
@pytest.mark.covers("audio_source_channel_data")
def test_a_fragmented_command_of_the_sink_is_put_together_and_answered(avdtp, mtu):
    message = command(6, SET_CONFIGURATION, seid(SEID) + seid(2) + capability(0x0B, bytes(20)) + transport()
                      + codec(GOOD))
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  *(data(SINK_CHANNEL, packet) for packet in fragment(message, mtu)))
    assert calls(steps[2:-1]) == []
    assert steps[-1].calls == [sent(SINK_CHANNEL, reject(6, SET_CONFIGURATION, bytes([0x0B, BAD_SERV_CATEGORY])))]


@pytest.mark.covers("audio_source_channel_data")
def test_a_fragmented_answer_with_many_capabilities_is_put_together(avdtp):
    info = capability(0x20, bytes(200)) + capability(0x21, bytes(200)) + ALL_SINK
    answer = accept(1, GET_ALL_CAPABILITIES, info)
    steps = avdtp(present(1, block()), play(), opened(SIGNALING), data(SIGNALING, accept(0, DISCOVER, endpoint(1))),
                  *(data(SIGNALING, packet) for packet in fragment(answer, 48)))
    assert parse(steps[-1].sent()[0])["signal"] == SET_CONFIGURATION


@pytest.mark.covers("audio_source_channel_data")
def test_a_fragmented_message_longer_than_the_source_takes_is_dropped(avdtp):
    message = command(6, SET_CONFIGURATION, seid(SEID) + seid(2) + capability(0x0B, bytes(255))
                      + capability(0x0C, bytes(255)) + transport() + codec(GOOD))
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  *(data(SINK_CHANNEL, packet) for packet in fragment(message, 100)))
    assert calls(steps) == []


def broken_sequences() -> dict[str, list[bytes]]:
    """Fragment sequences of a Discover command that 8.4.6 calls corrupt, each followed by nothing."""
    whole = fragment(command(5, GET_CAPABILITIES, seid(SEID) + bytes(10)), 5)
    start, middle, end = whole[0], whole[1:-1], whole[-1]
    relabel = bytes([end[0] ^ 0x10]) + end[1:]
    retype = bytes([end[0] ^ 0x02]) + end[1:]
    early = bytes([start[0], start[1] + 1]) + start[2:]
    late = bytes([start[0], start[1] - 1]) + start[2:]
    return {"continue-without-start": middle + [end], "end-without-start": [end],
            "end-before-all-packets": [early] + middle + [end], "continue-after-all-packets": [late] + middle + [end],
            "other-label": [start] + middle + [relabel], "other-message-type": [start] + middle + [retype],
            "no-packets-announced": [bytes([start[0], 0]) + start[2:]] + middle + [end],
            "single-in-the-middle": [start] + middle[:1] + [command(9, 0)] + middle[1:] + [end],
            "start-in-the-middle": [start] + middle[:1] + whole[:1] + [end],
            "start-too-short": [start[:2]] + middle + [end]}


@pytest.mark.parametrize("name", list(broken_sequences()))
@pytest.mark.covers("audio_source_channel_data")
def test_a_corrupt_packet_sequence_is_dropped_without_an_answer(avdtp, name):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  *(data(SINK_CHANNEL, packet) for packet in broken_sequences()[name]))
    assert calls(steps) == []


@pytest.mark.covers("audio_source_channel_data")
def test_a_single_packet_in_the_middle_of_a_fragmented_message_is_taken_and_the_message_dropped(avdtp):
    whole = fragment(command(5, GET_CAPABILITIES, seid(SEID) + bytes(10)), 5)
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL), data(SINK_CHANNEL, whole[0]),
                  data(SINK_CHANNEL, command(7, GET_CAPABILITIES, seid(SEID))),
                  *(data(SINK_CHANNEL, packet) for packet in whole[1:]))
    assert steps[3].calls == [sent(SINK_CHANNEL, accept(7, GET_CAPABILITIES, SOURCE_CAPABILITIES))]
    assert calls(steps[4:]) == []


@pytest.mark.covers("audio_source_channel_data")
def test_a_start_packet_that_announces_one_packet_is_a_whole_message(avdtp):
    steps = avdtp(present(1, block()), incoming(1, SINK_CHANNEL),
                  data(SINK_CHANNEL, bytes([0x34, 1, GET_CAPABILITIES]) + seid(SEID)))
    assert steps[2].calls == [sent(SINK_CHANNEL, accept(3, GET_CAPABILITIES, SOURCE_CAPABILITIES))]


@pytest.mark.covers("audio_source_channel_writable", "AudioSourceOps.send")
def test_packets_that_find_no_room_go_out_in_order_when_the_channel_is_writable(avdtp):
    steps = avdtp(*to_configured()[:-1], "full=2", data(SIGNALING, accept(2, SET_CONFIGURATION)),
                  data(SIGNALING, command(0, GET_CAPABILITIES, seid(SEID))), f"writable={SIGNALING}",
                  f"writable={SIGNALING}")
    assert steps[6].calls == [f"full {SIGNALING} {command(3, OPEN, seid(1)).hex()}"]
    assert steps[7].calls == [f"full {SIGNALING} {command(3, OPEN, seid(1)).hex()}"]
    assert steps[8].calls == [sent(SIGNALING, command(3, OPEN, seid(1))),
                              sent(SIGNALING, accept(0, GET_CAPABILITIES, SOURCE_CAPABILITIES))]
    assert steps[9].calls == []


@pytest.mark.covers("audio_source_channel_writable")
def test_the_fragments_of_a_message_go_out_whole_before_the_next_message_after_no_room(avdtp):
    """The answer to the sink's Discover also shows the endpoint in use: the source's Set Configuration holds it."""
    steps = avdtp(*to_configured(mtu=6)[:-2], "full=1", data(SIGNALING, accept(1, GET_ALL_CAPABILITIES, ALL_SINK)),
                  data(SIGNALING, command(0, DISCOVER)), f"writable={SIGNALING}")
    expected = fragment(command(2, SET_CONFIGURATION, seid(1) + seid(SEID) + transport() + codec(CHOSEN)), 6)
    assert steps[5].calls == [f"full {SIGNALING} {expected[0].hex()}"]
    assert steps[6].sent() == expected + [accept(0, DISCOVER, endpoint(SEID, in_use=True, tsep=SRC))]
    assert steps[7].calls == []


@pytest.mark.covers("AudioSourceOps.send")
def test_a_message_the_channel_refuses_for_good_is_dropped_and_its_answer_timed_out(avdtp):
    steps = avdtp(present(1, block()), play(), "broken=1", opened(SIGNALING), f"tick={ANSWER_MS}")
    assert steps[3].calls == [f"broken {SIGNALING} {command(0, DISCOVER).hex()}"] and steps[3].wait == ANSWER_MS
    assert steps[4].calls == [f"close {SIGNALING}", "notify 1 failed"]


# The source's timers -----------------------------------------------------------------------------------------------


@pytest.mark.parametrize("answered", [0, 1], ids=["discover", "capabilities"])
@pytest.mark.covers("audio_source_time", "audio_source_wait", "AUDIO_SOURCE_NOTICE_FAILED")
def test_a_sink_that_does_not_answer_discover_or_capabilities_is_taken_as_lost(avdtp, answered):
    script = to_configured()[:3 + answered]
    steps = avdtp(*script, f"tick={ANSWER_MS - 1}", "tick=1", data(SIGNALING, accept(answered, DISCOVER)), "device=0")
    assert steps[-4].calls == [] and steps[-4].wait == 1
    assert steps[-3].calls == [f"close {SIGNALING}", "notify 1 failed"] and steps[-3].wait == FOREVER
    assert steps[-1].group("device")["signaling"] == "0"


@pytest.mark.covers("audio_source_time", "AUDIO_SOURCE_NOTICE_FAILED")
def test_a_set_configuration_without_an_answer_fails_the_play_and_aborts_the_sinks_endpoint(avdtp):
    steps = avdtp(*to_configured()[:-1], f"tick={ANSWER_MS}", data(SIGNALING, accept(2, SET_CONFIGURATION)),
                  data(SIGNALING, accept(3, ABORT)), "device=0")
    assert steps[5].calls == ["notify 1 failed", sent(SIGNALING, command(3, ABORT, seid(1)))]
    assert steps[6].calls == []
    assert steps[7].calls == [] and steps[8].group("device")["state"] == "idle"


@pytest.mark.parametrize("script, signal, last", [
    (to_configured(), OPEN, 3), (to_open(), START_STREAM, 4)], ids=["open", "start"])
@pytest.mark.covers("audio_source_time", "AUDIO_SOURCE_NOTICE_FAILED")
def test_an_open_or_start_without_an_answer_fails_the_play_and_aborts_the_stream(avdtp, script, signal, last):
    steps = avdtp(*script, f"tick={ANSWER_MS}", data(SIGNALING, accept(last + 1, ABORT)))
    assert steps[-2].calls[:2] == ["notify 1 failed", "notify 1 ended"]
    assert steps[-2].calls[-1] == sent(SIGNALING, command(last + 1, ABORT, seid(1)))
    assert steps[-1].calls == ([f"close {MEDIA}"] if signal == START_STREAM else [])


@pytest.mark.parametrize("ask, signal, timeout", [("pause=1", SUSPEND, SUSPEND_MS), ("release=1", CLOSE, ANSWER_MS)])
@pytest.mark.covers("audio_source_time")
def test_a_suspend_or_close_without_an_answer_aborts_the_stream(avdtp, ask, signal, timeout):
    steps = avdtp(*to_streaming(), ask, f"tick={timeout - 1}", "tick=1", data(SIGNALING, accept(6, ABORT)))
    assert steps[9].wait == timeout and steps[10].calls == []
    assert steps[11].calls == ["notify 1 ended", sent(SIGNALING, command(6, ABORT, seid(1)))]
    assert steps[12].calls[0] == f"close {MEDIA}"


@pytest.mark.covers("audio_source_time")
def test_an_abort_without_an_answer_closes_the_channels(avdtp):
    steps = avdtp(*to_streaming(), "release=1", f"tick={ANSWER_MS}", f"tick={ANSWER_MS}", "device=0")
    assert steps[11].calls == [f"close {MEDIA}", f"close {SIGNALING}"]
    assert steps[12].group("device")["state"] == "idle" and steps[12].wait == FOREVER


@pytest.mark.covers("audio_source_time")
def test_an_answer_that_comes_after_its_time_is_dropped(avdtp):
    steps = avdtp(*to_configured()[:-1], f"tick={ANSWER_MS}", data(SIGNALING, accept(2, SET_CONFIGURATION)))
    assert steps[6].calls == []


@pytest.mark.covers("audio_source_channel_data")
def test_an_answer_with_another_label_or_signal_than_the_command_is_dropped(avdtp):
    steps = avdtp(*to_configured()[:3], data(SIGNALING, accept(1, DISCOVER, endpoint(1))),
                  data(SIGNALING, accept(0, GET_CAPABILITIES, endpoint(1))),
                  data(SIGNALING, reject(0, DISCOVER, bytes([BAD_STATE]))))
    assert steps[3].calls == [] and steps[4].calls == []
    assert steps[5].calls == ["notify 1 failed"]


@pytest.mark.covers("audio_source_time")
def test_a_sink_that_does_not_open_its_media_channel_after_its_open_is_aborted(avdtp):
    steps = avdtp(*by_sink()[:-1], f"tick={SINK_MS - 1}", "tick=1", data(SINK_CHANNEL, accept(0, ABORT)))
    assert steps[6].calls == []
    assert steps[7].calls == ["notify 1 ended", sent(SINK_CHANNEL, command(0, ABORT, seid(2)))]
    assert steps[8].calls == []


@pytest.mark.covers("audio_source_time", "audio_source_play")
def test_a_sink_that_configured_but_does_not_open_when_the_platform_plays_is_aborted_and_set_up_anew(avdtp):
    steps = avdtp(*by_sink()[:5], play(), f"tick={SINK_MS}", data(SINK_CHANNEL, accept(0, ABORT)))
    assert steps[5].calls == [] and steps[5].wait == SINK_MS
    assert steps[6].calls == ["notify 1 ended", sent(SINK_CHANNEL, command(0, ABORT, seid(2)))]
    assert steps[7].calls == [sent(SINK_CHANNEL, command(1, DISCOVER))]


@pytest.mark.covers("audio_source_time", "audio_source_play")
def test_a_stream_the_sink_opened_is_left_one_second_for_its_own_start(avdtp):
    early = avdtp(*by_sink(), play(), f"tick={GRACE_MS - 1}", data(SINK_CHANNEL, command(5, START_STREAM, seid(1))))
    assert early[7].calls == [] and early[7].wait == GRACE_MS
    assert early[8].calls == [] and early[9].calls == [sent(SINK_CHANNEL, accept(5, START_STREAM)),
                                                       started(1, channel=SINK_MEDIA)]
    late = avdtp(*by_sink(), play(), f"tick={GRACE_MS}", data(SINK_CHANNEL, accept(0, START_STREAM)))
    assert late[8].calls == [sent(SINK_CHANNEL, command(0, START_STREAM, seid(2)))]
    assert late[9].calls == [started(1, channel=SINK_MEDIA)]


@pytest.mark.covers("audio_source_wait")
def test_nothing_is_timed_while_nothing_waits(avdtp):
    steps = avdtp(*to_streaming(), "tick=100000")
    assert steps[8].wait == FOREVER and steps[9].calls == []


# Channels and links lost -------------------------------------------------------------------------------------------


@pytest.mark.parametrize("stage", range(2, 6), ids=["discover", "capabilities", "configuration", "open"])
@pytest.mark.covers("audio_source_channel_closed", "AUDIO_SOURCE_NOTICE_FAILED")
def test_a_signalling_channel_lost_during_the_set_up_fails_the_play(avdtp, stage):
    steps = avdtp(*to_configured()[:stage + 1], f"closed={SIGNALING}", "device=0", "tick=60000")
    assert steps[stage + 1].calls == (["notify 1 failed"] if stage < 5 else ["notify 1 ended"])
    assert steps[stage + 2].group("device")["state"] == "idle" and steps[stage + 3].calls == []


@pytest.mark.parametrize("script", [to_open(), to_streaming()], ids=["open", "streaming"])
@pytest.mark.covers("audio_source_channel_closed", "AUDIO_SOURCE_NOTICE_ENDED")
def test_a_signalling_channel_lost_with_a_stream_closes_the_media_channel_and_ends_the_stream(avdtp, script):
    steps = avdtp(*script, f"closed={SIGNALING}", "device=0")
    assert steps[-2].calls == [f"close {MEDIA}", "notify 1 ended"]
    assert steps[-1].group("device") | {"version": ""} == {
        "found": "yes", "id": "1", "state": "idle", "signaling": "0", "media": "0", "version": "", "remote": "0",
        "waiting": "0", "initiator": "no"}


@pytest.mark.parametrize("stage", range(1, 7), ids=["connected", "discovered", "asked", "configured", "opened",
                                                 "media"])
@pytest.mark.covers("audio_source_channel_closed", "audio_source_gone")
def test_a_stream_the_sink_set_up_ends_with_its_signalling_channel_or_its_link(avdtp, stage):
    lost = avdtp(*by_sink()[:stage + 1], f"closed={SINK_CHANNEL}", "device=0")
    assert lost[-2].calls == [f"close {SINK_MEDIA}"] * (stage >= 6) + ["notify 1 ended"] * (stage >= 4)
    assert lost[-1].group("device")["signaling"] == "0" and lost[-1].group("device")["state"] == "idle"
    gone = avdtp(*by_sink()[:stage + 1], "gone=1")
    assert gone[-1].calls == ["notify 1 ended"] * (stage >= 4) and gone[-1].devices == 0


@pytest.mark.covers("audio_source_channel_closed")
def test_a_refused_signalling_channel_that_is_told_as_open_afterwards_is_ignored(avdtp):
    steps = avdtp(present(1, block()), play(), f"closed={SIGNALING}", opened(SIGNALING), "device=0")
    assert calls(steps[2:]) == [] and steps[3].wait == SETUP_MS
    assert steps[4].group("device")["signaling"] == "0"


@pytest.mark.covers("AudioSourceOps.open")
def test_a_signalling_channel_the_platform_cannot_open_fails_the_play(avdtp):
    steps = avdtp(present(1, block()), "no_open=1", play())
    assert steps[2].calls == [open_call(1, 0), "notify 1 failed"]


@pytest.mark.covers("AudioSourceOps.open")
def test_a_media_channel_the_platform_cannot_open_aborts_the_stream(avdtp):
    steps = avdtp(*to_configured(), "no_open=1", data(SIGNALING, accept(3, OPEN)))
    assert steps[7].calls == [open_call(1, 0), "notify 1 ended", sent(SIGNALING, command(4, ABORT, seid(1)))]


@pytest.mark.covers("audio_source_channel_closed")
def test_a_media_channel_that_never_opens_aborts_the_stream(avdtp):
    steps = avdtp(*to_configured(), data(SIGNALING, accept(3, OPEN)), f"closed={MEDIA}",
                  data(SIGNALING, accept(4, ABORT)))
    assert steps[7].calls == ["notify 1 ended", sent(SIGNALING, command(4, ABORT, seid(1)))]
    assert steps[8].calls == []


@pytest.mark.covers("audio_source_channel_closed", "AUDIO_SOURCE_NOTICE_ENDED")
def test_a_media_channel_lost_while_streaming_aborts_the_stream(avdtp):
    steps = avdtp(*to_streaming(), f"closed={MEDIA}", data(SIGNALING, accept(5, ABORT)), "device=0")
    assert steps[9].calls == ["notify 1 ended", sent(SIGNALING, command(5, ABORT, seid(1)))]
    assert steps[10].calls == [] and steps[11].group("device")["state"] == "idle"


@pytest.mark.parametrize("stage", range(1, 9))
@pytest.mark.covers("audio_source_gone")
def test_a_sink_gone_at_any_step_is_forgotten_and_its_stream_ends_without_closing_anything(avdtp, stage):
    steps = avdtp(*to_streaming()[:stage + 1], "gone=1", "tick=60000", f"closed={SIGNALING}")
    assert steps[stage + 1].calls == (["notify 1 ended"] if stage >= 5 else [])
    assert steps[stage + 1].devices == 0 and steps[stage + 1].wait == FOREVER
    assert calls(steps[stage + 2:]) == []


@pytest.mark.covers("audio_source_stop")
def test_stop_closes_every_channel_and_forgets_every_sink(avdtp):
    steps = avdtp(*to_streaming(), present(2, block()), incoming(2, 20), "stop", "device=0")
    assert steps[11].calls == [f"close {MEDIA}", f"close {SIGNALING}", "notify 1 ended", "close 20"]
    assert steps[11].devices == 0 and steps[11].wait == FOREVER
    assert steps[12].group("device") == {"found": "no"}


@pytest.mark.covers("audio_source_channel_closed", "audio_source_channel_writable")
def test_events_of_channels_the_source_does_not_have_are_ignored(avdtp):
    steps = avdtp(*to_streaming(), "closed=55", "writable=55", "opened=55,48", "data=55:0001",
                  f"writable={MEDIA}", f"data={MEDIA}:80600001")
    assert calls(steps[9:]) == []


# Media packets -----------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("sequence, timestamp, frames", [(0, 0, 1), (1, 640, 5), (0xFFFF, 0xFFFFFFFF, 15),
                                                         (0x1234, 0x89ABCDEF, 7)])
@pytest.mark.covers("audio_source_media_header")
def test_the_media_header_is_rtp_version_2_with_a_dynamic_payload_type_and_the_sbc_frame_count(avdtp, sequence,
                                                                                               timestamp, frames):
    step = avdtp(f"header={sequence},{timestamp},{frames},13")[0]
    assert step["header.length"] == "13"
    assert media_header(bytes.fromhex(step["header.data"])) == {
        "version": 2, "padding": 0, "extension": 0, "csrc": 0, "marker": 0, "type": 96, "sequence": sequence,
        "timestamp": timestamp, "ssrc": 1, "fragmented": 0, "starting": 0, "last": 0, "rfa": 0, "frames": frames}


@pytest.mark.parametrize("frames, capacity", [(0, 13), (16, 13), (1, 12), (1, 0)])
@pytest.mark.covers("audio_source_media_header")
def test_no_media_header_is_written_without_room_or_with_a_frame_count_the_header_cannot_hold(avdtp, frames,
                                                                                              capacity):
    assert avdtp(f"header=1,1,{frames},{capacity}")[0]["header.length"] == "0"


@pytest.mark.parametrize("mtu, length, frames", [
    (672, 119, 5), (679, 119, 5), (895, 119, 7), (1021, 119, 8), (672, 141, 4), (672, 83, 7), (672, 184, 3),
    (335, 119, 2), (335, 70, 4), (1021, 30, 15), (14, 1, 1), (13, 1, 0), (0, 1, 0), (131, 119, 0), (132, 119, 1),
    (672, 0, 0)])
@pytest.mark.covers("audio_source_frames")
def test_as_many_whole_frames_fit_a_packet_as_the_mtu_leaves_after_the_headers_and_at_most_fifteen(avdtp, mtu, length,
                                                                                                   frames):
    assert avdtp(f"frames={mtu},{length}")[0]["frames"] == str(frames)


# The service record ------------------------------------------------------------------------------------------------


@pytest.mark.covers("audio_source_record")
def test_the_record_is_an_audio_source_over_l2cap_and_avdtp_1_3_of_a2dp_1_4_in_the_public_browse_group(avdtp):
    step = avdtp("record=256")[0]
    record = bytes.fromhex("".join(value for key, value in sorted(step.facts.items())
                                   if key.startswith("record.data.")))
    assert int(step["record.length"]) == len(record) == 58
    pairs = sdp_attributes(record)
    assert [identifier for identifier, _ in pairs] == [0x0001, 0x0004, 0x0005, 0x0009, 0x0311]
    found = dict(pairs)
    assert found[0x0001] == ("sequence", [("uuid", 0x110A)])
    assert found[0x0004] == ("sequence", [("sequence", [("uuid", 0x0100), ("unsigned", PSM)]),
                                          ("sequence", [("uuid", 0x0019), ("unsigned", 0x0103)])])
    assert found[0x0005] == ("sequence", [("uuid", 0x1002)])
    assert found[0x0009] == ("sequence", [("sequence", [("uuid", 0x110D), ("unsigned", 0x0104)])])
    assert found[0x0311] == ("unsigned", 0x0001)
    assert 0x0000 not in found


@pytest.mark.parametrize("capacity", [0, 1, 57])
@pytest.mark.covers("audio_source_record")
def test_no_record_is_written_into_too_little_room(avdtp, capacity):
    assert avdtp(f"record={capacity}")[0]["record.length"] == "0"


@pytest.mark.covers("audio_source_record")
def test_the_record_fits_exactly_its_size(avdtp):
    assert avdtp("record=58")[0]["record.length"] == "58"


# The device table --------------------------------------------------------------------------------------------------


@pytest.mark.covers("audio_source_device")
def test_the_device_table_reports_each_sink_and_a_gone_sinks_slot_is_taken_again(avdtp):
    steps = avdtp(present(5, block()), present(6, block(0x0102)), "gone=5", present(7, block()), "device=0",
                  "device=1", "device=2")
    assert steps[4].group("device")["id"] == "7" and steps[5].group("device")["id"] == "6"
    assert steps[5].group("device")["version"] == str(0x0102)
    assert steps[6].group("device") == {"found": "no"}


# A sink that connects by itself: its own set-up goes first ------------------------------------------------------------

@pytest.mark.covers("audio_source_connected")
def test_a_sink_that_connected_and_does_nothing_is_set_up_by_the_source_after_a_wait(avdtp):
    steps = avdtp(present(1, block()), "connected=1", play(), f"tick={SETUP_MS - 1}", "tick=1")
    assert calls(steps[:4]) == [] and steps[2].wait == SETUP_MS
    assert steps[4].calls == [open_call(1, SIGNALING)]


@pytest.mark.covers("audio_source_connected")
def test_news_of_the_connection_the_source_asked_for_makes_it_wait_for_nothing(avdtp):
    steps = avdtp(present(1, block()), play(), "connected=1", opened(SIGNALING))
    assert steps[2].calls == [] and steps[2].wait == FOREVER
    assert steps[3].calls == [sent(SIGNALING, command(0, DISCOVER))]


@pytest.mark.covers("audio_source_connected")
def test_a_sink_the_source_was_not_told_of_is_not_waited_for(avdtp):
    steps = avdtp("connected=1")
    assert steps[0].calls == [] and steps[0].wait == FOREVER


@pytest.mark.covers("audio_source_channel_incoming")
def test_a_sink_that_opens_the_signalling_channel_and_goes_no_further_is_set_up_by_the_source(avdtp):
    steps = avdtp(present(1, block()), "connected=1", play(), f"tick={SETUP_MS - 1}", incoming(1, SINK_CHANNEL),
                  f"tick={SETUP_MS - 1}", "tick=1")
    assert calls(steps[:6]) == []
    assert steps[6].calls == [sent(SINK_CHANNEL, command(0, DISCOVER))]


@pytest.mark.covers("audio_source_channel_data")
def test_each_command_of_the_sinks_set_up_gives_it_time_for_the_next_and_its_stream_is_started(avdtp):
    setup = [step for command_step in by_sink()[2:] for step in (f"tick={SETUP_MS - 1}", command_step)]
    steps = avdtp(present(1, block()), "connected=1", play(), by_sink()[1], *setup, f"tick={GRACE_MS}",
                  data(SINK_CHANNEL, accept(0, START_STREAM)))
    assert all(parse(packet)["message"] == ACCEPT for packet in sends(steps[:-2], SINK_CHANNEL))
    assert steps[-2].calls == [sent(SINK_CHANNEL, command(0, START_STREAM, seid(2)))]
    assert steps[-1].calls == [started(1, channel=SINK_MEDIA)]


@pytest.mark.covers("audio_source_channel_data")
def test_a_sink_whose_configuration_is_refused_may_send_another(avdtp):
    refused = command(0, SET_CONFIGURATION, seid(SEID) + seid(2) + transport() + codec(b"", codec_type=AAC))
    steps = avdtp(present(1, block()), "connected=1", play(), incoming(1, SINK_CHANNEL), f"tick={SETUP_MS - 1}",
                  data(SINK_CHANNEL, refused), f"tick={SETUP_MS - 1}", *by_sink()[4:5])
    assert parse(steps[5].sent(SINK_CHANNEL)[0])["message"] == REJECT
    assert steps[6].calls == [] and steps[7].calls == [sent(SINK_CHANNEL, accept(2, SET_CONFIGURATION))]


@pytest.mark.covers("audio_source_release", "audio_source_connected")
def test_release_ends_the_wait_for_the_sinks_set_up(avdtp):
    steps = avdtp(present(1, block()), "connected=1", play(), "release=1", f"tick={SETUP_MS}")
    assert steps[3].wait == FOREVER and calls(steps) == []


@pytest.mark.covers("audio_source_channel_closed")
def test_a_sink_that_refuses_the_signalling_channel_is_asked_once_more_and_then_the_play_fails(avdtp):
    steps = avdtp(present(1, block()), play(), f"closed={SIGNALING}", f"tick={SETUP_MS - 1}", "tick=1",
                  f"closed={SIGNALING + 1}", f"tick={SETUP_MS}", play())
    assert calls(steps[2:4]) == [] and steps[2].wait == SETUP_MS
    assert steps[4].calls == [open_call(1, SIGNALING + 1)]
    assert steps[5].calls == ["notify 1 failed"] and steps[5].wait == FOREVER
    assert steps[6].calls == [] and steps[7].calls == [open_call(1, SIGNALING + 2)]


@pytest.mark.covers("audio_source_channel_closed", "audio_source_channel_incoming")
def test_a_sink_that_refuses_the_signalling_channel_and_sets_the_stream_up_itself_has_it_started(avdtp):
    """Seen in a trace: headphones refuse a channel asked for too early, open their own and wait for the Start."""
    steps = avdtp(present(1, block()), play(), f"closed={SIGNALING}", *by_sink()[1:], f"tick={GRACE_MS}",
                  data(SINK_CHANNEL, accept(0, START_STREAM)))
    assert open_call(1, SIGNALING + 1) not in calls(steps)
    assert steps[-2].calls == [sent(SINK_CHANNEL, command(0, START_STREAM, seid(2)))]
    assert steps[-1].calls == [started(1, channel=SINK_MEDIA)]


@pytest.mark.covers("audio_source_gone")
def test_a_sink_whose_connection_ends_after_it_refused_the_channel_is_not_asked_again(avdtp):
    steps = avdtp(present(1, block()), play(), f"closed={SIGNALING}", "gone=1", f"tick={SETUP_MS}")
    assert steps[3].wait == FOREVER and steps[4].calls == []
