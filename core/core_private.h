/* SPDX-License-Identifier: MPL-2.0 */
/*
 * core_private.h - the core's state and what its parts share.
 *
 * All state hangs off struct Core. The parts: core.c (the platform's entry
 * points, event dispatch), command.c (the HCI command queue), bringup.c
 * (controller bring-up), setup_*.c (per-chipset setup), discovery.c
 * (inquiry and names, the device table), link.c (connections), le.c (the LE
 * scanner, LE connections), acl.c (data packets), l2cap.c and l2cap_le.c
 * (channels, the fixed LE channels), security.c (BR/EDR pairing, bonds),
 * smp.c (LE pairing), sdp.c, att.c and gatt.c (the two kinds of service
 * database client), sdp_server.c (the service database devices ask).
 */

#ifndef HARALD_CORE_PRIVATE_H
#define HARALD_CORE_PRIVATE_H

#include <exec/types.h>

#include "core/att.h"
#include "core/core.h"
#include "core/hci.h"
#include "core/limits.h"
#include "core/smp.h"
#include "core/timer.h"

/* A command's outcome as its owner sees it: an HCI status, or one of these. */
enum CommandStatus : UWORD
{
    COMMAND_TIMEOUT = 0x100, /* the controller did not answer in time */
};

/* How a command ended. */
struct CommandResult
{
    UWORD        opcode;     /* the command */
    UWORD        status;     /* an HCI status, or an enum CommandStatus */
    const UBYTE *parameters; /* the return parameters, status first; NULL without Command Complete */
    ULONG        length;     /* their length in octets */
};

/* What runs when a command ends. It may queue commands. */
typedef void (*CommandDone)(struct Core *core, APTR context, const struct CommandResult *result);

#define COMMAND_PACKET_MAX (1u + sizeof(struct HciCommandHeader) + HCI_PARAMETERS_MAX)

/* One queued command. */
struct Command
{
    CommandDone done;                       /* what runs when it ends, or NULL */
    APTR        context;                    /* its argument */
    ULONG       timeout;                    /* how long the controller has to answer */
    UWORD       length;                     /* the packet's length in octets */
    BOOL        unanswered;                 /* the controller sends no event for it */
    UBYTE       packet[COMMAND_PACKET_MAX]; /* type octet, header, parameters */
};

/* The command queue: one command in flight, the rest in order behind it. */
struct CommandQueue
{
    struct Command slots[CORE_COMMANDS_MAX]; /* a ring */
    struct Timer   timer;                    /* the command in flight is not answered */
    struct Timer   creditTimer;              /* the controller allows no command */
    UBYTE          head;                     /* the oldest command's slot */
    UBYTE          count;                    /* how many are queued */
    UBYTE          credits;                  /* 1 when a command may be sent */
    UBYTE          timeouts;                 /* consecutive commands not answered */
    BOOL           inFlight;                 /* the oldest command was sent */
    BOOL           resetPending;             /* it is a Reset: credits in other events do not count */
};

/* How a setup module ended. */
enum SetupResult : UBYTE
{
    SETUP_NOTHING,  /* nothing was needed, or nothing could be done: go on */
    SETUP_LOADED,   /* firmware was loaded: bring the controller up again from Reset */
    SETUP_AGAIN,    /* the controller was changed: start again and run the module again */
    SETUP_FAILED,   /* the controller is in an unknown state */
};

/* A per-chipset setup module. The set is fixed at build time. */
struct SetupModule
{
    const char *name;                                                          /* for people */
    BOOL (*matches)(const struct Core *core);                                  /* by attach identity and local version */
    void (*start)(struct Core *core);                                          /* run; ends with bringup_setup_done() */
    void (*firmware)(struct Core *core, const UBYTE *data, ULONG length);      /* the file asked for; NULL when there is none */
    void (*loaded)(struct Core *core);                                         /* NULL, or what runs in its place on the loaded firmware */
};

/* What runs when the transport has changed the line; FALSE when it could not. */
typedef void (*LineDone)(struct Core *core, BOOL done);

/* A step of the Broadcom module that follows another. */
typedef void (*BroadcomNext)(struct Core *core);

