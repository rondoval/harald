# SPDX-License-Identifier: MPL-2.0
"""The audio service's decisions (audio/service.c) through LogicService (tests/logic/service.c): which sink the sound
goes to, when it is connected to, and whose volume is changed. The source, the remote control and the player are the
real ones; the stack around them does what the script says."""
import pytest

import avdtpsupport as av
import remotesupport as rc
from servicesupport import (ADDRESSES, FIRST, MTU, NONE, PHONES, RATE, SPEAKER, button, calls, device, disconnected,
                            forgotten, known, opens, play, set_up, sound, streaming, with_volume, without_volume)

pytestmark = pytest.mark.logic

SIGNALING, MEDIA, CONTROL = FIRST, FIRST + 1, FIRST + 2     # the channels of streaming()
NEXT = FIRST + 3                                            # the first channel after them


# Playing -----------------------------------------------------------------------------------------------------------

@pytest.mark.covers("audio_service_size", "audio_service_init", "audio_service_play", "audio_service_channel_opened",
                    "audio_service_channel_data", "audio_service_samples", "audio_service_state",
                    "AudioServiceOps.devices", "AudioServiceOps.device", "AudioServiceOps.load",
                    "AudioServiceOps.open", "AudioServiceOps.send")
def test_a_player_connects_to_the_first_paired_sink_and_its_sound_goes_out_on_the_media_channel(service):
    steps = service(device(PHONES, sink=False), *streaming(), sound())
    assert steps[3].calls == [opens(SPEAKER, SIGNALING)]
    assert not steps[-3].streaming and steps[-2].streaming and steps[-2].sink == SPEAKER
    assert len(steps[-1].sent(MEDIA)) == 1


@pytest.mark.covers("audio_service_play")
def test_without_a_paired_sink_a_player_plays_to_nobody(service):
    steps = service(device(SPEAKER, paired=False), device(PHONES, sink=False), play(), sound(), "pause")
    assert calls(steps) == [] and steps[-1].sink == NONE


@pytest.mark.covers("audio_service_samples")
def test_sound_from_a_player_that_started_before_the_service_counts_as_its_start(service):
    steps = service(*known(), sound(), sound())
    assert steps[2].calls == [opens(SPEAKER, SIGNALING)] and steps[3].calls == []


@pytest.mark.covers("audio_service_pause", "audio_service_play")
def test_a_pause_suspends_the_stream_and_the_next_player_starts_it_again(service):
    steps = service(*streaming(), "pause", av.data(SIGNALING, av.accept(5, av.SUSPEND)), play(),
                    av.data(SIGNALING, av.accept(6, av.START_STREAM)))
    paused, suspended, played, started = steps[-4:]
    assert paused.sent(SIGNALING) == [av.command(5, av.SUSPEND, av.seid(1))]
    assert not suspended.streaming
    assert played.calls == [av.sent(SIGNALING, av.command(6, av.START_STREAM, av.seid(1)))]
    assert started.streaming


@pytest.mark.covers("audio_service_channel_writable")
def test_a_packet_the_channel_had_no_room_for_goes_out_when_there_is_room(service):
    steps = service(*streaming(), "full=1", sound(), f"writable={MEDIA}")
    assert steps[-2].calls == [f"send {MEDIA} full"]
    assert len(steps[-1].sent(MEDIA)) == 1


@pytest.mark.covers("audio_service_answer", "AudioServiceOps.query", "AudioServiceOps.store")
def test_a_sink_without_a_kept_block_is_asked_for_its_records_first_and_played_to_after_the_answer(service):
    steps = service(device(), play(), f"answer={SPEAKER}:")
    assert steps[1].calls == [f"query {SPEAKER}"]
    assert steps[2].calls == [opens(SPEAKER, SIGNALING)]


@pytest.mark.covers("AudioServiceOps.store")
def test_the_version_in_a_sinks_record_is_kept_with_its_bond(service):
    # One record: ProtocolDescriptorList (0x0004) with L2CAP on AVDTP's PSM and AVDTP 1.3 (Core 3 B 5.1.5, A2DP 5.3).
    protocols = bytes.fromhex("3510" "3506" "190100" "090019" "3506" "190019" "090103")
    record = bytes([0x35, 3 + len(protocols)]) + bytes.fromhex("090004") + protocols
    answer = bytes([0x35, len(record)]) + record
    steps = service(device(), play(), f"answer={SPEAKER}:{answer.hex()}")
    assert steps[-1].calls == [f"store {SPEAKER} {av.block(0x0103).hex()}", opens(SPEAKER, SIGNALING)]


