# SPDX-License-Identifier: MPL-2.0
"""What the audio source's tests (test_avdtp.py) share: AVDTP 1.3 signals built and taken apart as section 8 lays
them out (header octet, fragmentation, service capabilities), the SBC codec information of A2DP 1.4.1 4.3.2, the
media packet's headers (AVDTP 7.2.1 and A2DP 4.3.4), SDP data elements read back (Core Volume 3 Part B, 3), and the
scripts that take a sink through the set-up. Everything here is computed from the specifications, not from the code
under test."""
from __future__ import annotations

import struct

from emu68test.vamos import listed

# AVDTP 8.4.2 and 8.4.3: packet and message types.
SINGLE, START, CONTINUE, END = 0, 1, 2, 3
COMMAND, GENERAL_REJECT, ACCEPT, REJECT = 0, 1, 2, 3

# AVDTP 8.5, Table 8.6: signal identifiers.
DISCOVER, GET_CAPABILITIES, SET_CONFIGURATION, GET_CONFIGURATION, RECONFIGURE = 0x01, 0x02, 0x03, 0x04, 0x05
OPEN, START_STREAM, CLOSE, SUSPEND, ABORT, SECURITY_CONTROL = 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B
GET_ALL_CAPABILITIES, DELAY_REPORT = 0x0C, 0x0D

# AVDTP 8.20.6.2 and GAVDP 3.3: error codes.
BAD_HEADER_FORMAT, BAD_LENGTH, BAD_ACP_SEID, SEP_IN_USE, SEP_NOT_IN_USE = 0x01, 0x11, 0x12, 0x13, 0x14
BAD_SERV_CATEGORY, BAD_PAYLOAD_FORMAT, NOT_SUPPORTED_COMMAND, INVALID_CAPABILITIES = 0x17, 0x18, 0x19, 0x1A
BAD_MEDIA_TRANSPORT_FORMAT, BAD_CP_FORMAT, UNSUPPORTED_CONFIGURATION, BAD_STATE = 0x23, 0x27, 0x29, 0x31
# A2DP 5.1.3, Table 5.5.
INVALID_CODEC_TYPE, NOT_SUPPORTED_CODEC_TYPE = 0xC1, 0xC2
INVALID_SAMPLING_FREQUENCY, NOT_SUPPORTED_SAMPLING_FREQUENCY = 0xC3, 0xC4
INVALID_CHANNEL_MODE, NOT_SUPPORTED_CHANNEL_MODE = 0xC5, 0xC6
INVALID_SUBBANDS, NOT_SUPPORTED_SUBBANDS = 0xC7, 0xC8
INVALID_ALLOCATION_METHOD, NOT_SUPPORTED_ALLOCATION_METHOD = 0xC9, 0xCA
INVALID_MINIMUM_BITPOOL, NOT_SUPPORTED_MINIMUM_BITPOOL = 0xCB, 0xCC
INVALID_MAXIMUM_BITPOOL, NOT_SUPPORTED_MAXIMUM_BITPOOL = 0xCD, 0xCE
INVALID_BLOCK_LENGTH, INVALID_CP_TYPE = 0xDD, 0xE0

# AVDTP 8.21.1, Table 8.47: service categories.
MEDIA_TRANSPORT, REPORTING, RECOVERY, CONTENT_PROTECTION = 0x01, 0x02, 0x03, 0x04
HEADER_COMPRESSION, MULTIPLEXING, MEDIA_CODEC, DELAY_REPORTING = 0x05, 0x06, 0x07, 0x08

# Assigned Numbers 6.3.1 and 6.5.1: media and codec types.
AUDIO, VIDEO = 0x0, 0x1
SBC, MPEG12, AAC, VENDOR = 0x00, 0x01, 0x02, 0xFF
SRC, SNK = 0, 1                             # TSEP (8.20.3)