/* The Broadcom module's state (setup_broadcom.c). */
struct BroadcomSetup
{
    struct Timer  timer;  /* the waits around the download */
    const UBYTE  *file;   /* the patch file, the platform's memory */
    ULONG         length; /* its length */
    ULONG         sent;   /* octets of it sent as commands so far */
    BroadcomNext  next;   /* what follows the speed change under way */
};

/* The Realtek module's state (setup_realtek.c). */
struct RealtekSetup
{
    struct Timer  timer;        /* the wait after dropping loaded firmware */
    const UBYTE  *patch;        /* the patch inside the firmware file, the platform's memory */
    const UBYTE  *config;       /* the config file, or NULL */
    ULONG         patchLength;  /* the patch's length; its last four octets are replaced by the version */
    ULONG         configLength; /* the config file's length */
    ULONG         sent;         /* octets of the image downloaded so far */
    UBYTE         version[4];   /* the firmware version, as the file holds it */
    UBYTE         chip;         /* index into the chip table */
    UBYTE         romVersion;   /* the chip's ROM version */
    BOOL          secure;       /* the chip has a security key: it takes no config file */
    BOOL          dropped;      /* loaded firmware was dropped once in this bring-up */
    BOOL          wantConfig;   /* the firmware file is in; the next file is the config file */
};

/* Bring-up (bringup.c). */
struct Bringup
{
    const struct SetupModule *module;    /* the setup module chosen, NULL when none */
    struct Timer              timer;     /* the wait after Reset */
    UBYTE                     step;      /* the step that runs */
    UBYTE                     attempts;  /* bring-ups that failed in a row */
    BOOL                      setupDone; /* firmware was loaded in this bring-up: do not run the module again */
};

/* What the core knows about its controller. */
struct Adapter
{
    struct CoreIdentity identity;                                        /* from the transport */
    UBYTE               state;                                           /* enum CoreState */
    UBYTE               degraded;                                        /* enum CoreDegraded flags */
    UBYTE               hciVersion;                                      /* HCI_Version */
    UBYTE               lmpVersion;                                      /* LMP_Version */
    UWORD               hciRevision;                                     /* HCI_Subversion */
    UWORD               lmpSubversion;                                   /* LMP_Subversion */
    UWORD               manufacturer;                                    /* Company_Identifier */
    UWORD               aclLength;                                       /* ACL_Data_Packet_Length */
    UWORD               aclPackets;                                      /* Total_Num_ACL_Data_Packets */
    struct CoreAddress  address;                                         /* BD_ADDR */
    UBYTE               features[HCI_FEATURE_PAGES][HCI_FEATURES_SIZE];  /* LMP features */
    UBYTE               commands[HCI_COMMANDS_SIZE];                     /* Supported_Commands */
    UWORD               leLength;                                        /* LE_ACL_Data_Packet_Length, 0: LE shares the BR/EDR buffers */
    UWORD               lePackets;                                       /* Total_Num_LE_ACL_Data_Packets */
    BOOL                le;                                              /* LE is set up */
};

/* The state the core replays after every reset. */
struct Wanted
{
    char  name[CORE_NAME_SIZE];            /* the local name */
    UBYTE classOfDevice[HCI_CLASS_SIZE];   /* the class of device */
    UBYTE scan;                            /* HciScanEnable flags */
};

/* Discovery's state (discovery.c). */
enum DiscoveryState : UBYTE
{
    DISCOVERY_IDLE,      /* not running */
    DISCOVERY_STARTING,  /* Inquiry is queued or sent */
    DISCOVERY_INQUIRY,   /* the controller inquires */
    DISCOVERY_NAMING,    /* names are asked for, one device at a time */
    DISCOVERY_STOPPING,  /* a cancel is under way */
};

/* Discovery. */
struct Discovery
{
    struct CoreDevice devices[CORE_DEVICES_MAX]; /* what this discovery found */
    struct Timer      timer;                     /* the state's timeout */
    ULONG             namesDeadline;             /* when the naming budget ends */
    UBYTE             count;                     /* devices found */
    UBYTE             state;                     /* enum DiscoveryState */
    UBYTE             naming;                    /* the device whose name is asked for */
    BOOL              named[CORE_DEVICES_MAX];   /* its name was asked for, or is known, or it is an LE device */
    UBYTE             status;                    /* the first failure of this discovery's parts, an HCI status */
};