@pytest.mark.covers("audio_service_time", "audio_service_wait", "AudioServiceOps.close")
def test_a_sink_that_does_not_answer_is_given_up_when_its_time_is_over(service):
    steps = service(*known(), play(), f"opened={SIGNALING},{MTU}", f"tick={av.ANSWER_MS - 1}", "tick=1")
    assert steps[3].wait == av.ANSWER_MS and steps[4].calls == []
    assert steps[5].calls == [f"close {SIGNALING}"] and steps[5].wait == av.FOREVER


@pytest.mark.covers("audio_service_stop", "AudioServiceOps.close")
def test_stop_closes_every_channel(service):
    steps = service(*streaming(), "stop")
    assert sorted(call for call in steps[-1].calls if call.startswith("close")) == [
        f"close {SIGNALING}", f"close {MEDIA}", f"close {CONTROL}"]
    assert not steps[-1].streaming


# A sink whose connection ends --------------------------------------------------------------------------------------

@pytest.mark.covers("audio_service_device_changed", "audio_service_play")
def test_a_sink_whose_connection_ended_is_connected_to_again_by_the_next_player(service):
    steps = service(*streaming(), *disconnected(), "pause", play(), *set_up(NEXT))
    ended, played = steps[len(streaming()) + 1], steps[len(streaming()) + 3]
    assert ended.sink == SPEAKER and not ended.streaming
    assert played.calls == [opens(SPEAKER, NEXT)]
    assert steps[-1].streaming


@pytest.mark.covers("audio_service_device_changed")
def test_news_of_a_sink_that_is_still_connected_leaves_its_stream_alone(service):
    steps = service(*streaming(), f"changed={SPEAKER}", sound())
    assert steps[-2].calls == [] and steps[-2].streaming
    assert len(steps[-1].sent(MEDIA)) == 1


@pytest.mark.covers("audio_service_device_changed")
def test_a_sink_that_is_forgotten_while_it_is_not_connected_is_not_connected_to_again(service):
    steps = service(*streaming(), *disconnected(), "pause", *forgotten(), play(), sound())
    assert steps[-3].sink == NONE
    assert calls(steps[-2:]) == []


@pytest.mark.covers("audio_service_device_changed")
def test_a_sink_that_is_forgotten_while_it_streams_is_not_connected_to_again_once_its_connection_ended(service):
    script = [*streaming(), device(SPEAKER, paired=False, sink=False, connected=True), f"block={SPEAKER}:",
              f"changed={SPEAKER}", device(SPEAKER, paired=False, sink=False), f"changed={SPEAKER}", "pause", play()]
    steps = service(*script)
    assert steps[-3].sink == NONE and not steps[-3].streaming
    assert calls(steps[-3:]) == []


@pytest.mark.covers("audio_service_device_changed", "audio_service_play")
def test_after_a_sink_is_forgotten_the_next_player_uses_another_paired_one(service):
    steps = service(*streaming(), *known(PHONES), *disconnected(), "pause", *forgotten(), play())
    assert steps[-1].sink == PHONES and steps[-1].calls == [opens(PHONES, NEXT)]


@pytest.mark.covers("audio_service_connected")
def test_a_sink_that_connects_by_itself_while_a_player_plays_is_played_to(service):
    steps = service(*streaming(), *disconnected(), device(connected=True), f"connected={SPEAKER}",
                    f"tick={av.SETUP_MS}")
    assert steps[-2].calls == [] and steps[-1].calls == [opens(SPEAKER, NEXT)]


