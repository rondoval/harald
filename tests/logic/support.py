# SPDX-License-Identifier: MPL-2.0
"""What the logic tests share: reading a step's state, writing HCI packets, and scripted controllers
for LogicCore (tests/logic/core.c)."""
from __future__ import annotations

import struct
import zlib

from emu68test.vamos import grouped, listed

# Opcodes, as the Core Specification numbers them (Volume 4 Part E, 7).
INQUIRY = 0x0401
INQUIRY_CANCEL = 0x0402
CREATE_CONNECTION = 0x0405
DISCONNECT = 0x0406
ACCEPT_CONNECTION_REQUEST = 0x0409
REJECT_CONNECTION_REQUEST = 0x040A
REMOTE_NAME_REQUEST = 0x0419
REMOTE_NAME_REQUEST_CANCEL = 0x041A
WRITE_DEFAULT_LINK_POLICY_SETTINGS = 0x080F
SET_EVENT_MASK = 0x0C01
RESET = 0x0C03
WRITE_LOCAL_NAME = 0x0C13
WRITE_CONNECTION_ACCEPT_TIMEOUT = 0x0C16
WRITE_SCAN_ENABLE = 0x0C1A
WRITE_CLASS_OF_DEVICE = 0x0C24
WRITE_INQUIRY_MODE = 0x0C45
WRITE_EXTENDED_INQUIRY_RESPONSE = 0x0C52
WRITE_SIMPLE_PAIRING_MODE = 0x0C56
READ_LOCAL_VERSION_INFORMATION = 0x1001
READ_LOCAL_SUPPORTED_COMMANDS = 0x1002
READ_LOCAL_SUPPORTED_FEATURES = 0x1003
READ_LOCAL_EXTENDED_FEATURES = 0x1004
READ_BUFFER_SIZE = 0x1005
READ_BD_ADDR = 0x1009

# LMP feature bits (Volume 2 Part C, 3.3) and a Supported_Commands bit (Volume 4 Part E, 6.27).
FEATURE_ROLE_SWITCH = 5
FEATURE_SNIFF = 7
FEATURE_INQUIRY_RSSI = 30
FEATURE_BREDR_NOT_SUPPORTED = 37
FEATURE_EXTENDED_INQUIRY = 48
FEATURE_EXTENDED_FEATURES = 63
COMMAND_WRITE_DEFAULT_LINK_POLICY = 5 * 8 + 4

EVENT_COMMAND_COMPLETE = 0x0E
EVENT_COMMAND_STATUS = 0x0F

RESET_WAIT = 100                # ms the bring-up waits after Reset completes (BRINGUP_RESET_WAIT)
RESET_WAITED = (f"tick={RESET_WAIT}", "auto")   # the steps that let that wait pass and answer what follows


class Step:
    """The state LogicCore printed after one step."""

    def __init__(self, facts: dict[str, str]):
        self.facts = facts

    def __getitem__(self, key: str) -> str:
        return self.facts[key]

    def __contains__(self, key: str) -> bool:
        return key in self.facts

    @property
    def state(self) -> str:
        return self.facts["state"]

    @property
    def sent(self) -> list[dict[str, str]]:
        """The packets the core sent in this step: hex (the first octets), length, sum."""
        return grouped(self.facts, "sent")

    @property
    def opcodes(self) -> list[int]:
        """The opcodes of the commands sent in this step."""
        return [int(packet["hex"][4:6] + packet["hex"][2:4], 16) for packet in self.sent if packet["hex"][:2] == "01"]

    @property
    def events(self) -> list[str]:
        return listed(self.facts, "event")

    def group(self, name: str) -> dict[str, str]:
        """The facts name.*, without the prefix."""
        return {key[len(name) + 1:]: value for key, value in self.facts.items() if key.startswith(name + ".")}


def opcodes(steps: list[Step]) -> list[int]:
    """The opcodes of every command sent over @steps, in order."""
    return [opcode for step in steps for opcode in step.opcodes]


def events(steps: list[Step]) -> list[str]:
    """Every event posted over @steps, in order."""
    return [event for step in steps for event in step.events]


def command(opcode: int, parameters: bytes = b"") -> bytes:
    """An HCI command as the transport carries it."""
    return bytes([1]) + struct.pack("<HB", opcode, len(parameters)) + parameters


def packet(data: bytes) -> dict[str, str]:
    """What LogicCore prints for a packet sent: compare with an entry of Step.sent."""
    return {"hex": data[:64].hex(), "length": str(len(data)), "sum": str(zlib.adler32(data))}


def event(code: int, parameters: bytes) -> str:
    """An rx= step for an HCI event."""
    return "rx=" + (bytes([4, code, len(parameters)]) + parameters).hex()


def complete(opcode: int, returned: bytes, credits: int = 1) -> str:
    """An rx= step for a Command Complete event."""
    return event(EVENT_COMMAND_COMPLETE, struct.pack("<BH", credits, opcode) + returned)


def status(opcode: int, code: int = 0, credits: int = 1) -> str:
    """An rx= step for a Command Status event."""
    return event(EVENT_COMMAND_STATUS, struct.pack("<BBH", code, credits, opcode))


def address(text: str) -> bytes:
    """An address written the way people read it, as HCI carries it."""
    return bytes.fromhex(text.replace(":", ""))[::-1]