/* What the LE scanner does. */
enum LeScan : UBYTE
{
    LE_SCAN_NONE,    /* nothing */
    LE_SCAN_PASSIVE, /* listens, for devices to connect to */
    LE_SCAN_ACTIVE,  /* asks for scan responses too, for a discovery */
};

/* The LE scanner's state. */
enum LeScanState : UBYTE
{
    LE_SCAN_OFF,      /* the controller does not scan */
    LE_SCAN_STARTING, /* LE Set Scan Enable (on) is queued or sent */
    LE_SCAN_ON,       /* the controller scans */
    LE_SCAN_STOPPING, /* LE Set Scan Enable (off) is queued or sent */
};

/* LE: the scanner and the one connection being made (le.c). */
struct Le
{
    struct Timer discoveryTimer; /* a discovery's LE scan has run its time */
    struct Link *connecting;     /* the link LE Create Connection runs for; NULL when it was given up */
    UBYTE        scanState;      /* enum LeScanState */
    UBYTE        scanning;       /* the enum LeScan the controller was last told */
    BOOL         rescan;         /* start the scan afresh: the controller reports each advertiser once */
    BOOL         broken;         /* the controller refused to scan: not tried again until somebody asks */
    BOOL         discovering;    /* a discovery scans */
    BOOL         initiating;     /* LE Create Connection is under way in the controller */
};

/* One L2CAP PDU on its way in or out: from the core's pool. */
struct Buffer
{
    struct Buffer *next;               /* the next in a queue, or in the free list */
    UWORD          length;             /* octets of data in use */
    UWORD          sent;               /* outgoing: octets handed to the controller so far */
    UBYTE          data[CORE_PDU_MAX]; /* the PDU, header first */
};

/* A queue of buffers, oldest first. */
struct BufferQueue
{
    struct Buffer *first; /* the oldest, NULL when empty */
    struct Buffer *last;  /* the newest */
};

/* One connection (link.c, acl.c). */
struct Link
{
    struct Core       *core;     /* the core it belongs to, for its timer */
    struct Timer       timer;    /* the state's timeout */
    struct Timer       idleTimer; /* nothing has used the link for a while */
    struct CoreAddress address;  /* the device; for an LE device with a bond its identity address */
    struct CoreAddress peer;     /* LE: the address the device uses on the air */
    UBYTE              kind;     /* enum CoreAddressKind of address */
    UBYTE              peerKind; /* LE: enum CoreAddressKind of peer */
    BOOL               held;     /* the platform uses the link: it is not ended for being idle */
    struct AttLink     att;      /* LE: the attribute client */
    struct SmpLink     smp;      /* LE: the security manager */
    UWORD              handle;   /* Connection_Handle while up */
    UBYTE              state;    /* enum CoreLinkState */
    BOOL               incoming; /* the device connected to us */
    struct Buffer     *receiving;                                       /* the PDU being put together, or NULL */
    struct BufferQueue sending;                                         /* PDUs waiting for the controller */
    UWORD              outstanding;                                     /* fragments the controller has not reported sent */
    BOOL               dropping;                                        /* the rest of the PDU coming in is thrown away */
    BOOL               ready;                                           /* the remote features are read, or given up on */
    UBYTE              identifier;                                      /* the last L2CAP signalling identifier used */
    struct Timer       securityTimer;                                   /* raising the link's security takes too long */
    struct Timer       questionTimer;                                   /* the user does not answer */
    ULONG              questionNumber;                                  /* the number of the question asked */
    UBYTE              security;                                        /* enum SecurityState */
    UBYTE              wanted;                                          /* the enum CoreSecurity being raised to */
    UBYTE              question;                                        /* the enum CoreQuestionKind asked, or none */
    UBYTE              keyType;                                         /* the link key's Key_Type, while authenticated */
    UBYTE              pinLength;                                       /* the length of the PIN the user gave on this link */
    UBYTE              localRequirements;                               /* the Authentication_Requirements we sent */
    UBYTE              remoteRequirements;                              /* the device's, SECURITY_UNKNOWN until it says */
    UBYTE              remoteIo;                                        /* the device's IO_Capability, SECURITY_UNKNOWN until it says */
    BOOL               authenticated;                                   /* the device proved it has the link key */
    BOOL               encrypted;                                       /* the link is encrypted */
    BOOL               measured;                                        /* rssi is valid */
    BOOL               measuring;                                       /* Read RSSI is under way */
    BYTE               rssi;                                            /* the signal as the controller last gave it */
    BOOL               initiated;                                       /* we asked for the authentication under way */
    BOOL               pairing;                                         /* core_pair() waits for the outcome */
    BOOL               simple;                                          /* the device took part in Secure Simple Pairing */
    UBYTE              features[HCI_FEATURE_PAGES][HCI_FEATURES_SIZE];  /* the device's LMP features */
};