# A2DP 4.3.2, Figure 4.1: the SBC codec information's bits.
F16000, F32000, F44100, F48000 = 0x80, 0x40, 0x20, 0x10
MONO, DUAL, STEREO, JOINT = 0x08, 0x04, 0x02, 0x01
B4, B8, B12, B16 = 0x80, 0x40, 0x20, 0x10
SB4, SB8 = 0x08, 0x04
SNR, LOUDNESS = 0x02, 0x01
ALL_FREQUENCIES, ALL_MODES, ALL_BLOCKS, ALL_ALLOCATIONS = 0xF0, 0x0F, 0xF0, 0x03

# The SBC frame header's values (A2DP B.5.1), as struct AudioSourceStream gives them.
MODE_MONO, MODE_DUAL, MODE_STEREO, MODE_JOINT = 0, 1, 2, 3
ALLOCATION_LOUDNESS, ALLOCATION_SNR = 0, 1

# The platform's side (audio/source.h, tests/logic/avdtp.c).
PSM = 0x0019                    # AVDTP (Assigned Numbers 2.5)
SECURITY = 2                    # HARALD_SECURITY_MEDIUM
MTU = 672
FIRST = 100                     # the first channel LogicAvdtp's platform gives the source; the next is one more
SIGNALING, MEDIA = FIRST, FIRST + 1
SEID = 1                        # the source's endpoint
FOREVER = 0xFFFFFFFF            # AUDIO_SOURCE_WAIT_FOREVER
ANSWER_MS = 3000                # T_GAVDP100's top (GAVDP 8)
SUSPEND_MS = 10000              # Suspend's answer
SINK_MS = 3000                  # the sink's next step (AVDTP 6.13)
GRACE_MS = 1000                 # the sink's own Start
SETUP_MS = 2000                 # each step of a set-up of the sink's own (AUDIO_SETUP_MS)
RATE_44100, RATE_48000 = 44100, 48000

# What the source offers (audio/source.h): 44.1 and 48 kHz, mono, stereo and joint stereo, every block length,
# 8 subbands, both allocation methods, bitpool 2 to 250.
SOURCE_SBC = (F44100 | F48000, MONO | STEREO | JOINT, ALL_BLOCKS, SB8, ALL_ALLOCATIONS, 2, 250)


def header(label: int, packet: int, message: int) -> int:
    """The header octet (8.4): transaction label in bits 7-4, packet type in 3-2, message type in 1-0."""
    return (label & 0x0F) << 4 | (packet & 3) << 2 | (message & 3)


def signal(label: int, message: int, identifier: int, parameters: bytes = b"") -> bytes:
    """A single packet (Table 8.1): the header octet, RFA and the signal identifier, the parameters."""
    return bytes([header(label, SINGLE, message), identifier & 0x3F]) + parameters


def command(label: int, identifier: int, parameters: bytes = b"") -> bytes:
    return signal(label, COMMAND, identifier, parameters)


def accept(label: int, identifier: int, parameters: bytes = b"") -> bytes:
    return signal(label, ACCEPT, identifier, parameters)


def reject(label: int, identifier: int, parameters: bytes = b"") -> bytes:
    return signal(label, REJECT, identifier, parameters)


def general_reject(label: int, identifier: int) -> bytes:
    """A General Reject (Table 8.42): the header with message type 01 and the invalid signal identifier."""
    return signal(label, GENERAL_REJECT, identifier)


def seid(number: int) -> bytes:
    """A SEID in its octet: bits 7-2, RFA below (8.20.1)."""
    return bytes([number << 2])


def endpoint(number: int, in_use: bool = False, media: int = AUDIO, tsep: int = SNK) -> bytes:
    """One endpoint of a Discover answer (Table 8.8): SEID, In Use, RFA; Media Type, TSEP, RFA."""
    return bytes([number << 2 | int(in_use) << 1, media << 4 | tsep << 3])


def capability(category: int, value: bytes = b"") -> bytes:
    """A service capability (Table 8.46): category, LOSC, the value."""
    return bytes([category, len(value)]) + value