@pytest.mark.covers("audio_service_connected", "audio_service_channel_incoming")
def test_a_speaker_switched_off_and_on_that_sets_its_stream_up_itself_is_played_to_without_a_new_player(service):
    signaling, media, mine = 7, 8, NEXT
    back = [device(connected=True), f"connected={SPEAKER}", *av.by_sink(SPEAKER)[1:], f"tick={av.GRACE_MS}",
            av.data(signaling, av.accept(0, av.START_STREAM)), sound()]
    steps = service(*streaming(), *disconnected(), *back)
    after = steps[-len(back):]
    assert opens(SPEAKER, mine) not in calls(after)
    assert after[-3].sent(signaling) == [av.command(0, av.START_STREAM, av.seid(2))]
    assert after[-2].streaming and len(after[-1].sent(media)) == 1


@pytest.mark.covers("audio_service_channel_closed", "audio_service_device_changed")
def test_a_sink_that_cannot_be_reached_is_not_asked_a_second_time(service):
    steps = service(*known(), play(), *disconnected(), f"closed={SIGNALING}", f"tick={av.SETUP_MS}", "pause", play())
    assert calls(steps[3:-1]) == []
    assert steps[-1].calls == [opens(SPEAKER, SIGNALING + 1)]


@pytest.mark.covers("audio_service_connected")
def test_a_sink_that_connects_while_nobody_plays_is_the_sink_and_nothing_is_opened(service):
    steps = service(*known(connected=True), f"connected={SPEAKER}")
    assert steps[-1].sink == SPEAKER and steps[-1].calls == []


# The adapter -------------------------------------------------------------------------------------------------------

@pytest.mark.covers("audio_service_adapter_running")
def test_when_an_adapter_runs_the_sink_is_connected_to_once_and_its_stream_is_suspended_as_nobody_plays(service):
    steps = service(*known(), "running", *set_up(), "running")
    assert steps[2].calls == [opens(SPEAKER, SIGNALING)]
    assert av.command(5, av.SUSPEND, av.seid(1)) in steps[-2].sent(SIGNALING) and not steps[-2].streaming
    assert steps[-1].calls == []


@pytest.mark.covers("audio_service_adapter_removed")
def test_a_sink_whose_adapter_is_gone_is_let_go_and_connected_to_again_when_the_adapter_is_back(service):
    again = PHONES                          # the same speaker comes back under another number
    steps = service(*known(), "running", *set_up(), f"unknown={SPEAKER}", "removed", *known(again), "running")
    assert steps[-4].sink == NONE and not steps[-4].streaming
    assert steps[-1].calls == [opens(again, NEXT)]


@pytest.mark.covers("audio_service_adapter_removed")
def test_another_adapters_removal_leaves_the_sink_alone(service):
    steps = service(*streaming(), "removed")
    assert steps[-1].sink == SPEAKER and steps[-1].streaming and steps[-1].calls == []


# The user's choice -------------------------------------------------------------------------------------------------

@pytest.mark.covers("audio_service_chosen")
def test_the_sink_the_user_chose_before_goes_before_the_first_paired_one(service):
    steps = service(*known(SPEAKER), *known(PHONES), f"chosen=0:{ADDRESSES[PHONES]}", play())
    assert steps[-1].sink == PHONES and steps[-1].calls == [opens(PHONES, FIRST)]


@pytest.mark.covers("audio_service_chosen")
def test_when_the_chosen_sink_is_not_paired_the_first_paired_one_is_used(service):
    steps = service(device(PHONES, paired=False), *known(SPEAKER), f"chosen=0:{ADDRESSES[PHONES]}", play())
    assert steps[-1].calls == [opens(SPEAKER, FIRST)]


@pytest.mark.covers("audio_service_set_sink", "AudioServiceOps.choose")
def test_choosing_another_sink_keeps_the_choice_and_closes_the_first_ones_stream(service):
    steps = service(*streaming(), *known(PHONES), f"set_sink=0:{ADDRESSES[PHONES]}")
    assert steps[-1].sink == PHONES and not steps[-1].streaming
    assert steps[-1].calls[0] == f"choose {ADDRESSES[PHONES]}"
    assert av.command(5, av.CLOSE, av.seid(1)) in steps[-1].sent(SIGNALING)


CHANGE = [*streaming(), *known(PHONES), f"set_sink=0:{ADDRESSES[PHONES]}"]      # while a player plays