def bits(*numbers: int, size: int = 8) -> bytes:
    """A bit field of @size octets with the bits @numbers set."""
    field = bytearray(size)
    for number in numbers:
        field[number // 8] |= 1 << (number % 8)
    return bytes(field)


class Controller:
    """A controller for LogicCore to answer from: the answer to each command of the bring-up.

    The defaults are a Bluetooth 4.0 BR/EDR controller that needs no setup. answers() gives the steps
    that script it; a test changes a field, or adds steps of its own, before it starts the core."""

    def __init__(self):
        self.hci_version = 6
        self.hci_revision = 0x1234
        self.lmp_version = 6
        self.manufacturer = 10          # Cambridge Silicon Radio
        self.lmp_subversion = 0x5678
        self.features = bits(FEATURE_ROLE_SWITCH, FEATURE_SNIFF, FEATURE_INQUIRY_RSSI, FEATURE_EXTENDED_INQUIRY,
                             FEATURE_EXTENDED_FEATURES)
        self.features1 = bits(0)
        self.commands = bits(COMMAND_WRITE_DEFAULT_LINK_POLICY, size=64)
        self.address = "00:1a:7d:da:71:13"
        self.acl_length = 1021
        self.acl_packets = 8
        self.failing: dict[int, int] = {}       # opcode: the status its Command Complete carries

    def version(self) -> bytes:
        return struct.pack("<BBHBHH", 0, self.hci_version, self.hci_revision, self.lmp_version, self.manufacturer,
                           self.lmp_subversion)

    def returned(self) -> dict[int, bytes]:
        """The return parameters of each command, status first."""
        found = {
            RESET: b"\0",
            READ_LOCAL_VERSION_INFORMATION: self.version(),
            READ_LOCAL_SUPPORTED_COMMANDS: b"\0" + self.commands,
            READ_LOCAL_SUPPORTED_FEATURES: b"\0" + self.features,
            READ_LOCAL_EXTENDED_FEATURES: b"\0\x01\x01" + self.features1,
            READ_BD_ADDR: b"\0" + address(self.address),
            READ_BUFFER_SIZE: struct.pack("<BHBHH", 0, self.acl_length, 48, self.acl_packets, 0),
        }
        for opcode in (WRITE_SIMPLE_PAIRING_MODE, SET_EVENT_MASK, WRITE_INQUIRY_MODE,
                       WRITE_DEFAULT_LINK_POLICY_SETTINGS,
                       WRITE_CONNECTION_ACCEPT_TIMEOUT, WRITE_LOCAL_NAME, WRITE_CLASS_OF_DEVICE,
                       WRITE_EXTENDED_INQUIRY_RESPONSE, WRITE_SCAN_ENABLE):
            found[opcode] = b"\0"
        for opcode, code in self.failing.items():
            found[opcode] = bytes([code])
        return found

    def answers(self) -> list[str]:
        """The reply= steps that give LogicCore's controller its answers."""
        return [f"reply={opcode:04x}:{returned.hex()}" for opcode, returned in self.returned().items()]

    def running(self) -> list[str]:
        """The steps that bring this controller up: its answers, start, auto, the wait after Reset, auto."""
        return [*self.answers(), "start", "auto", *RESET_WAITED]


# The commands of a bring-up of the default Controller, in order.
BRINGUP = [
    RESET, READ_LOCAL_VERSION_INFORMATION, READ_LOCAL_SUPPORTED_COMMANDS, READ_LOCAL_SUPPORTED_FEATURES,
    READ_LOCAL_EXTENDED_FEATURES, READ_BD_ADDR, READ_BUFFER_SIZE, SET_EVENT_MASK, WRITE_INQUIRY_MODE,
    WRITE_DEFAULT_LINK_POLICY_SETTINGS, WRITE_CONNECTION_ACCEPT_TIMEOUT, WRITE_LOCAL_NAME, WRITE_CLASS_OF_DEVICE,
    WRITE_EXTENDED_INQUIRY_RESPONSE, WRITE_SCAN_ENABLE,
]


# Events and opcodes of discovery and connections, as the Core Specification numbers them (Volume 4 Part E, 7.7).
EVENT_INQUIRY_COMPLETE = 0x01
EVENT_INQUIRY_RESULT = 0x02
EVENT_CONNECTION_COMPLETE = 0x03
EVENT_CONNECTION_REQUEST = 0x04
EVENT_DISCONNECTION_COMPLETE = 0x05
EVENT_REMOTE_NAME_REQUEST_COMPLETE = 0x07
EVENT_HARDWARE_ERROR = 0x10
EVENT_INQUIRY_RESULT_WITH_RSSI = 0x22
EVENT_EXTENDED_INQUIRY_RESULT = 0x2F

# Extended inquiry response data types (Assigned Numbers, Generic Access Profile data types).
DATA_SHORTENED_NAME = 0x08
DATA_COMPLETE_NAME = 0x09

NAME_SIZE = 248                 # Remote_Name and Local_Name
EIR_SIZE = 240                  # Extended_Inquiry_Response


def inquiry_response(device: str, page_scan: int = 1, device_class: bytes = b"\x04\x01\x00", clock_offset: int = 0,
                     rssi: int | None = None, old: bool = False) -> bytes:
    """One response of Inquiry Result (no @rssi) or Inquiry Result with RSSI: address, Page_Scan_Repetition_Mode,
    reserved octet(s), Class_Of_Device (least significant octet first), Clock_Offset, RSSI. @old gives the form some
    old controllers send for the RSSI event, with two reserved octets as Inquiry Result has: 15 octets."""
    reserved = 2 if rssi is None or old else 1
    body = address(device) + bytes([page_scan]) + bytes(reserved) + device_class + struct.pack("<H", clock_offset)
    return body + (struct.pack("<b", rssi) if rssi is not None else b"")


def inquiry_result(*responses: bytes, code: int = EVENT_INQUIRY_RESULT) -> str:
    """An rx= step for Inquiry Result (code 0x02) or Inquiry Result with RSSI (0x22): Num_Responses, then the
    responses, one after the other."""
    return event(code, bytes([len(responses)]) + b"".join(responses))


def extended_inquiry_result(device: str, data: bytes = b"", page_scan: int = 1, device_class: bytes = b"\x04\x01\x00",
                            clock_offset: int = 0, rssi: int = -50, padding: bool = True) -> str:
    """An rx= step for Extended Inquiry Result: Num_Responses 1, a response of 14 octets as Inquiry Result with RSSI
    has it, then Extended_Inquiry_Response of 240 octets: @data, zero filled unless @padding is False."""
    response = address(device) + bytes([page_scan, 0]) + device_class + struct.pack("<Hb", clock_offset, rssi)
    return event(EVENT_EXTENDED_INQUIRY_RESULT, b"\x01" + response + (data.ljust(EIR_SIZE, b"\0") if padding else data))


def eir_field(data_type: int, data: bytes) -> bytes:
    """One structure of an extended inquiry response: Length (type and data), type, data."""
    return bytes([len(data) + 1, data_type]) + data


def inquiry_complete(code: int = 0) -> str:
    """An rx= step for Inquiry Complete."""
    return event(EVENT_INQUIRY_COMPLETE, bytes([code]))


def remote_name_complete(device: str, name: str = "", code: int = 0) -> str:
    """An rx= step for Remote Name Request Complete: Status, BD_ADDR, Remote_Name of 248 octets, zero filled."""
    return event(EVENT_REMOTE_NAME_REQUEST_COMPLETE,
                 bytes([code]) + address(device) + name.encode().ljust(NAME_SIZE, b"\0"))


def connection_complete(device: str, handle: int, code: int = 0, link_type: int = 1, encryption: int = 0) -> str:
    """An rx= step for Connection Complete: Status, Connection_Handle, BD_ADDR, Link_Type (1 is ACL),
    Encryption_Enabled."""
    return event(EVENT_CONNECTION_COMPLETE,
                 struct.pack("<BH", code, handle) + address(device) + bytes([link_type, encryption]))


def connection_request(device: str, link_type: int = 1, device_class: bytes = b"\x04\x01\x00") -> str:
    """An rx= step for Connection Request: BD_ADDR, Class_Of_Device, Link_Type (0 SCO, 1 ACL, 2 eSCO)."""
    return event(EVENT_CONNECTION_REQUEST, address(device) + device_class + bytes([link_type]))


def disconnection_complete(handle: int, reason: int = 0x13, code: int = 0) -> str:
    """An rx= step for Disconnection Complete: Status, Connection_Handle, Reason."""
    return event(EVENT_DISCONNECTION_COMPLETE, struct.pack("<BHB", code, handle, reason))


def hardware_error(code: int = 0x10) -> str:
    """An rx= step for Hardware Error: Hardware_Code."""
    return event(EVENT_HARDWARE_ERROR, bytes([code]))


def remote_features(handle: int, features: bytes = bytes(8), code: int = 0) -> str:
    """A Read Remote Supported Features Complete event (0x0B): Status, Connection_Handle, LMP_Features."""
    return event(0x0B, struct.pack("<BH", code, handle) + features)


def acl(handle: int, data: bytes, boundary: int = 2) -> bytes:
    """An HCI ACL data packet as the transport carries it: the handle with the Packet_Boundary flag in bits
    12-13 (2 = first fragment from the controller, 1 = continuing), Data_Total_Length, the data."""
    return bytes([2]) + struct.pack("<HH", handle | (boundary << 12), len(data)) + data


def l2cap(cid: int, payload: bytes) -> bytes:
    """An L2CAP PDU: the payload's length, the channel ID, the payload."""
    return struct.pack("<HH", len(payload), cid) + payload


def signal(code: int, identifier: int, data: bytes = b"") -> bytes:
    """One L2CAP signalling command: Code, Identifier, Length, Data."""
    return struct.pack("<BBH", code, identifier, len(data)) + data


# L2CAP: the commands' codes and the results, as the Core Specification gives them (Volume 3 Part A, 4).
SIGNALLING_CID = 0x0001
FIRST_CID = 0x0040              # the first dynamically allocated channel ID
HANDLE = 0x0042                 # the connection handle the shared builders use
PEER_CID = 0x0140               # the device's end of a channel the builders open

COMMAND_REJECT = 0x01
CONNECTION_REQUEST = 0x02
CONNECTION_RESPONSE = 0x03
CONFIGURATION_REQUEST = 0x04
CONFIGURATION_RESPONSE = 0x05
DISCONNECTION_REQUEST = 0x06
DISCONNECTION_RESPONSE = 0x07
ECHO_REQUEST = 0x08
ECHO_RESPONSE = 0x09
INFORMATION_REQUEST = 0x0A
INFORMATION_RESPONSE = 0x0B

OPTION_MTU = 0x01
OPTION_FLUSH_TIMEOUT = 0x02
OPTION_QOS = 0x03
OPTION_MODE = 0x04              # retransmission and flow control
OPTION_FCS = 0x05
OPTION_HINT = 0x80              # the type's top bit: skip an option that is not known


def rx_acl(data: bytes) -> str:
    """An rx= step for an ACL packet built with acl()."""
    return "rx=" + data.hex()


def sig_rx(*commands: bytes, handle: int = HANDLE) -> str:
    """An rx= step for one packet on the signalling channel with these commands (each from signal())."""
    return rx_acl(acl(handle, l2cap(SIGNALLING_CID, b"".join(commands))))


def sig_out(*commands: bytes, handle: int = HANDLE) -> dict[str, str]:
    """What LogicCore prints for the packet the core sends on the signalling channel with these commands: a
    first fragment, automatically flushable (the default Controller has no Non-flushable Packet Boundary Flag)."""
    return packet(acl(handle, l2cap(SIGNALLING_CID, b"".join(commands))))


def sig_connection_request(identifier: int, psm: int, source: int) -> bytes:
    """Connection Request: PSM, Source CID."""
    return signal(CONNECTION_REQUEST, identifier, struct.pack("<HH", psm, source))


def sig_connection_response(identifier: int, destination: int, source: int, result: int = 0, status: int = 0) -> bytes:
    """Connection Response: Destination CID, Source CID, Result, Status."""
    return signal(CONNECTION_RESPONSE, identifier, struct.pack("<HHHH", destination, source, result, status))


def sig_option(kind: int, value: bytes) -> bytes:
    """A configuration option: Type, Length, value."""
    return bytes([kind, len(value)]) + value


def sig_mtu(mtu: int) -> bytes:
    """The MTU option."""
    return sig_option(OPTION_MTU, struct.pack("<H", mtu))


def sig_mode(mode: int) -> bytes:
    """The retransmission and flow control option (9 octets): Mode, TxWindow, MaxTransmit, RetransmissionTimeout,
    MonitorTimeout, MPS. Only the mode is set; basic mode (0) is all zero."""
    return sig_option(OPTION_MODE, bytes([mode]) + bytes(8))


def sig_configuration_request(identifier: int, destination: int, options: bytes = b"", flags: int = 0) -> bytes:
    """Configuration Request: Destination CID, Flags, options."""
    return signal(CONFIGURATION_REQUEST, identifier, struct.pack("<HH", destination, flags) + options)


def sig_configuration_response(identifier: int, source: int, result: int = 0, options: bytes = b"",
                               flags: int = 0) -> bytes:
    """Configuration Response: Source CID, Flags, Result, options."""
    return signal(CONFIGURATION_RESPONSE, identifier, struct.pack("<HHH", source, flags, result) + options)


def sig_disconnection(code: int, identifier: int, destination: int, source: int) -> bytes:
    """Disconnection Request (DISCONNECTION_REQUEST) or Response: Destination CID, Source CID."""
    return signal(code, identifier, struct.pack("<HH", destination, source))


def sig_reject(identifier: int, reason: int, data: bytes = b"") -> bytes:
    """Command Reject: Reason, then the reason's data."""
    return signal(COMMAND_REJECT, identifier, struct.pack("<H", reason) + data)


DEVICE = "aa:bb:cc:dd:ee:01"    # the device the shared builders connect to
OTHER_DEVICE = "aa:bb:cc:dd:ee:02"
OTHER_HANDLE = 0x0043


def running(*steps: str, controller: Controller | None = None, features_status: int = 0,
            extended_status: int = 0) -> list[str]:
    """A running controller that accepts every command it is sent (Command Status 0 for the connection and
    feature-reading commands, or the given statuses for Read Remote Supported / Extended Features), then @steps."""
    answers = ["status=0405:00", "status=0406:00", f"status=041b:{features_status:02x}",
               f"status=041c:{extended_status:02x}"]
    return [*(controller or Controller()).running(), *answers, *steps]


def linked(*steps: str, controller: Controller | None = None, device: str = DEVICE, handle: int = HANDLE,
           features: bytes = bytes(8)) -> list[str]:
    """A running controller with link 0 up to @device and its features read (@features, page 0), then @steps."""
    return running(f"connect={device}", "auto", connection_complete(device, handle), "auto",
                   remote_features(handle, features), *steps, controller=controller)


def two_links(*steps: str, controller: Controller | None = None) -> list[str]:
    """Links 0 (DEVICE, handle 0x42) and 1 (OTHER_DEVICE, handle 0x43), both up and ready, then @steps."""
    return linked(f"connect={OTHER_DEVICE}", "auto", connection_complete(OTHER_DEVICE, OTHER_HANDLE), "auto",
                  remote_features(OTHER_HANDLE), *steps, controller=controller)


def open_channel(psm: int = 0x1001, peer: int = PEER_CID, options: bytes = b"", number: int = 0,
                 link: int = 0) -> list[str]:
    """Steps that open channel @number of link @link (our end 0x0040 + number, @peer the device's) on a link made
    by linked() or two_links(), as the first channel of its link: we ask (identifier 1), the device accepts, we
    send our Configuration Request (identifier 2), the device sends its own (identifier 0x30, @options in it)
    and accepts ours."""
    cid = FIRST_CID + number
    handle = HANDLE + link
    return [f"open={link},{psm},0",
            sig_rx(sig_connection_response(1, peer, cid), handle=handle),
            sig_rx(sig_configuration_request(0x30, cid, options), handle=handle),
            sig_rx(sig_configuration_response(2, cid), handle=handle)]


def data_rx(cid: int, payload: bytes, handle: int = HANDLE) -> str:
    """An rx= step for a payload on channel @cid in one ACL packet."""
    return rx_acl(acl(handle, l2cap(cid, payload)))


READ_REMOTE_FEATURES = 0x041B
READ_REMOTE_EXTENDED = 0x041C


def remote_extended_features(handle: int, page: int = 1, features: bytes = bytes(8), code: int = 0,
                             maximum: int = 1) -> str:
    """A Read Remote Extended Features Complete event (0x23): Status, Connection_Handle, Page_Number,
    Max_Page_Number, Extended_LMP_Features."""
    return event(0x23, struct.pack("<BHBB", code, handle, page, maximum) + features)


# Pairing and link security: opcodes (Volume 4 Part E, 7) and events (7.7), as the Core Specification numbers them.
LINK_KEY_REQUEST_REPLY = 0x040B
LINK_KEY_REQUEST_NEGATIVE_REPLY = 0x040C
PIN_CODE_REQUEST_REPLY = 0x040D
PIN_CODE_REQUEST_NEGATIVE_REPLY = 0x040E
AUTHENTICATION_REQUESTED = 0x0411
SET_CONNECTION_ENCRYPTION = 0x0413
IO_CAPABILITY_REQUEST_REPLY = 0x042B
USER_CONFIRMATION_REQUEST_REPLY = 0x042C
USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY = 0x042D
USER_PASSKEY_REQUEST_REPLY = 0x042E
USER_PASSKEY_REQUEST_NEGATIVE_REPLY = 0x042F
IO_CAPABILITY_REQUEST_NEGATIVE_REPLY = 0x0434
READ_ENCRYPTION_KEY_SIZE = 0x1408

EVENT_AUTHENTICATION_COMPLETE = 0x06
EVENT_ENCRYPTION_CHANGE = 0x08
EVENT_PIN_CODE_REQUEST = 0x16
EVENT_LINK_KEY_REQUEST = 0x17
EVENT_LINK_KEY_NOTIFICATION = 0x18
EVENT_IO_CAPABILITY_REQUEST = 0x31
EVENT_IO_CAPABILITY_RESPONSE = 0x32
EVENT_USER_CONFIRMATION_REQUEST = 0x33
EVENT_USER_PASSKEY_REQUEST = 0x34
EVENT_SIMPLE_PAIRING_COMPLETE = 0x36
EVENT_USER_PASSKEY_NOTIFICATION = 0x3B
EVENT_REMOTE_HOST_FEATURES = 0x3D

FEATURE_SIMPLE_PAIRING = 51             # Secure Simple Pairing (Controller Support)
COMMAND_READ_ENCRYPTION_KEY_SIZE = 20 * 8 + 4   # Supported_Commands octet 20 bit 4
HOST_FEATURE_SIMPLE_PAIRING = 0         # page 1 bit 0: Secure Simple Pairing (Host Support)

# IO_Capability, Authentication_Requirements and Key_Type values (Volume 4 Part E, 7).
IO_DISPLAY_ONLY, IO_DISPLAY_YES_NO, IO_KEYBOARD_ONLY, IO_NONE = 0, 1, 2, 3
NO_BONDING, DEDICATED_BONDING, GENERAL_BONDING = 0x00, 0x02, 0x04
MITM = 0x01
KEY_COMBINATION, KEY_DEBUG, KEY_UNAUTHENTICATED, KEY_AUTHENTICATED, KEY_CHANGED = 0, 3, 4, 5, 6


def secure_controller(keysize: bool = True) -> Controller:
    """A controller with Secure Simple Pairing (feature 51) and, unless @keysize is False, Read Encryption Key Size
    (Supported_Commands bit 164), so that bring-up writes the simple pairing mode and the mask has the pairing events."""
    controller = Controller()
    controller.features = bits(FEATURE_ROLE_SWITCH, FEATURE_SNIFF, FEATURE_INQUIRY_RSSI, FEATURE_EXTENDED_INQUIRY,
                               FEATURE_SIMPLE_PAIRING, FEATURE_EXTENDED_FEATURES)
    controller.commands = bits(COMMAND_WRITE_DEFAULT_LINK_POLICY, *([COMMAND_READ_ENCRYPTION_KEY_SIZE] if keysize else []),
                               size=64)
    return controller


def link_key_request(device: str) -> str:
    """An rx= step for Link Key Request: BD_ADDR."""
    return event(EVENT_LINK_KEY_REQUEST, address(device))


def pin_code_request(device: str) -> str:
    """An rx= step for PIN Code Request: BD_ADDR."""
    return event(EVENT_PIN_CODE_REQUEST, address(device))


def link_key_notification(device: str, key: bytes, key_type: int) -> str:
    """An rx= step for Link Key Notification: BD_ADDR, Link_Key (16 octets), Key_Type."""
    return event(EVENT_LINK_KEY_NOTIFICATION, address(device) + key + bytes([key_type]))


def io_capability_request(device: str) -> str:
    """An rx= step for IO Capability Request: BD_ADDR."""
    return event(EVENT_IO_CAPABILITY_REQUEST, address(device))


def io_capability_response(device: str, capability: int = IO_NONE, requirements: int = GENERAL_BONDING,
                           oob: int = 0) -> str:
    """An rx= step for IO Capability Response: BD_ADDR, IO_Capability, OOB_Data_Present,
    Authentication_Requirements."""
    return event(EVENT_IO_CAPABILITY_RESPONSE, address(device) + bytes([capability, oob, requirements]))


def user_confirmation_request(device: str, number: int = 123456) -> str:
    """An rx= step for User Confirmation Request: BD_ADDR, Numeric_Value (4 octets)."""
    return event(EVENT_USER_CONFIRMATION_REQUEST, address(device) + struct.pack("<I", number))


def user_passkey_request(device: str) -> str:
    """An rx= step for User Passkey Request: BD_ADDR."""
    return event(EVENT_USER_PASSKEY_REQUEST, address(device))


def user_passkey_notification(device: str, passkey: int = 654321) -> str:
    """An rx= step for User Passkey Notification: BD_ADDR, Passkey (4 octets)."""
    return event(EVENT_USER_PASSKEY_NOTIFICATION, address(device) + struct.pack("<I", passkey))


def simple_pairing_complete(device: str, code: int = 0) -> str:
    """An rx= step for Simple Pairing Complete: Status, BD_ADDR."""
    return event(EVENT_SIMPLE_PAIRING_COMPLETE, bytes([code]) + address(device))


def authentication_complete(handle: int, code: int = 0) -> str:
    """An rx= step for Authentication Complete: Status, Connection_Handle."""
    return event(EVENT_AUTHENTICATION_COMPLETE, struct.pack("<BH", code, handle))


def encryption_change(handle: int, enabled: int = 1, code: int = 0) -> str:
    """An rx= step for Encryption Change: Status, Connection_Handle, Encryption_Enabled."""
    return event(EVENT_ENCRYPTION_CHANGE, struct.pack("<BHB", code, handle, enabled))


def remote_host_features(device: str, features: bytes) -> str:
    """An rx= step for Remote Host Supported Features Notification: BD_ADDR, Host_Supported_Features (8 octets)."""
    return event(EVENT_REMOTE_HOST_FEATURES, address(device) + features)


# SDP data elements and PDUs (Volume 3 Part B, 3 and 4): all numbers big-endian.
SDP_NIL, SDP_UNSIGNED, SDP_SIGNED, SDP_UUID, SDP_TEXT, SDP_BOOLEAN, SDP_SEQUENCE, SDP_ALTERNATIVE, SDP_URL = range(9)
SDP_ERROR_RESPONSE = 0x01
SDP_SEARCH_ATTRIBUTE_REQUEST = 0x06
SDP_SEARCH_ATTRIBUTE_RESPONSE = 0x07
SDP_PSM = 0x0001
SDP_SIZE_INDEX = {1: 0, 2: 1, 4: 2, 8: 3, 16: 4}    # the fixed sizes' size indices


def element(kind: int, value: bytes, size_index: int | None = None) -> bytes:
    """A data element of type @kind: the header octet (type in the top five bits, size index in the low three),
    the size when the index says it follows, the value. Without @size_index the smallest form is used: a fixed
    size where there is one, else the size in 1, 2 or 4 octets."""
    if size_index is None:
        if len(value) in SDP_SIZE_INDEX and kind in (SDP_UNSIGNED, SDP_SIGNED, SDP_UUID, SDP_BOOLEAN):
            size_index = SDP_SIZE_INDEX[len(value)]
        else:
            size_index = 5 if len(value) < 0x100 else 6 if len(value) < 0x10000 else 7
    size = {5: ">B", 6: ">H", 7: ">I"}
    return bytes([kind << 3 | size_index]) + (struct.pack(size[size_index], len(value)) if size_index in size else b"") + value


def nil() -> bytes:
    """The nil element: one octet, no value."""
    return bytes([SDP_NIL << 3])


def u8(value: int) -> bytes:
    return element(SDP_UNSIGNED, struct.pack(">B", value))


def u16(value: int) -> bytes:
    return element(SDP_UNSIGNED, struct.pack(">H", value))


def u32(value: int) -> bytes:
    return element(SDP_UNSIGNED, struct.pack(">I", value))


def u64(value: int) -> bytes:
    return element(SDP_UNSIGNED, struct.pack(">Q", value))


def s8(value: int) -> bytes:
    return element(SDP_SIGNED, struct.pack(">b", value))


def s16(value: int) -> bytes:
    return element(SDP_SIGNED, struct.pack(">h", value))


def s32(value: int) -> bytes:
    return element(SDP_SIGNED, struct.pack(">i", value))


def uuid16(value: int) -> bytes:
    return element(SDP_UUID, struct.pack(">H", value))


def uuid32(value: int) -> bytes:
    return element(SDP_UUID, struct.pack(">I", value))


def uuid128(value: int) -> bytes:
    """A 128-bit UUID made from the 16-bit @value and the Bluetooth Base UUID."""
    return element(SDP_UUID, struct.pack(">I", value) + bytes.fromhex("00001000800000805F9B34FB"))


def text(value: str, size_index: int | None = None) -> bytes:
    return element(SDP_TEXT, value.encode(), size_index)


def url(value: str) -> bytes:
    return element(SDP_URL, value.encode())


def boolean(value: bool) -> bytes:
    return element(SDP_BOOLEAN, bytes([int(value)]))


def seq(*items: bytes, size_index: int | None = None) -> bytes:
    """A data element sequence of @items."""
    return element(SDP_SEQUENCE, b"".join(items), size_index)


def alt(*items: bytes) -> bytes:
    """A data element alternative of @items."""
    return element(SDP_ALTERNATIVE, b"".join(items))


def attributes(*pairs: tuple[int, bytes]) -> bytes:
    """One record's attribute list: a sequence of attribute ID (16-bit unsigned) and value in turn."""
    return seq(*(u16(identifier) + value for identifier, value in pairs))


def sdp_pdu(pdu: int, transaction: int, parameters: bytes, length: int | None = None) -> bytes:
    """An SDP PDU: PDU ID, TransactionID, ParameterLength (@length when it is to be wrong), the parameters."""
    return struct.pack(">BHH", pdu, transaction, len(parameters) if length is None else length) + parameters


def sdp_request(transaction: int, uuid: int, continuation: bytes = b"") -> bytes:
    """What the client sends: Service Search Attribute Request for the 16-bit @uuid, every attribute (the range
    0x0000-0xFFFF as one 32-bit element), any number of octets back, and the continuation state (length octet and
    octets)."""
    parameters = (seq(uuid16(uuid)) + struct.pack(">H", 0xFFFF) + seq(u32(0x0000FFFF))
                  + bytes([len(continuation)]) + continuation)
    return sdp_pdu(SDP_SEARCH_ATTRIBUTE_REQUEST, transaction, parameters)


def sdp_response(transaction: int, data: bytes, continuation: bytes = b"", count: int | None = None,
                 length: int | None = None, trailing: bytes = b"", state_length: int | None = None) -> bytes:
    """A Service Search Attribute Response: AttributeListsByteCount (@count when it is to be wrong), the octets,
    the continuation state (@state_length when its length octet is to be wrong), @trailing octets after it, the
    header's ParameterLength (@length when it is to be wrong)."""
    parameters = (struct.pack(">H", len(data) if count is None else count) + data
                  + bytes([len(continuation) if state_length is None else state_length]) + continuation + trailing)
    return sdp_pdu(SDP_SEARCH_ATTRIBUTE_RESPONSE, transaction, parameters, length)


def sdp_error(transaction: int, code: int = 0x0003) -> bytes:
    """An SDP_ErrorResponse."""
    return sdp_pdu(SDP_ERROR_RESPONSE, transaction, struct.pack(">H", code))


# LE: the controller's side (Volume 4 Part E, 7.7.65 and 7.8).
FEATURE_LE = 38
WRITE_LE_HOST_SUPPORT = 0x0C6D
LE_SET_EVENT_MASK = 0x2001
LE_READ_BUFFER_SIZE = 0x2002
LE_SET_SCAN_PARAMETERS = 0x200B
LE_SET_SCAN_ENABLE = 0x200C
LE_CREATE_CONNECTION = 0x200D
LE_CREATE_CONNECTION_CANCEL = 0x200E
LE_CONNECTION_UPDATE = 0x2013
LE_RAND = 0x2018
LE_ENABLE_ENCRYPTION = 0x2019
LE_LONG_TERM_KEY_NEGATIVE_REPLY = 0x201B

EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE = 0x30
EVENT_LE_META = 0x3E
LE_CONNECTION_COMPLETE = 0x01
LE_ADVERTISING_REPORT = 0x02
LE_LONG_TERM_KEY_REQUEST = 0x05

CLASSIC, LE_PUBLIC, LE_RANDOM = 0, 1, 2     # enum CoreAddressKind
ADV_IND, ADV_DIRECT_IND, ADV_SCAN_IND, ADV_NONCONN_IND, SCAN_RSP = range(5)
DATA_FLAGS = 0x01
DATA_APPEARANCE = 0x19
GENERAL_DISCOVERABLE = b"\x06"              # Flags: LE General Discoverable Mode, BR/EDR Not Supported
LE_HANDLE = 0x0040                          # the connection handle the LE builders use
ATTRIBUTE_CID, LE_SIGNALLING_CID, SECURITY_CID = 0x0004, 0x0005, 0x0006

SCAN_INTERVAL, SCAN_WINDOW = 0x0060, 0x0030             # CORE_LE_SCAN_INTERVAL, CORE_LE_SCAN_WINDOW
WAIT_SCAN_INTERVAL, WAIT_SCAN_WINDOW = 0x00A0, 0x0012   # CORE_LE_WAIT_SCAN_INTERVAL, CORE_LE_WAIT_SCAN_WINDOW
INTERVAL_MINIMUM, INTERVAL_MAXIMUM, SUPERVISION = 0x0018, 0x0028, 0x01F4    # of a connection the core makes


class LeController(Controller):
    """A dual-mode controller: the default one with LE, and LE data buffers of its own."""

    def __init__(self):
        super().__init__()
        self.features = bits(FEATURE_ROLE_SWITCH, FEATURE_SNIFF, FEATURE_INQUIRY_RSSI, FEATURE_LE,
                             FEATURE_EXTENDED_INQUIRY, FEATURE_EXTENDED_FEATURES)
        self.le_length = 251
        self.le_packets = 4
        self.scan_status = 0            # what LE Set Scan Enable is answered with
        self.initiate_status = 0        # and LE Create Connection
        self.encryption_status = 0      # and LE Enable Encryption

    def returned(self) -> dict[int, bytes]:
        found = super().returned()
        added = {WRITE_LE_HOST_SUPPORT: b"\0", LE_SET_EVENT_MASK: b"\0",
                 LE_READ_BUFFER_SIZE: struct.pack("<BHB", 0, self.le_length, self.le_packets)}
        for opcode, code in self.failing.items():
            added[opcode] = bytes([code])
        return {**found, **added}

    def running(self) -> list[str]:
        """Brought up, and answering the scan and connection commands with success."""
        return [*super().running(), f"reply={LE_SET_SCAN_PARAMETERS:04x}:00",
                f"reply={LE_SET_SCAN_ENABLE:04x}:{self.scan_status:02x}",
                f"status={LE_CREATE_CONNECTION:04x}:{self.initiate_status:02x}", f"reply={LE_CREATE_CONNECTION_CANCEL:04x}:00",
                f"status={LE_CONNECTION_UPDATE:04x}:00", f"status={LE_ENABLE_ENCRYPTION:04x}:{self.encryption_status:02x}", f"status={DISCONNECT:04x}:00", "status=0401:00"]


def le_meta(subevent: int, parameters: bytes) -> str:
    """An rx= step for an LE Meta event: Subevent_Code, then the subevent's parameters."""
    return event(EVENT_LE_META, bytes([subevent]) + parameters)


def advertising(device: str, data: bytes = b"", kind: int = LE_PUBLIC, event_type: int = ADV_IND, rssi: int = -60,
                count: int = 1) -> str:
    """An rx= step for LE Advertising Report with @count copies of one report: Event_Type, Address_Type,
    Address, Data_Length, Data, RSSI. @kind is the enum CoreAddressKind of the address."""
    report = bytes([event_type, kind - LE_PUBLIC]) + address(device) + bytes([len(data)]) + data + struct.pack("<b", rssi)
    return le_meta(LE_ADVERTISING_REPORT, bytes([count]) + report * count)


def le_connection_complete(device: str, handle: int = LE_HANDLE, kind: int = LE_PUBLIC, code: int = 0,
                           role: int = 0) -> str:
    """An rx= step for LE Connection Complete: Status, Connection_Handle, Role (0 central), Peer_Address_Type,
    Peer_Address, Connection_Interval, Peripheral_Latency, Supervision_Timeout, Central_Clock_Accuracy."""
    return le_meta(LE_CONNECTION_COMPLETE, struct.pack("<BHBB", code, handle, role, kind - LE_PUBLIC) +
                   address(device) + struct.pack("<HHHB", INTERVAL_MINIMUM, 0, SUPERVISION, 0))


def scan_parameters(active: bool) -> dict[str, str]:
    """The LE Set Scan Parameters command the core sends: type, interval, window, own address public, no filter.
    The passive scan, which waits for paired devices, is the sparse one."""
    interval, window = (SCAN_INTERVAL, SCAN_WINDOW) if active else (WAIT_SCAN_INTERVAL, WAIT_SCAN_WINDOW)
    return packet(command(LE_SET_SCAN_PARAMETERS, struct.pack("<BHHBB", int(active), interval, window, 0, 0)))


def scan_enable(on: bool) -> dict[str, str]:
    """The LE Set Scan Enable command the core sends: duplicates are filtered while it scans."""
    return packet(command(LE_SET_SCAN_ENABLE, bytes([int(on), int(on)])))


def le_create_connection(device: str, kind: int = LE_PUBLIC) -> dict[str, str]:
    """The LE Create Connection command the core sends to @device."""
    return packet(command(LE_CREATE_CONNECTION,
                          struct.pack("<HHBB", SCAN_INTERVAL, SCAN_WINDOW, 0, kind - LE_PUBLIC) + address(device) +
                          struct.pack("<BHHHHHH", 0, INTERVAL_MINIMUM, INTERVAL_MAXIMUM, 0, SUPERVISION, 0, 0)))


def le_linked(*steps: str, controller: Controller | None = None, device: str = DEVICE, kind: int = LE_PUBLIC,
              handle: int = LE_HANDLE) -> list[str]:
    """A running LE controller with a link up to @device (link 0), then @steps."""
    controller = controller or LeController()
    return [*controller.running(), f"connect={device},{kind}", "auto", advertising(device, kind=kind), "auto",
            le_connection_complete(device, handle, kind), "auto", *steps]


def le_rx(cid: int, payload: bytes, handle: int = LE_HANDLE) -> str:
    """An rx= step for one PDU on a fixed channel of an LE link."""
    return rx_acl(acl(handle, l2cap(cid, payload)))


def le_out(cid: int, payload: bytes, handle: int = LE_HANDLE) -> dict[str, str]:
    """What the core sends for one PDU on a fixed channel of an LE link: one ACL packet, marked as a first,
    non-flushable fragment."""
    return packet(acl(handle, l2cap(cid, payload), boundary=0))