def transport() -> bytes:
    """The media transport capability (Table 8.48): no value."""
    return capability(MEDIA_TRANSPORT)


def sbc_info(frequencies: int, modes: int, blocks: int, subbands: int, allocations: int, minimum: int,
             maximum: int) -> bytes:
    """The SBC codec information elements (A2DP Figure 4.1): four octets."""
    return bytes([frequencies | modes, blocks | subbands | allocations, minimum, maximum])


def codec(info: bytes, media: int = AUDIO, codec_type: int = SBC) -> bytes:
    """A media codec capability (Table 8.52): media type in the top four bits, codec type, the information."""
    return capability(MEDIA_CODEC, bytes([media << 4, codec_type]) + info)


def sbc_capabilities(*fields, **named) -> bytes:
    """Media transport and an SBC media codec capability of the given information (sbc_info's order)."""
    return transport() + codec(sbc_info(*fields, **named))


ALL_SINK = sbc_capabilities(ALL_FREQUENCIES, ALL_MODES, ALL_BLOCKS, SB4 | SB8, ALL_ALLOCATIONS, 2, 53)   # a sink that has it all
SOURCE_CAPABILITIES = sbc_capabilities(*SOURCE_SBC)


def configuration(remote: int, info: bytes, local: int = SEID) -> bytes:
    """Set Configuration's parameters as the source sends them (Table 8.16): the sink's SEID, the source's, the
    media transport and the media codec."""
    return seid(remote) + seid(local) + transport() + codec(info)


def parse(packet: bytes) -> dict:
    """A packet taken apart by its header (8.4): label, packet and message type, and for a single or start packet
    the signal identifier (and NOSP), and what follows."""
    first = packet[0]
    found = {"label": first >> 4, "packet": first >> 2 & 3, "message": first & 3}
    if found["packet"] == SINGLE:
        found.update(signal=packet[1] & 0x3F, parameters=packet[2:])
    elif found["packet"] == START:
        found.update(packets=packet[1], signal=packet[2] & 0x3F, parameters=packet[3:])
    else:
        found.update(parameters=packet[1:])
    return found


def fragment(message: bytes, mtu: int) -> list[bytes]:
    """A message in its single-packet form split as 8.3 and 8.4.5 say: a start packet (header, NOSP, signal
    identifier) and continue packets each filled to the MTU, then an end packet with the rest."""
    if len(message) <= mtu:
        return [message]
    label, kind = message[0] >> 4, message[0] & 3
    body = message[2:]
    first, body = body[:mtu - 3], body[mtu - 3:]
    rest = [body[index:index + mtu - 1] for index in range(0, len(body), mtu - 1)]
    packets = [bytes([header(label, START, kind), 1 + len(rest), message[1]]) + first]
    for index, part in enumerate(rest):
        packets.append(bytes([header(label, END if index == len(rest) - 1 else CONTINUE, kind)]) + part)
    return packets


def reassemble(packets: list[bytes]) -> bytes:
    """Packets put back together into the single-packet form; AssertionError when they break 8.4.5 or 8.4.6."""
    first = parse(packets[0])
    if first["packet"] == SINGLE:
        assert len(packets) == 1
        return packets[0]
    assert first["packet"] == START and first["packets"] == len(packets)
    sizes = [len(packet) for packet in packets]
    assert len(set(sizes[:-1])) == 1 and sizes[-1] <= sizes[0], f"8.4.5: {sizes}"
    body = first["parameters"]
    for index, packet in enumerate(packets[1:], 1):
        found = parse(packet)
        assert found["packet"] == (END if index == len(packets) - 1 else CONTINUE)
        assert found["label"] == first["label"] and found["message"] == first["message"]
        body += found["parameters"]
    return signal(first["label"], first["message"], first["signal"], body)


