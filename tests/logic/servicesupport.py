# SPDX-License-Identifier: MPL-2.0
"""What the audio service's tests share (LogicService, tests/logic/service.c): the devices the stack knows, and the
scripts that take a sink to a stream and to its volume. The sink's side of AVDTP and AVRCP is avdtpsupport.py's and
remotesupport.py's, built from the specifications."""
from __future__ import annotations

from emu68test.vamos import listed

import avdtpsupport as av
import remotesupport as rc

NONE = 0                        # AUDIO_SERVICE_NONE
FIRST = 100                     # the first channel the stack gives the service; the next is one more
RATE = av.RATE_44100
MTU = av.MTU
PACKET_FRAMES = 128 * 5         # sample frames in a media packet: five SBC frames of 16 blocks, 8 subbands
SPEAKER, PHONES = 1, 2          # two devices
ADDRESSES = {SPEAKER: "0a0b0c0d0e01", PHONES: "0a0b0c0d0e02"}


class ServiceStep:
    """The state LogicService printed after one step."""

    def __init__(self, step):
        self.facts = step.facts

    def __getitem__(self, key: str) -> str:
        return self.facts[key]

    @property
    def calls(self) -> list[str]:
        """What the service called in this step, in order."""
        return listed(self.facts, "call")

    @property
    def sink(self) -> int:
        return int(self.facts["sink"])

    @property
    def streaming(self) -> bool:
        return self.facts["streaming"] == "yes"

    @property
    def volume(self) -> int | None:
        """The sink's volume, None while it is not known."""
        return int(self.facts["volume"]) if self.facts["volume_known"] == "yes" else None

    @property
    def wait(self) -> int:
        return int(self.facts["wait"])

    def sent(self, channel: int) -> list[bytes]:
        """The packets sent on @channel in this step, as far as they are printed."""
        return [bytes.fromhex(call.split()[2]) for call in self.calls if call.startswith(f"send {channel} ")]


def calls(steps: list[ServiceStep]) -> list[str]:
    """What the service called over @steps, in order."""
    return [call for step in steps for call in step.calls]


def device(number: int = SPEAKER, *, paired: bool = True, connected: bool = False, sink: bool = True) -> str:
    """The stack knows a device, or something new of it. The service is not told."""
    return f"device={number},{paired:d},{connected:d},{sink:d}:{ADDRESSES[number]}"


def known(number: int = SPEAKER, **facts: bool) -> list[str]:
    """A paired sink that was streamed to before: its AVDTP version is kept with the bond."""
    return [device(number, **facts), f"block={number}:{av.block().hex()}"]


def disconnected(number: int = SPEAKER) -> list[str]:
    """The device's connection ended, as the stack tells it."""
    return [device(number), f"changed={number}"]


def forgotten(number: int = SPEAKER) -> list[str]:
    """The user forgets a device that is not connected: its bond goes, and the block with it."""
    return [device(number, paired=False, sink=False), f"block={number}:", f"changed={number}"]


def play(rate: int = RATE) -> str:
    return f"play={rate}"


def opens(number: int, channel: int) -> str:
    """The service opens a stream set-up channel to a device: it connects to it."""
    return av.open_call(number, channel)


def set_up(channel: int = FIRST, number: int = SPEAKER) -> list[str]:
    """The sink answers, from the signalling channel @channel on, until its stream streams: the media channel is
    the next one, the remote control's the one after it."""
    return [device(number, connected=True), f"opened={channel},{MTU}",
            av.data(channel, av.accept(0, av.DISCOVER, av.endpoint(1))),
            av.data(channel, av.accept(1, av.GET_ALL_CAPABILITIES, av.ALL_SINK)),
            av.data(channel, av.accept(2, av.SET_CONFIGURATION)), av.data(channel, av.accept(3, av.OPEN)),
            f"opened={channel + 1},{MTU}", av.data(channel, av.accept(4, av.START_STREAM))]


def streaming() -> list[str]:
    """A player plays to the speaker: signalling channel 100, media 101, the remote control's 102 opening."""
    return [*known(), play(), *set_up()]


def sound(packets: int = 1) -> str:
    """Sound for this many media packets."""
    return f"samples={RATE},{packets * PACKET_FRAMES}"


def remote_data(message: bytes, channel: int = FIRST + 2) -> str:
    """A message of the sink's on the remote control's channel."""
    return f"data={channel}:{message.hex()}"


def with_volume(volume: int = 64) -> list[str]:
    """The remote control's channel opens and the sink tells its volume."""
    return [f"opened={FIRST + 2},{MTU}",
            remote_data(rc.avctp(1, True, rc.vendor(rc.INTERIM, rc.REGISTER_NOTIFICATION,
                                                    bytes([rc.EVENT_VOLUME, volume]))))]


def without_volume() -> list[str]:
    """The remote control's channel opens and the sink says it has no volume to set."""
    return [f"opened={FIRST + 2},{MTU}",
            remote_data(rc.avctp(1, True, rc.vendor(rc.NOT_IMPLEMENTED, rc.REGISTER_NOTIFICATION,
                                                    bytes([rc.EVENT_VOLUME, 0, 0, 0, 0]))))]


def button(operation: int, label: int = 0) -> list[str]:
    """The sink's button goes down and up."""
    return [remote_data(rc.avctp(label, False, rc.pass_through(operation))),
            remote_data(rc.avctp(label + 1, False, rc.pass_through(operation, release=True)))]
