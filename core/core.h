/* SPDX-License-Identifier: MPL-2.0 */
/*
 * core.h - the core of the stack, as the platform sees it.
 *
 * One core runs one controller. It makes no operating-system calls: the
 * platform gives it packets (core_receive()), time (core_run()) and its
 * memory (core_size(), core_init()), and takes packets (struct CoreOps) and
 * events (core_event()) from it. One context runs a core; nothing here
 * locks.
 *
 * The platform's loop:
 *
 *     core_time() with the time, after every wait
 *     core_receive() for each packet from the transport, and the clients' calls
 *     core_run() with the time
 *     core_event() until it returns FALSE
 *     wait for a packet, a client or core_wait() milliseconds
 *
 * The core has no clock of its own: what it times, it times from the last
 * time it was told. So it is told the time first after a wait, before
 * anything else is given to it; core_run() then fires what has expired,
 * after the packets that may have answered it.
 *
 * The core answers the devices that ask for its services (its SDP server)
 * from the records the platform publishes with core_sdp_publish(). They
 * are the controller's while it runs: a core that stops, or is brought up
 * again after a failure, has none. The platform publishes its records
 * again after every CORE_EVENT_STATE that says CORE_STATE_RUNNING, and
 * forgets the numbers it was given before.
 */

#ifndef HARALD_CORE_H
#define HARALD_CORE_H

#include <exec/types.h>

#include "core/limits.h"

struct Core;

#define CORE_ADDRESS_SIZE 6u  /* a device address */
#define CORE_CLASS_SIZE 3u    /* a class of device */
#define CORE_FEATURES_SIZE 8u /* one page of features */
#define CORE_FEATURE_PAGES 2u /* the feature pages kept */
#define CORE_WAIT_FOREVER 0xFFFFFFFFu /* core_wait(): nothing is timed */
#define CORE_KEY_SIZE 16u      /* a link key, a long-term key, an identity resolving key */
#define CORE_RANDOM_SIZE 8u    /* the random number that names an LE long-term key */
#define CORE_UUID_SIZE 16u     /* a UUID, most significant octet first */
#define CORE_PIN_SIZE 16u      /* the longest PIN code */

/* A device address, least significant octet first as HCI carries it. */
struct CoreAddress
{
    UBYTE octets[CORE_ADDRESS_SIZE]; /* the address */
};

/* What kind of address a device is known by. */
enum CoreAddressKind : UBYTE
{
    CORE_ADDRESS_CLASSIC,   /* a BR/EDR device */
    CORE_ADDRESS_LE_PUBLIC, /* an LE device with a public address */
    CORE_ADDRESS_LE_RANDOM, /* an LE device with a random address */
};

/* What core_discover() looks for. */
enum CoreDiscover : UBYTE
{
    CORE_DISCOVER_CLASSIC = 1u << 0, /* BR/EDR devices: an inquiry, then names */
    CORE_DISCOVER_LE = 1u << 1,      /* LE devices that advertise as discoverable */
};

/* What the controller is attached through. */
enum CoreBus : UBYTE
{
    CORE_BUS_USB = 1,     /* identified by the USB numbers */
    CORE_BUS_UART = 2,    /* taken for a Broadcom chip until its version is read */
    CORE_BUS_VIRTUAL = 3, /* a test controller */
};

/* What the transport can do with the line to the controller. */
enum CoreLineFlag : UBYTE
{
    CORE_LINE_BAUD = 1u << 0,  /* it can change the line's speed */
    CORE_LINE_POWER = 1u << 1, /* it can switch the controller off and on */
};

#define CORE_LINE_DEFAULT_BAUD 115200u /* the speed a UART controller starts at after power-up */

/* Who the transport says the controller is. */
struct CoreIdentity
{
    UBYTE bus;                        /* enum CoreBus */
    UBYTE line;                       /* enum CoreLineFlag */
    UWORD usbVendor;                  /* USB idVendor, 0 on other buses */
    UWORD usbProduct;                 /* USB idProduct */
    UWORD usbRelease;                 /* USB bcdDevice */
    ULONG maxBaud;                    /* the fastest line speed the board takes, 0 where there is no line */
    BOOL  addressValid;               /* the platform has an address for the controller */
    UBYTE address[CORE_ADDRESS_SIZE]; /* that address, least significant octet first */
};