def media_header(packet: bytes) -> dict:
    """The media packet's headers read as RFC 3550's fixed header (AVDTP Figure 7.2) and A2DP's SBC payload header
    (Figure 4.3)."""
    flags, kind, sequence, timestamp, source, payload = struct.unpack(">BBHIIB", packet[:13])
    return {"version": flags >> 6, "padding": flags >> 5 & 1, "extension": flags >> 4 & 1, "csrc": flags & 0x0F,
            "marker": kind >> 7, "type": kind & 0x7F, "sequence": sequence, "timestamp": timestamp, "ssrc": source,
            "fragmented": payload >> 7, "starting": payload >> 6 & 1, "last": payload >> 5 & 1, "rfa": payload >> 4 & 1,
            "frames": payload & 0x0F}


# SDP data elements (Core Volume 3 Part B, 3.2 and 3.3), read independently of core/sdp_data.c.

def sdp_parse(data: bytes, offset: int = 0) -> tuple[tuple, int]:
    """One data element at @offset: (type, value) and the offset after it. A sequence's value is a list of
    elements; numbers and UUIDs are ints; text is bytes."""
    head = data[offset]
    kind, index = head >> 3, head & 7
    offset += 1
    if kind == 0:
        return ("nil", None), offset
    if index <= 4:
        size = 1 << index
    else:
        width = {5: 1, 6: 2, 7: 4}[index]
        size = int.from_bytes(data[offset:offset + width], "big")
        offset += width
    value = data[offset:offset + size]
    assert len(value) == size, "element runs past the end"
    end = offset + size
    if kind in (6, 7):
        items, at = [], 0
        while at < size:
            item, at = sdp_parse(value, at)
            items.append(item)
        return ("sequence", items), end
    names = {1: "unsigned", 2: "signed", 3: "uuid", 4: "text", 5: "boolean", 8: "url"}
    number = int.from_bytes(value, "big") if kind in (1, 2, 3, 5) else value
    return (names[kind], number), end


def sdp_attributes(data: bytes) -> list[tuple[int, tuple]]:
    """An attribute list (a sequence of attribute ID and value in turn) as (ID, value) pairs, in its order."""
    (kind, items), end = sdp_parse(data)
    assert kind == "sequence" and end == len(data)
    assert len(items) % 2 == 0
    pairs = []
    for index in range(0, len(items), 2):
        assert items[index][0] == "unsigned"
        pairs.append((items[index][1], items[index + 1]))
    return pairs


# The platform's steps and calls, as LogicAvdtp takes and prints them.

class AvdtpStep:
    """The state LogicAvdtp printed after one step."""

    def __init__(self, step):
        self.facts = step.facts

    def __getitem__(self, key: str) -> str:
        return self.facts[key]

    def __contains__(self, key: str) -> bool:
        return key in self.facts

    @property
    def calls(self) -> list[str]:
        """What the source called in this step, in order."""
        return listed(self.facts, "call")

    @property
    def wait(self) -> int:
        return int(self.facts["wait"])

    @property
    def devices(self) -> int:
        return int(self.facts["devices"])

    def group(self, name: str) -> dict[str, str]:
        """The facts name.*, without the prefix."""
        return {key[len(name) + 1:]: value for key, value in self.facts.items() if key.startswith(name + ".")}

    def sent(self, channel: int = SIGNALING) -> list[bytes]:
        """The packets the source sent on @channel in this step."""
        return [bytes.fromhex(call.split()[2]) for call in self.calls
                if call.split()[0] == "send" and int(call.split()[1]) == channel and len(call.split()) > 2]


def calls(steps: list[AvdtpStep]) -> list[str]:
    """What the source called over @steps, in order."""
    return [call for step in steps for call in step.calls]


def sends(steps: list[AvdtpStep], channel: int = SIGNALING) -> list[bytes]:
    """The packets sent on @channel over @steps."""
    return [packet for step in steps for packet in step.sent(channel)]


def present(device: int = 1, kept: bytes | None = None) -> str:
    return f"present={device}" + (f":{kept.hex()}" if kept is not None else "")


