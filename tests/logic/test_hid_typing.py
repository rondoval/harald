# SPDX-License-Identifier: MPL-2.0
"""The keys typed before and the repeat of the key held (hid/typing.c), which HaraldHID needs for an input.device
without IND_ADDEVENT. What must come out is what input.device 47.1 was seen to do with that command."""
import pytest

pytestmark = pytest.mark.logic

NO_KEY = 0                      # TYPING_NO_KEY
FOREVER = 0xFFFFFFFF            # TYPING_WAIT_FOREVER
KEY_A, KEY_B = 0x04, 0x05       # HID usage IDs
DELAY, PERIOD = 600, 60
WRAP = 1 << 32


def number(step, name: str) -> int:
    return int(step[f"typing.{name}"])


def before(step) -> list[tuple[int, int]]:
    """The keys before, the last one first, as (code, qualifier)."""
    return [(number(step, f"before.{index}.code"), number(step, f"before.{index}.qualifier")) for index in range(2)]


@pytest.mark.covers("typing_sent")
def test_the_keys_before_are_the_last_two_sent_the_last_one_first(hid):
    steps = hid("release=4", "typed=0x20,0", "typed=0x35,1", "typed=0x33,0x80")
    assert [before(step) for step in steps] == [[(0, 0), (0, 0)], [(0x20, 0), (0, 0)], [(0x35, 1), (0x20, 0)],
                                                [(0x33, 0x80), (0x35, 1)]]


@pytest.mark.covers("typing_hold", "typing_repeat", "typing_wait")
def test_a_key_held_repeats_after_the_delay_and_then_every_period(hid):
    steps = hid(f"hold={KEY_A},{DELAY},{PERIOD}", f"tick={DELAY - 1}", "repeat", "tick=1", "repeat", "repeat",
                f"tick={PERIOD - 1}", "repeat", "tick=1", "repeat")
    assert number(steps[0], "wait") == DELAY and number(steps[0], "held") == KEY_A
    asked = [step for step in steps if "typing.repeat" in step]
    assert [(number(step, "repeat"), number(step, "wait")) for step in asked] == [(0, 1), (1, PERIOD), (0, PERIOD),
                                                                                  (0, 1), (1, PERIOD)]


@pytest.mark.covers("typing_repeat")
def test_repeats_missed_by_a_busy_system_are_not_made_up_for(hid):
    steps = hid(f"hold={KEY_A},{DELAY},{PERIOD}", f"tick={DELAY + 10 * PERIOD}", "repeat", "repeat")
    assert [number(step, "repeat") for step in steps[2:]] == [1, 0]
    assert number(steps[3], "wait") == PERIOD


@pytest.mark.covers("typing_release", "typing_wait")
def test_a_key_that_went_up_repeats_no_more(hid):
    steps = hid(f"hold={KEY_A},{DELAY},{PERIOD}", f"release={KEY_A}", f"tick={DELAY}", "repeat")
    assert number(steps[1], "wait") == FOREVER and number(steps[1], "held") == NO_KEY
    assert number(steps[3], "repeat") == 0


@pytest.mark.covers("typing_hold", "typing_release")
def test_the_last_key_down_repeats_and_an_earlier_one_going_up_does_not_stop_it(hid):
    steps = hid(f"hold={KEY_A},{DELAY},{PERIOD}", "tick=100", f"hold={KEY_B},{DELAY},{PERIOD}", f"release={KEY_A}",
                f"tick={DELAY}", "repeat")
    assert number(steps[3], "held") == KEY_B and number(steps[3], "wait") == DELAY
    assert number(steps[5], "repeat") == 1


@pytest.mark.covers("typing_repeat", "typing_wait")
def test_nothing_repeats_before_a_key_was_held(hid):
    steps = hid("repeat")
    assert number(steps[0], "repeat") == 0 and number(steps[0], "wait") == FOREVER


@pytest.mark.parametrize("left", [1, DELAY // 2, DELAY])
@pytest.mark.covers("typing_hold", "typing_repeat", "typing_wait")
def test_a_repeat_comes_on_time_when_the_clock_wraps(hid, left):
    """The time starts anywhere: it is brought to @left milliseconds before it wraps, in steps a timer can take."""
    half = (1 << 31) - 1
    steps = hid(f"tick={half}", f"tick={half}", "release=0", "tick=2", f"tick={WRAP - left - 2 * half - 2}",
                f"hold={KEY_A},{DELAY},{PERIOD}", f"tick={DELAY - 1}", "repeat", "tick=1", "repeat")
    asked = [number(step, "repeat") for step in steps if "typing.repeat" in step]
    assert asked == [0, 1]