/* What CORE_EVENT_LINE_WANTED asks of the transport; core_line() copies it out. */
struct CoreLine
{
    ULONG baud;       /* the line's speed from now on, hardware flow control on */
    BOOL  powerCycle; /* first switch the controller off and on again */
};

/* What the core calls down. */
struct CoreOps
{
    /* Hand one packet, type octet first, to the transport. FALSE: it has
     * no room; the core tries again after core_writable(). */
    BOOL (*send)(APTR context, const UBYTE *packet, ULONG length);
};

/* A controller's state. */
enum CoreState : UBYTE
{
    CORE_STATE_DOWN,     /* not started, or stopped */
    CORE_STATE_STARTING, /* bring-up runs */
    CORE_STATE_RUNNING,  /* usable; see the degraded flags */
    CORE_STATE_FAILED,   /* bring-up was given up */
    CORE_STATE_STOPPING, /* core_stop() resets the controller; DOWN follows */
};

/* Why a running controller is not what it should be. */
enum CoreDegraded : UBYTE
{
    CORE_DEGRADED_FIRMWARE = 1u << 0, /* it runs its ROM code: the firmware file is missing or unfit */
    CORE_DEGRADED_ADDRESS = 1u << 1,  /* it reports no address of its own */
};

/* Results of the calls that ask for something. */
enum CoreResult : LONG
{
    CORE_OK = 0,             /* under way; events follow */
    CORE_ERROR_NOT_RUNNING,  /* the controller is not running */
    CORE_ERROR_BUSY,         /* this is already under way */
    CORE_ERROR_FULL,         /* a pool or queue is full */
    CORE_ERROR_UNKNOWN,      /* no such device, link or channel */
    CORE_ERROR_ARGUMENT,     /* an argument is not usable */
};

/* What happened. @subject and @status depend on the kind. */
enum CoreEventKind : UBYTE
{
    CORE_EVENT_STATE,           /* the state changed; status = enum CoreState */
    CORE_EVENT_FIRMWARE_WANTED, /* answer with core_firmware(); the file is core_firmware_name() */
    CORE_EVENT_FIRMWARE_DONE,   /* every file given may be freed */
    CORE_EVENT_DEVICE_FOUND,    /* discovery found a device; subject = its index */
    CORE_EVENT_DEVICE_CHANGED,  /* more is known about it; subject = its index */
    CORE_EVENT_DISCOVERY_DONE,  /* discovery ended; status = an HCI status, 0 when it ran its course */
    CORE_EVENT_LINK_UP,         /* a connection is up; subject = its link number */
    CORE_EVENT_LINK_DOWN,       /* it went down or never came up; subject = its link number, status = the HCI reason */
    CORE_EVENT_LINK_CHANGED,    /* a link's encryption changed; subject = its link number */
    CORE_EVENT_PAIRING_QUESTION, /* the user is asked, or a question is withdrawn; subject = the link, status = enum CoreQuestionKind */
    CORE_EVENT_PAIRED,          /* a pairing ended; subject = the link, status = an HCI status, 0 when it succeeded */
    CORE_EVENT_BOND_CHANGED,    /* a link key was made or removed: core_bond() has it; subject = its slot */
    CORE_EVENT_CHANNEL_OPEN,    /* a channel is open, both ways configured; subject = its number */
    CORE_EVENT_CHANNEL_CLOSED,  /* it closed or never opened; subject = its number, status = enum CoreChannelReason */
    CORE_EVENT_CHANNEL_DATA,    /* a payload waits in it; subject = its number */
    CORE_EVENT_CHANNEL_WRITABLE, /* core_channel_send() was refused for lack of room; there is room now; subject = its number */
    CORE_EVENT_SDP_DONE,        /* a service search ended; subject = the link, status = enum CoreSdpStatus */
    CORE_EVENT_GATT_DONE,       /* a core_gatt_request() ended; subject = the link, status = enum CoreGattStatus */
    CORE_EVENT_GATT_VALUE,      /* a notification or indication waits; subject = the link */
    CORE_EVENT_LINE_WANTED,     /* change the line as core_line() says, then answer with core_line_done() */
};