def block(version: int = 0x0103) -> bytes:
    """The block kept with a sink's bond (audio/source.h): format 1, the sink's AVDTP version big-endian."""
    return bytes([1, version >> 8, version & 0xFF])


def play(device: int = 1, rate: int = RATE_44100, bitpool: int = 0) -> str:
    return f"play={device},{rate},{bitpool}"


def opened(channel: int, mtu: int = MTU) -> str:
    return f"opened={channel},{mtu}"


def incoming(device: int, channel: int, mtu: int = MTU, psm: int = PSM) -> str:
    return f"incoming={device},{psm},{channel},{mtu}"


def data(channel: int, message: bytes) -> str:
    return f"data={channel}:{message.hex()}"


def sent(channel: int, message: bytes) -> str:
    """A send of the source's, as LogicAvdtp prints it."""
    return f"send {channel} {message.hex()}"


def open_call(device: int, channel: int) -> str:
    """The source's open of a channel on the AVDTP PSM."""
    return f"open {device} {PSM} {SECURITY} {channel}"


def started(device: int, channel: int = MEDIA, mtu: int = MTU, rate: int = RATE_44100, blocks: int = 16,
            subbands: int = 8, mode: int = MODE_JOINT, allocation: int = ALLOCATION_LOUDNESS, bitpool: int = 53,
            minimum: int = 2, maximum: int = 53) -> str:
    """The source's started call, as LogicAvdtp prints it."""
    return (f"started {device} {channel} {mtu} {rate} {blocks} {subbands} {mode} {allocation} {bitpool} {minimum} "
            f"{maximum}")


# The set-up of the source as initiator, with a sink that has endpoint 1, answering each command at once.
CHOSEN = sbc_info(F44100, JOINT, B16, SB8, LOUDNESS, 2, 53)    # the source's choice from ALL_SINK at 44.1 kHz


def to_configured(device: int = 1, capabilities: bytes = ALL_SINK, version: int = 0x0103,
                  rate: int = RATE_44100, bitpool: int = 0, mtu: int = MTU) -> list[str]:
    """Steps up to an accepted Set Configuration: labels 0 to 2 used; the Open (label 3) goes out last."""
    asked = GET_ALL_CAPABILITIES if version >= 0x0103 else GET_CAPABILITIES
    return [present(device, block(version)), play(device, rate, bitpool), opened(SIGNALING, mtu),
            data(SIGNALING, accept(0, DISCOVER, endpoint(1))),
            data(SIGNALING, accept(1, asked, capabilities)),
            data(SIGNALING, accept(2, SET_CONFIGURATION))]


def to_open(device: int = 1, media_mtu: int = MTU, **arguments) -> list[str]:
    """Steps up to an open stream with its media channel open: the Start (label 4) goes out last."""
    return to_configured(device, **arguments) + [data(SIGNALING, accept(3, OPEN)), opened(MEDIA, media_mtu)]


def to_streaming(device: int = 1, **arguments) -> list[str]:
    """Steps up to a streaming stream the source set up: labels 0 to 4 used."""
    return to_open(device, **arguments) + [data(SIGNALING, accept(4, START_STREAM))]


def by_sink(device: int = 1, info: bytes = CHOSEN, remote: int = 2, mtu: int = MTU) -> list[str]:
    """The sink connects and sets up a stream: signalling channel 7, Discover, Get All Capabilities, Set
    Configuration of @info from its endpoint @remote, Open, its media channel 8. Labels 0 to 4 are the sink's."""
    return [present(device, block()), incoming(device, 7, mtu), data(7, command(0, DISCOVER)),
            data(7, command(1, GET_ALL_CAPABILITIES, seid(SEID))),
            data(7, command(2, SET_CONFIGURATION, seid(SEID) + seid(remote) + transport() + codec(info))),
            data(7, command(3, OPEN, seid(SEID))), incoming(device, 8, mtu)]