@pytest.mark.covers("audio_service_set_sink", "audio_service_channel_data")
def test_when_another_sink_is_chosen_while_a_player_plays_the_sound_moves_there_once_the_first_ones_stream_ended(service):
    steps = service(*CHANGE, av.data(SIGNALING, av.accept(5, av.CLOSE)), *set_up(NEXT, PHONES), sound())
    assert opens(PHONES, NEXT) not in steps[len(CHANGE) - 1].calls
    assert steps[len(CHANGE)].calls == [f"close {MEDIA}", f"close {SIGNALING}", opens(PHONES, NEXT)]
    assert steps[-1].sink == PHONES and steps[-1].streaming and len(steps[-1].sent(NEXT + 1)) == 1


@pytest.mark.covers("audio_service_set_sink", "audio_service_channel_closed", "audio_service_device_changed")
@pytest.mark.parametrize("ending", [[f"closed={SIGNALING}"], disconnected(SPEAKER)], ids=["channel", "connection"])
def test_the_sound_moves_to_the_chosen_sink_also_when_the_first_one_goes_away_instead_of_closing_its_stream(service, ending):
    steps = service(*CHANGE, *ending)
    assert steps[-1].calls[-1] == opens(PHONES, NEXT)


@pytest.mark.covers("audio_service_set_sink", "audio_service_time")
def test_the_sound_moves_to_the_chosen_sink_also_when_the_first_one_does_not_answer(service):
    steps = service(*CHANGE, f"tick={av.ANSWER_MS}", f"tick={av.ANSWER_MS}")
    assert steps[-2].sent(SIGNALING) == [av.command(6, av.ABORT, av.seid(1))]
    assert opens(PHONES, NEXT) not in steps[-2].calls and steps[-1].calls[-1] == opens(PHONES, NEXT)


@pytest.mark.covers("audio_service_set_sink")
def test_a_sink_that_is_still_being_set_up_when_another_is_chosen_does_not_become_the_sink_again(service):
    steps = service(*streaming()[:-1], *known(PHONES), f"set_sink=0:{ADDRESSES[PHONES]}",
                    av.data(SIGNALING, av.accept(4, av.START_STREAM)), av.data(SIGNALING, av.accept(5, av.CLOSE)))
    started, closed = steps[-2:]
    assert started.sink == PHONES and not started.streaming
    assert started.calls == [av.sent(SIGNALING, av.command(5, av.CLOSE, av.seid(1)))]
    assert closed.sink == PHONES and closed.calls[-1] == opens(PHONES, CONTROL)


@pytest.mark.covers("audio_service_set_sink", "audio_service_pause")
def test_a_player_that_stops_before_the_first_sinks_stream_ended_leaves_the_chosen_sink_alone(service):
    steps = service(*CHANGE, "pause", av.data(SIGNALING, av.accept(5, av.CLOSE)), play())
    assert steps[-2].calls == [f"close {MEDIA}", f"close {SIGNALING}"]
    assert steps[-1].calls == [opens(PHONES, NEXT)]


@pytest.mark.covers("audio_service_set_sink")
def test_changing_back_before_the_first_sinks_stream_ended_plays_to_the_first_one_again(service):
    steps = service(*CHANGE, f"set_sink=0:{ADDRESSES[SPEAKER]}", av.data(SIGNALING, av.accept(5, av.CLOSE)))
    assert steps[-1].sink == SPEAKER
    assert steps[-1].sent(SIGNALING) == [av.command(6, av.DISCOVER)]
    assert not any(call.startswith(f"open {PHONES} ") for step in steps for call in step.calls)


@pytest.mark.covers("audio_service_set_sink", "AudioServiceOps.choose")
def test_choosing_a_device_that_is_no_paired_sink_keeps_the_choice_and_changes_nothing_else(service):
    steps = service(device(PHONES, paired=False), *streaming(), f"set_sink=0:{ADDRESSES[PHONES]}")
    assert steps[-1].calls == [f"choose {ADDRESSES[PHONES]}"]
    assert steps[-1].sink == SPEAKER and steps[-1].streaming


# Channels the sink opens, and channels that close --------------------------------------------------------------------