/* One event. */
struct CoreEvent
{
    UBYTE kind;    /* enum CoreEventKind */
    UBYTE status;  /* by kind */
    UWORD subject; /* by kind */
};

/* What is known about the controller; core_info() copies it out. */
struct CoreInfo
{
    UBYTE              state;                                             /* enum CoreState */
    UBYTE              degraded;                                          /* enum CoreDegraded flags */
    UBYTE              hciVersion;                                        /* HCI_Version */
    UBYTE              lmpVersion;                                        /* LMP_Version */
    UWORD              hciRevision;                                       /* HCI_Subversion */
    UWORD              lmpSubversion;                                     /* LMP_Subversion */
    UWORD              manufacturer;                                      /* Company_Identifier */
    UWORD              aclLength;                                         /* the largest ACL data packet it takes */
    UWORD              aclPackets;                                        /* how many it buffers */
    struct CoreAddress address;                                           /* its address */
    UBYTE              features[CORE_FEATURE_PAGES][CORE_FEATURES_SIZE];  /* LMP features, pages 0 and 1 */
    const char        *setup;                                             /* the setup module chosen, NULL when none */
    BOOL               le;                                                /* it does LE */
};

/* Flags of a discovered device. */
enum CoreDeviceFlag : UBYTE
{
    CORE_DEVICE_RSSI = 1u << 0,          /* rssi is valid */
    CORE_DEVICE_NAME = 1u << 1,          /* name holds something */
    CORE_DEVICE_NAME_COMPLETE = 1u << 2, /* and it is the whole name */
    CORE_DEVICE_EXTENDED = 1u << 3,      /* it sent an extended inquiry response */
    CORE_DEVICE_APPEARANCE = 1u << 4,    /* appearance is valid */
};

/* A device discovery found; core_device() copies it out. */
struct CoreDevice
{
    struct CoreAddress address;                        /* its address */
    UBYTE              classOfDevice[CORE_CLASS_SIZE]; /* its class, least significant octet first */
    UBYTE              flags;                          /* enum CoreDeviceFlag */
    BYTE               rssi;                           /* signal strength in dBm */
    UBYTE              pageScanRepetition;             /* for paging it */
    UWORD              clockOffset;                    /* for paging it */
    char               name[CORE_NAME_SIZE];           /* its name in UTF-8, "" when unknown */
    UBYTE              kind;                           /* enum CoreAddressKind */
    UWORD              appearance;                     /* LE: what it says it is (Assigned Numbers) */
};

/* A connection's state. */
enum CoreLinkState : UBYTE
{
    CORE_LINK_FREE,          /* the slot is unused */
    CORE_LINK_CONNECTING,    /* we page the device, or wait for an LE device to advertise and then connect */
    CORE_LINK_ACCEPTING,     /* the device pages us and we accepted */
    CORE_LINK_UP,            /* connected */
    CORE_LINK_DISCONNECTING, /* we asked for it to end */
};

/* A connection; core_link() copies it out. */
struct CoreLink
{
    struct CoreAddress address;  /* the device */
    UWORD              handle;   /* the connection handle while up */
    UBYTE              state;    /* enum CoreLinkState */
    BOOL               incoming; /* the device connected to us */
    BOOL               authenticated; /* the device proved it has the link key */
    BOOL               encrypted; /* the link is encrypted */
    UBYTE              keyType;  /* the link key's HCI Key_Type, while authenticated */
    UBYTE              kind;     /* enum CoreAddressKind of the address */
    BOOL               measured; /* rssi is valid: core_link_measure() has an answer */
    BYTE               rssi;     /* the signal as the controller gives it: dBm on an LE link; on a BR/EDR link dB
                                    above or below the range the controller aims for, 0 within it */
};