struct Channel;

/* Who uses a channel inside the core. A channel without one is the platform's. */
struct ChannelOwner
{
    void (*opened)(struct Core *core, struct Channel *channel);                               /* it is open */
    void (*closed)(struct Core *core, struct Channel *channel, UBYTE reason);                 /* it is gone; enum CoreChannelReason */
    void (*received)(struct Core *core, struct Channel *channel, const UBYTE *data, ULONG length); /* a payload */
};

/* A channel's state inside L2CAP. */
enum ChannelState : UBYTE
{
    CHANNEL_FREE,            /* the slot is unused */
    CHANNEL_WAIT_LINK,       /* ours: the link is not ready, or its security is being raised */
    CHANNEL_WAIT_CONNECTION, /* ours: Connection Request sent */
    CHANNEL_WAIT_SECURITY,   /* the device's: answered "pending" while the link's security is raised */
    CHANNEL_CONFIGURING,     /* each side configures its direction */
    CHANNEL_OPEN,            /* both directions are configured */
    CHANNEL_WAIT_DISCONNECT, /* Disconnection Request sent */
};

/* One L2CAP channel (l2cap.c). */
struct Channel
{
    struct Timer               timer;         /* the state's timeout */
    struct Link               *link;          /* its link */
    const struct ChannelOwner *owner;         /* who uses it inside the core, NULL for the platform */
    struct BufferQueue         received;      /* payloads waiting for the platform */
    UWORD                      localCid;      /* our end */
    UWORD                      remoteCid;     /* the device's end */
    UWORD                      psm;           /* the protocol or service */
    UWORD                      remoteMtu;     /* the largest payload the device takes */
    UBYTE                      state;         /* enum ChannelState */
    UBYTE                      security;      /* enum CoreSecurity */
    UBYTE                      identifier;    /* of our request under way */
    UBYTE                      pendingIdentifier; /* of the device's Connection Request we answered "pending" */
    UBYTE                      rounds;        /* configuration requests sent again */
    UBYTE                      queued;        /* payloads in the received queue */
    BOOL                       incoming;      /* the device opened it */
    BOOL                       localDone;     /* the device accepted our configuration */
    BOOL                       remoteDone;    /* we accepted the device's */
    BOOL                       modeRefused;   /* the device asked for another mode once already */
    BOOL                       wantWritable;  /* a send was refused: tell the platform when there is room */
};

/* A PSM the core accepts channels on. */
struct Listener
{
    const struct ChannelOwner *owner;    /* who gets the channels, NULL for the platform */
    UWORD                      psm;      /* the PSM, 0 for a free slot */
    UBYTE                      security; /* enum CoreSecurity */
};

/* What raising a link's security waits for (security.c). */
enum SecurityState : UBYTE
{
    SECURITY_IDLE,           /* nothing under way */
    SECURITY_AUTHENTICATING, /* Authentication Requested sent */
    SECURITY_ENCRYPTING,     /* Set Connection Encryption sent */
    SECURITY_KEY_SIZE,       /* Read Encryption Key Size sent */
};

#define SECURITY_UNKNOWN 0xFFu /* a device's IO capability or requirements, not yet heard */