@pytest.mark.covers("audio_service_channel_incoming")
def test_a_sink_that_opens_the_stream_set_up_channel_is_answered_and_becomes_the_sink(service):
    steps = service(*known(connected=True), f"incoming={SPEAKER},{av.PSM},7,{MTU}",
                    av.data(7, av.command(0, av.DISCOVER)))
    assert steps[2].sink == SPEAKER
    assert steps[3].sent(7) == [av.accept(0, av.DISCOVER, av.endpoint(1, tsep=av.SRC))]


@pytest.mark.covers("audio_service_channel_incoming")
def test_a_remote_control_channel_the_sink_opens_is_the_remote_controls(service):
    steps = service(*known(connected=True), f"incoming={SPEAKER},{rc.PSM},7,{MTU}")
    (registration,) = steps[-1].sent(7)
    assert rc.pdu(rc.packet(registration).payload).pdu == rc.REGISTER_NOTIFICATION
    assert steps[-1].sink == NONE


@pytest.mark.covers("audio_service_channel_closed")
def test_when_the_media_channel_closes_nothing_more_is_sent_and_the_next_player_sets_the_stream_up_again(service):
    steps = service(*streaming(), f"closed={MEDIA}", sound(), av.data(SIGNALING, av.accept(5, av.ABORT)),
                    "pause", play())
    closed, sounded = steps[-5:-3]
    assert not closed.streaming and closed.sent(SIGNALING) == [av.command(5, av.ABORT, av.seid(1))]
    assert sounded.calls == []
    assert steps[-1].sent(SIGNALING) == [av.command(6, av.DISCOVER)]


# The volume --------------------------------------------------------------------------------------------------------

@pytest.mark.covers("audio_service_set_volume", "audio_service_state")
def test_a_sink_with_a_volume_of_its_own_tells_it_and_has_it_set(service):
    steps = service(*streaming(), *with_volume(64), "volume=100")
    assert steps[-3].volume is None and steps[-2].volume == 64
    (sent,) = steps[-1].sent(CONTROL)
    assert rc.pdu(rc.packet(sent).payload)[0::3] == (rc.SET_ABSOLUTE_VOLUME, bytes([100]))
    assert steps[-1].volume == 100


@pytest.mark.covers("audio_service_set_volume")
def test_the_sound_for_a_sink_with_a_volume_of_its_own_is_not_scaled(service):
    plain = service(*streaming(), *with_volume(), sound())[-1].sent(MEDIA)
    scaled = service(*streaming(), *with_volume(), "volume=10", sound())[-1].sent(MEDIA)
    assert plain == scaled != []


@pytest.mark.covers("audio_service_set_volume")
def test_the_sound_for_a_sink_without_a_volume_is_scaled_here(service):
    plain = service(*streaming(), *without_volume(), sound())[-1].sent(MEDIA)
    steps = service(*streaming(), *without_volume(), "volume=10", sound())
    assert steps[-2].calls == [] and steps[-2].volume == 10
    assert steps[-1].sent(MEDIA) != plain != []


@pytest.mark.covers("audio_service_channel_data")
def test_the_volume_keys_of_a_sink_without_a_volume_change_the_sound_and_come_back_to_full(service):
    plain = service(*streaming(), *without_volume(), sound())[-1].sent(MEDIA)
    down = service(*streaming(), *without_volume(), *button(rc.VOLUME_DOWN), sound())[-1].sent(MEDIA)
    back = service(*streaming(), *without_volume(), *button(rc.VOLUME_DOWN), *button(rc.VOLUME_UP, 2),
                   *button(rc.VOLUME_UP, 4), sound())[-1].sent(MEDIA)
    assert down != plain and back == plain


@pytest.mark.covers("audio_service_set_volume")
def test_a_volume_without_a_sink_is_not_kept(service):
    steps = service("volume=50")
    assert steps[-1].volume is None and steps[-1].calls == []


@pytest.mark.covers("AudioServiceOps.open")
def test_after_a_channel_that_could_not_be_opened_the_next_player_tries_again(service):
    steps = service(*known(), "no_open=1", play(), "pause", play())
    assert steps[3].calls == [opens(SPEAKER, NONE)] and steps[-1].calls == [opens(SPEAKER, FIRST)]