/* What a channel needs of its link before it carries data. */
enum CoreSecurity : UBYTE
{
    CORE_SECURITY_NONE,   /* nothing: service discovery only */
    CORE_SECURITY_LOW,    /* encryption when the device can pair simply; no pairing forced on an old device */
    CORE_SECURITY_MEDIUM, /* authentication and encryption */
    CORE_SECURITY_HIGH,   /* and a key that is proof against a man in the middle */
};

/* Why a channel closed. */
enum CoreChannelReason : UBYTE
{
    CORE_CHANNEL_CLOSED_LOCAL,   /* core_channel_close() */
    CORE_CHANNEL_CLOSED_REMOTE,  /* the device closed it */
    CORE_CHANNEL_REFUSED,        /* the device has no such service, or refused the channel */
    CORE_CHANNEL_SECURITY,       /* the link's security could not be raised, or the device demanded more */
    CORE_CHANNEL_CONFIGURATION,  /* the two sides could not agree on the channel's parameters */
    CORE_CHANNEL_TIMEOUT,        /* the device did not answer */
    CORE_CHANNEL_LINK_LOST,      /* the connection went down */
};

/* A channel's state. */
enum CoreChannelState : UBYTE
{
    CORE_CHANNEL_FREE,    /* the slot is unused */
    CORE_CHANNEL_OPENING, /* being set up */
    CORE_CHANNEL_OPEN,    /* carries data */
    CORE_CHANNEL_CLOSING, /* a Disconnection Request is under way */
};

/* A channel; core_channel() copies it out. */
struct CoreChannel
{
    UWORD psm;      /* the protocol or service it carries */
    UWORD mtu;      /* the largest payload core_channel_send() takes */
    UBYTE link;     /* its link's number */
    UBYTE state;    /* enum CoreChannelState */
    BOOL  incoming; /* the device opened it */
};

/* How a service search ended. */
enum CoreSdpStatus : UBYTE
{
    CORE_SDP_OK,        /* core_sdp_result() has what the device answered */
    CORE_SDP_CHANNEL,   /* the channel to the device's service database did not open, or was lost */
    CORE_SDP_ERROR,     /* the device answered with an error */
    CORE_SDP_MALFORMED, /* the device's answer does not hold together */
    CORE_SDP_TIMEOUT,   /* the device did not answer */
    CORE_SDP_TOO_LARGE, /* the answer is larger than the core keeps */
};

/* Flags of a bond. */
enum CoreBondFlag : UBYTE
{
    CORE_BOND_IDENTITY = 1u << 0,      /* LE: identity is valid, the device uses resolvable private addresses */
    CORE_BOND_AUTHENTICATED = 1u << 1, /* LE: the key is proof against a man in the middle */
    CORE_BOND_RECONNECT = 1u << 2,     /* LE: connect when the device advertises; core_bond_reconnect() sets it */
    CORE_BOND_REFUSED = 1u << 3,       /* the device refused the key: it has to be forgotten and paired again */
};

/*
 * A device's keys, as the bond store keeps them. A BR/EDR device has a link
 * key. An LE device has the long-term key it gave us, named by a random
 * number and a diversifier, and when it uses private addresses the key that
 * resolves them; its address here is its identity address.
 */
struct CoreBond
{
    struct CoreAddress address;                  /* the device */
    UBYTE              key[CORE_KEY_SIZE];       /* the link key, or the LE long-term key */
    UBYTE              keyType;                  /* BR/EDR: its HCI Key_Type */
    UBYTE              pinLength;                /* BR/EDR, for a key from a PIN: the PIN's length */
    UBYTE              kind;                     /* enum CoreAddressKind */
    UBYTE              flags;                    /* enum CoreBondFlag */
    UBYTE              keySize;                  /* LE: the encryption key's size in octets */
    UWORD              diversifier;              /* LE: the long-term key's Encrypted Diversifier */
    UBYTE              random[CORE_RANDOM_SIZE]; /* LE: its Random Number, as HCI carries it */
    UBYTE              identity[CORE_KEY_SIZE];  /* LE: the identity resolving key, as the device sent it */
};