/* A link key the core holds. */
struct BondSlot
{
    struct CoreBond bond; /* the key */
    BOOL            used; /* the slot holds one */
};

/* How far the link's security is, as L2CAP asks (security.c). */
enum SecurityAnswer : UBYTE
{
    SECURITY_READY,   /* the link has what the level needs */
    SECURITY_PENDING, /* it is being raised; l2cap_security_done() follows */
    SECURITY_REFUSED, /* it cannot be had */
};

#define SDP_CONTINUATION_MAX 16u /* the longest continuation state a device may give */

/* The service discovery client: one search at a time (sdp.c). */
struct SdpClient
{
    struct Timer    timer;                                  /* the device does not answer */
    struct Channel *channel;                                /* the channel to the device's database, NULL when idle */
    struct Link    *link;                                   /* the device searched */
    ULONG           length;                                 /* octets of the result so far */
    UWORD           uuid;                                   /* what is searched for */
    UWORD           transaction;                            /* the last request's transaction ID */
    UBYTE           continuationLength;                     /* octets of continuation state the device gave */
    UBYTE           continuation[SDP_CONTINUATION_MAX];     /* that state, to give back */
    UBYTE           result[CORE_SDP_RESULT_MAX];            /* the attribute lists of the last search */
};

/* A record the service discovery server offers (sdp_server.c). */
struct SdpRecord
{
    ULONG handle;                          /* its ServiceRecordHandle, 0 while the slot is free */
    UWORD length;                          /* octets in attributes */
    UBYTE attributes[CORE_SDP_RECORD_MAX]; /* its attribute list's content: ID and value in turn, ascending, no handle */
};

/* The service discovery server: the records published. Of the devices that ask it keeps nothing (sdp_server.c). */
struct SdpServer
{
    struct SdpRecord records[CORE_SDP_RECORDS_MAX]; /* the records */
    ULONG            changes;                       /* counts the database's changes: names its state, and the next handle */
    UBYTE            response[CORE_L2CAP_MTU];      /* the response being put together */
};

/* The events waiting for the platform: a ring. */
struct EventQueue
{
    struct CoreEvent events[CORE_EVENTS_MAX]; /* the ring */
    UBYTE            head;                    /* the oldest event */
    UBYTE            count;                   /* how many wait */
    ULONG            dropped;                 /* events lost because the ring was full */
};

/* One controller's core. */
struct Core
{
    const struct CoreOps *ops;                         /* what the core calls down */
    APTR                  context;                     /* the platform's argument to them */
    struct TimerService   timers;                      /* every timer of the core */
    struct CommandQueue   commands;                    /* HCI commands */
    struct Adapter        adapter;                     /* the controller */
    struct Wanted         wanted;                      /* the state to replay */
    struct Bringup        bringup;                     /* bring-up */
    struct RealtekSetup   realtek;                     /* the Realtek setup module */
    struct BroadcomSetup  broadcom;                    /* the Broadcom setup module */
    struct Discovery      discovery;                   /* discovery */
    struct Le             le;                          /* the LE scanner and connector */
    struct Link           links[CORE_LINKS_MAX];       /* connections */
    struct Channel        channels[CORE_CHANNELS_MAX]; /* L2CAP channels */
    struct Listener       listeners[CORE_LISTENERS_MAX]; /* PSMs listened on */
    struct BondSlot       bonds[CORE_BONDS_MAX];       /* link keys */
    struct SdpClient      sdp;                         /* the service discovery client */
    struct SdpServer      sdpServer;                   /* the service discovery server */
    BOOL                  agent;                       /* somebody answers pairing questions */
    struct EventQueue     events;                      /* events for the platform */
    struct Buffer        *freeBuffers;                 /* the pool's free buffers */
    UWORD                 aclCredits;                  /* ACL data packets the controller has room for */
    UWORD                 leCredits;                   /* LE ACL data packets it has room for, when LE has buffers of its own */
    struct Buffer         buffers[CORE_BUFFERS];       /* the pool */
    UBYTE                 fragment[1u + sizeof(struct HciAclHeader) + CORE_FRAGMENT_MAX]; /* one ACL packet being sent */
    char                  firmwareName[CORE_FILE_SIZE]; /* the file asked for */
    BOOL                  firmwareWanted;              /* a file was asked for and not given yet */
    struct CoreLine       line;                        /* the line change asked for */
    LineDone              lineDone;                    /* what runs when it is made; NULL when none is asked for */
};