/* What a core_gatt_request() does. */
enum CoreGattKind : UBYTE
{
    CORE_GATT_SERVICES,        /* find primary services: all, or those with a UUID; result: struct CoreGattService each */
    CORE_GATT_CHARACTERISTICS, /* find the characteristics in a handle range; result: struct CoreGattCharacteristic each */
    CORE_GATT_DESCRIPTORS,     /* find the descriptors in a handle range; result: struct CoreGattDescriptor each */
    CORE_GATT_READ,            /* read an attribute's value, a long one in parts; result: the value */
    CORE_GATT_WRITE,           /* write a value and wait for the device's answer */
    CORE_GATT_COMMAND,         /* write a value without an answer; ends when it is queued */
};

/* A request to a device's attribute server. */
struct CoreGattRequest
{
    UBYTE        kind;                 /* enum CoreGattKind */
    BOOL         filtered;             /* CORE_GATT_SERVICES: only those with uuid */
    UWORD        first;                /* the first handle of the range, or the attribute's handle */
    UWORD        last;                 /* the last handle of the range */
    UBYTE        uuid[CORE_UUID_SIZE]; /* CORE_GATT_SERVICES when filtered: the service */
    const UBYTE *data;                 /* a write: the value; copied by the call */
    ULONG        length;               /* its length in octets */
};

/* How a request ended. */
enum CoreGattStatus : UBYTE
{
    CORE_GATT_OK,        /* core_gatt_result() has what the device answered */
    CORE_GATT_ERROR,     /* the device answered with an error: core_gatt_error() */
    CORE_GATT_MALFORMED, /* the device's answer does not hold together */
    CORE_GATT_TIMEOUT,   /* the device did not answer; the connection is ended */
    CORE_GATT_TOO_LARGE, /* the answer is larger than the core keeps */
    CORE_GATT_LINK_LOST, /* the connection went down */
};

/* A primary service of a device. */
struct CoreGattService
{
    UWORD first;                /* its first attribute handle */
    UWORD last;                 /* its last */
    UBYTE uuid[CORE_UUID_SIZE]; /* what it is */
};

/* Properties of a characteristic (Volume 3 Part G, 3.3.1.1). */
enum CoreGattProperty : UBYTE
{
    CORE_GATT_BROADCAST = 1u << 0,     /* its value may be broadcast */
    CORE_GATT_READABLE = 1u << 1,      /* it can be read */
    CORE_GATT_COMMANDABLE = 1u << 2,   /* it can be written without an answer */
    CORE_GATT_WRITABLE = 1u << 3,      /* it can be written */
    CORE_GATT_NOTIFIES = 1u << 4,      /* it can notify */
    CORE_GATT_INDICATES = 1u << 5,     /* it can indicate */
    CORE_GATT_SIGNED = 1u << 6,        /* it takes signed writes */
    CORE_GATT_EXTENDED = 1u << 7,      /* more properties are in a descriptor */
};

/* A characteristic of a service. */
struct CoreGattCharacteristic
{
    UWORD handle;               /* its declaration's handle */
    UWORD value;                /* its value's handle */
    UBYTE properties;           /* enum CoreGattProperty flags */
    UBYTE reserved;             /* 0 */
    UBYTE uuid[CORE_UUID_SIZE]; /* what it is */
};

/* A descriptor of a characteristic, or any attribute found by its handle. */
struct CoreGattDescriptor
{
    UWORD handle;               /* its handle */
    UBYTE uuid[CORE_UUID_SIZE]; /* what it is */
};

/* What the user is asked during a pairing. */
enum CoreQuestionKind : UBYTE
{
    CORE_QUESTION_NONE,    /* nothing: a question shown before is withdrawn */
    CORE_QUESTION_CONSENT, /* pair with this device? yes or no */
    CORE_QUESTION_CONFIRM, /* does the device show this number? yes or no */
    CORE_QUESTION_PASSKEY, /* type the number the device shows */
    CORE_QUESTION_PIN,     /* type the device's PIN code */
    CORE_QUESTION_SHOW,    /* no answer: the user types this number on the device */
};