/* An event's handler: the parameters, at least the table's minimum long. */
typedef void (*EventHandler)(struct Core *core, const UBYTE *parameters, ULONG length);

/* core.c */
void core_post(struct Core *core, UBYTE kind, UBYTE status, UWORD subject);
void core_set_state(struct Core *core, UBYTE state);
void core_teardown(struct Core *core);
void core_controller_failed(struct Core *core);
void core_want_firmware(struct Core *core, const char *name);
void core_want_line(struct Core *core, ULONG baud, BOOL powerCycle, LineDone done);
BOOL core_has_feature(const struct Core *core, ULONG feature);
BOOL core_has_command(const struct Core *core, ULONG command);
BOOL core_same_address(const UBYTE *left, const UBYTE *right);
BOOL core_same_octets(const UBYTE *left, const UBYTE *right, ULONG length);
void core_copy(APTR to, CONST_APTR from, ULONG length);
void core_clear(APTR memory, ULONG length);
ULONG core_copy_text(char *to, ULONG size, const char *from);

/* command.c */
APTR command_new(struct Core *core, UWORD opcode, ULONG length);
void command_set_timeout(struct Core *core, ULONG timeout);
void command_set_unanswered(struct Core *core);
void command_send(struct Core *core, CommandDone done, APTR context);
BOOL command_send_address(struct Core *core, UWORD opcode, const UBYTE *address);
BOOL command_send_handle(struct Core *core, UWORD opcode, UWORD handle, CommandDone done, APTR context);
void command_pump(struct Core *core);
void command_flush(struct Core *core);
void command_event_complete(struct Core *core, const UBYTE *parameters, ULONG length);
void command_event_status(struct Core *core, const UBYTE *parameters, ULONG length);

/* bringup.c */
void bringup_start(struct Core *core);
void bringup_setup_done(struct Core *core, UBYTE result);
void bringup_write_name(struct Core *core);
void bringup_write_class(struct Core *core);
void bringup_write_scan(struct Core *core);

/* setup_realtek.c */
extern const struct SetupModule setupRealtek;

/* setup_broadcom.c */
extern const struct SetupModule setupBroadcom;
BOOL broadcom_needs_reset_wait(const struct Core *core);

/* discovery.c */
void discovery_reset(struct Core *core);
void discovery_done(struct Core *core);
void discovery_le_report(struct Core *core, const UBYTE *address, UBYTE kind, BOOL response, const UBYTE *data,
                         ULONG length, BYTE rssi);
void discovery_event_inquiry_complete(struct Core *core, const UBYTE *parameters, ULONG length);
void discovery_event_inquiry_result(struct Core *core, const UBYTE *parameters, ULONG length);
void discovery_event_inquiry_result_rssi(struct Core *core, const UBYTE *parameters, ULONG length);
void discovery_event_extended_inquiry_result(struct Core *core, const UBYTE *parameters, ULONG length);
void discovery_event_remote_name(struct Core *core, const UBYTE *parameters, ULONG length);

/* acl.c */
void acl_reset(struct Core *core);
struct Buffer *acl_buffer(struct Core *core);
void acl_release(struct Core *core, struct Buffer *buffer);
void acl_send(struct Core *core, struct Link *link, struct Buffer *buffer);
void acl_pump(struct Core *core);
void acl_link_down(struct Core *core, struct Link *link);
void acl_receive(struct Core *core, const UBYTE *packet, ULONG length);
void acl_event_completed_packets(struct Core *core, const UBYTE *parameters, ULONG length);

/* l2cap.c */
void l2cap_receive(struct Core *core, struct Link *link, struct Buffer *pdu);
void l2cap_link_ready(struct Core *core, struct Link *link);
void l2cap_link_down(struct Core *core, struct Link *link);
void l2cap_security_done(struct Core *core, struct Link *link, BOOL granted);
void l2cap_room(struct Core *core);
BOOL l2cap_link_used(const struct Core *core, const struct Link *link);
BOOL l2cap_listen(struct Core *core, UWORD psm, UBYTE security, const struct ChannelOwner *owner);
struct Channel *l2cap_open(struct Core *core, struct Link *link, UWORD psm, UBYTE security,
                           const struct ChannelOwner *owner);
BOOL l2cap_send(struct Core *core, struct Channel *channel, const UBYTE *data, ULONG length);
void l2cap_close(struct Core *core, struct Channel *channel);
BOOL l2cap_fixed_send(struct Core *core, struct Link *link, UWORD cid, const UBYTE *data, ULONG length);

/* l2cap_le.c */
void l2cap_le_signalling(struct Core *core, struct Link *link, const UBYTE *data, ULONG length);

/* security.c */
struct BondSlot *bond_find(struct Core *core, const UBYTE *address, UBYTE kind);
struct BondSlot *bond_new(struct Core *core, const UBYTE *address, UBYTE kind);
UBYTE security_request(struct Core *core, struct Link *link, UBYTE level);
void security_key_tried(struct Core *core, const struct Link *link, UBYTE status);
void security_ask(struct Core *core, struct Link *link, UBYTE kind, ULONG number, TimerHandler expired);
void security_link_up(struct Link *link);
BOOL security_busy(const struct Link *link);
void security_link_down(struct Core *core, struct Link *link);
void security_event_link_key_request(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_link_key_notification(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_pin_code_request(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_io_capability_request(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_io_capability_response(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_user_confirmation_request(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_user_passkey_request(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_user_passkey_notification(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_simple_pairing_complete(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_authentication_complete(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_encryption_change(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_key_refresh(struct Core *core, const UBYTE *parameters, ULONG length);
void security_event_remote_host_features(struct Core *core, const UBYTE *parameters, ULONG length);

/* link.c */
void link_reset(struct Core *core);
struct Link *link_by_handle(struct Core *core, UWORD handle);
struct Link *link_by_address(struct Core *core, const UBYTE *address);
struct Link *link_by_identity(struct Core *core, const UBYTE *address, UBYTE kind);
struct Link *link_new(struct Core *core, const UBYTE *address, UBYTE kind, UBYTE state);
void link_arm(struct Link *link, ULONG delay);
void link_up(struct Link *link, UWORD handle);
void link_down(struct Link *link, UBYTE reason);
BOOL link_send_disconnect(struct Core *core, UWORD handle, UBYTE reason, CommandDone done, APTR context);
UWORD link_number(const struct Link *link);
void link_drop(struct Core *core, struct Link *link, UBYTE reason);
void link_used(struct Core *core, struct Link *link);
void link_event_remote_features(struct Core *core, const UBYTE *parameters, ULONG length);
void link_event_remote_extended_features(struct Core *core, const UBYTE *parameters, ULONG length);
void link_event_connection_complete(struct Core *core, const UBYTE *parameters, ULONG length);
void link_event_connection_request(struct Core *core, const UBYTE *parameters, ULONG length);
void link_event_disconnection_complete(struct Core *core, const UBYTE *parameters, ULONG length);

/* sdp_server.c */
extern const struct Listener sdpServerListener;
void sdp_server_reset(struct Core *core);

/* le.c */
void le_reset(struct Core *core);
void le_scan_update(struct Core *core);
void le_discover_start(struct Core *core);
void le_discover_end(struct Core *core);
LONG le_connect(struct Core *core, const struct CoreAddress *address, UBYTE kind);
void le_link_timed_out(struct Core *core, struct Link *link);
void le_link_down(struct Core *core, struct Link *link);
BOOL le_connection_update(struct Core *core, struct Link *link, UWORD minimum, UWORD maximum, UWORD latency,
                          UWORD supervision);
struct BondSlot *le_bond_resolve(struct Core *core, const UBYTE *address, UBYTE kind);
void le_event_meta(struct Core *core, const UBYTE *parameters, ULONG length);

#endif /* HARALD_CORE_PRIVATE_H */