/* A pairing question; core_question() copies it out. */
struct CoreQuestion
{
    UBYTE kind;   /* enum CoreQuestionKind */
    ULONG number; /* the number to compare or to show */
};

ULONG core_size(void);
void core_init(struct Core *core, const struct CoreOps *ops, APTR context, const struct CoreIdentity *identity,
               ULONG now);
void core_start(struct Core *core);
void core_stop(struct Core *core);
void core_receive(struct Core *core, const UBYTE *packet, ULONG length);
void core_time(struct Core *core, ULONG now);
void core_run(struct Core *core, ULONG now);
ULONG core_wait(const struct Core *core);
void core_writable(struct Core *core);
BOOL core_event(struct Core *core, struct CoreEvent *event);

const char *core_firmware_name(const struct Core *core);
void core_firmware(struct Core *core, const UBYTE *data, ULONG length);
void core_line(const struct Core *core, struct CoreLine *line);
void core_line_done(struct Core *core, BOOL done);

void core_info(const struct Core *core, struct CoreInfo *info);
void core_set_name(struct Core *core, const char *name);
void core_set_class(struct Core *core, ULONG classOfDevice);
void core_set_scan(struct Core *core, BOOL connectable, BOOL discoverable);

LONG core_discover(struct Core *core, UBYTE kinds);
LONG core_discover_stop(struct Core *core);
BOOL core_device(const struct Core *core, ULONG index, struct CoreDevice *device);

LONG core_connect(struct Core *core, const struct CoreAddress *address, UBYTE kind);
LONG core_link_hold(struct Core *core, ULONG number, BOOL held);
LONG core_disconnect(struct Core *core, ULONG number);
LONG core_link_measure(struct Core *core, ULONG link);
BOOL core_link(const struct Core *core, ULONG number, struct CoreLink *info);

LONG core_bond_add(struct Core *core, const struct CoreBond *bond);
LONG core_bond_remove(struct Core *core, const struct CoreAddress *address, UBYTE kind);
LONG core_bond_reconnect(struct Core *core, const struct CoreAddress *address, UBYTE kind, BOOL wanted);
BOOL core_bond_authenticated(const struct CoreBond *bond);
BOOL core_bond(const struct Core *core, ULONG slot, struct CoreBond *bond);
void core_set_agent(struct Core *core, BOOL present);
LONG core_pair(struct Core *core, ULONG link);
BOOL core_question(const struct Core *core, ULONG link, struct CoreQuestion *question);
LONG core_answer(struct Core *core, ULONG link, BOOL accept, ULONG number, const char *pin);

LONG core_sdp_search(struct Core *core, ULONG link, UWORD uuid);
ULONG core_sdp_result(const struct Core *core, const UBYTE **data);
BOOL core_sdp_valid(const UBYTE *record, ULONG length);
LONG core_sdp_publish(struct Core *core, const UBYTE *record, ULONG length);
LONG core_sdp_withdraw(struct Core *core, ULONG record);

LONG core_listen(struct Core *core, UWORD psm, UBYTE security);
LONG core_unlisten(struct Core *core, UWORD psm);
LONG core_channel_open(struct Core *core, ULONG link, UWORD psm, UBYTE security);
LONG core_channel_send(struct Core *core, ULONG number, const UBYTE *data, ULONG length);
ULONG core_channel_receive(struct Core *core, ULONG number, UBYTE *data, ULONG size);
LONG core_channel_close(struct Core *core, ULONG number);
BOOL core_channel(const struct Core *core, ULONG number, struct CoreChannel *info);

LONG core_gatt_request(struct Core *core, ULONG link, const struct CoreGattRequest *request);
ULONG core_gatt_result(const struct Core *core, ULONG link, const UBYTE **data);
UBYTE core_gatt_error(const struct Core *core, ULONG link);
ULONG core_gatt_receive(struct Core *core, ULONG link, UWORD *handle, UBYTE *data, ULONG size);

#endif /* HARALD_CORE_H */
