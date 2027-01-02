/* SPDX-License-Identifier: MPL-2.0 */
/*
 * core.c - the platform's entry points into the core, the event queue and
 * the dispatch of received packets.
 */

#include "core/core_private.h"

#define OCTET_BITS 8u                 /* bits in an octet */
#define DEFAULT_NAME "Amiga"          /* the local name until the platform sets one */
#define DEFAULT_CLASS 0x000104u       /* computer, desktop workstation */

/* One row of the event table. */
struct EventRow
{
    UBYTE        code;    /* enum HciEventCode */
    UBYTE        minimum; /* the fewest parameter octets the handler takes */
    EventHandler handler; /* the handler */
};

/**
 * core_copy() - Copy octets; the areas do not overlap.
 * @to: where to
 * @from: where from
 * @length: how many
 */
void core_copy(APTR to, CONST_APTR from, ULONG length)
{
    UBYTE *target = to;
    const UBYTE *source = from;

    for (ULONG index = 0; index < length; index++)
    {
        target[index] = source[index];
    }
}

/**
 * core_clear() - Zero memory.
 * @memory: the memory
 * @length: its length in octets
 */
void core_clear(APTR memory, ULONG length)
{
    UBYTE *target = memory;

    for (ULONG index = 0; index < length; index++)
    {
        target[index] = 0;
    }
}

/**
 * core_copy_text() - Copy a string into a fixed field, always terminated.
 * @to: the field
 * @size: its size in octets, at least 1
 * @from: the string
 *
 * Return: the length copied, without the NUL.
 */
ULONG core_copy_text(char *to, ULONG size, const char *from)
{
    ULONG length = 0;

    while (length < size - 1 && from[length] != '\0')
    {
        to[length] = from[length];
        length++;
    }
    to[length] = '\0';

    return length;
}

/**
 * core_same_address() - Compare two device addresses.
 * @left: one address
 * @right: the other
 *
 * Return: TRUE when they are equal.
 */
BOOL core_same_address(const UBYTE *left, const UBYTE *right)
{
    for (ULONG index = 0; index < HCI_ADDRESS_SIZE; index++)
    {
        if (left[index] != right[index])
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * core_same_octets() - Compare two runs of octets.
 * @left: one run
 * @right: the other
 * @length: their length
 *
 * Return: TRUE when they are equal.
 */
BOOL core_same_octets(const UBYTE *left, const UBYTE *right, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        if (left[index] != right[index])
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * core_has_feature() - Whether the controller has an LMP feature.
 * @core: the core
 * @feature: an enum HciFeature
 *
 * Return: TRUE when the feature bit is set.
 */
BOOL core_has_feature(const struct Core *core, ULONG feature)
{
    ULONG page = feature / (HCI_FEATURES_SIZE * OCTET_BITS);
    ULONG bit = feature % (HCI_FEATURES_SIZE * OCTET_BITS);

    return (BOOL)(((ULONG)core->adapter.features[page][bit / OCTET_BITS] >> (bit % OCTET_BITS)) & 1u);
}

/**
 * core_has_command() - Whether the controller lists a command as supported.
 * @core: the core
 * @command: an enum HciSupportedCommand
 *
 * Return: TRUE when the command's bit is set.
 */
BOOL core_has_command(const struct Core *core, ULONG command)
{
    return (BOOL)(((ULONG)core->adapter.commands[command / OCTET_BITS] >> (command % OCTET_BITS)) & 1u);
}

/**
 * core_post() - Queue an event for the platform.
 * @core: the core
 * @kind: an enum CoreEventKind
 * @status: by kind
 * @subject: by kind
 *
 * A full queue drops the event and counts it.
 */
void core_post(struct Core *core, UBYTE kind, UBYTE status, UWORD subject)
{
    struct EventQueue *queue = &core->events;

    if (queue->count == CORE_EVENTS_MAX)
    {
        queue->dropped++;
        return;
    }

    struct CoreEvent *event = &queue->events[(queue->head + queue->count) % CORE_EVENTS_MAX];

    event->kind = kind;
    event->status = status;
    event->subject = subject;
    queue->count++;
}

/**
 * core_event() - Take the oldest event.
 * @core: the core
 * @event: where to copy it
 *
 * Return: FALSE when no event waits.
 */
BOOL core_event(struct Core *core, struct CoreEvent *event)
{
    struct EventQueue *queue = &core->events;

    if (queue->count == 0)
    {
        return FALSE;
    }
    *event = queue->events[queue->head];
    queue->head = (UBYTE)((queue->head + 1u) % CORE_EVENTS_MAX);
    queue->count--;

    return TRUE;
}

/**
 * core_set_state() - Change the controller's state and tell the platform.
 * @core: the core
 * @state: an enum CoreState
 */
void core_set_state(struct Core *core, UBYTE state)
{
    if (core->adapter.state != state)
    {
        core->adapter.state = state;
        core_post(core, CORE_EVENT_STATE, state, 0);
    }
}

/**
 * core_teardown() - Drop everything that depends on the controller's state.
 * @core: the core
 *
 * The one place a reset of any kind goes through: commands, discovery and
 * connections are dropped and the platform is told; the records published
 * are dropped too. So are the firmware files of a setup that was under way.
 */
void core_teardown(struct Core *core)
{
    if (core->adapter.state == CORE_STATE_STARTING && core->bringup.module != NULL)
    {
        core_post(core, CORE_EVENT_FIRMWARE_DONE, 0, 0);
    }
    command_flush(core);
    timer_cancel(&core->timers, &core->bringup.timer);
    timer_cancel(&core->timers, &core->realtek.timer);
    timer_cancel(&core->timers, &core->broadcom.timer);
    core->firmwareWanted = FALSE;
    core->lineDone = NULL;
    le_reset(core);
    discovery_reset(core);
    link_reset(core);
    acl_reset(core);
    sdp_server_reset(core);
}

/**
 * core_controller_failed() - The controller stopped behaving: bring it up again.
 * @core: the core
 */
void core_controller_failed(struct Core *core)
{
    if (core->adapter.state == CORE_STATE_RUNNING || core->adapter.state == CORE_STATE_STARTING)
    {
        core_teardown(core);
        bringup_start(core);
    }
}

/**
 * core_event_hardware_error() - Hardware Error event.
 * @core: the core
 * @parameters: the hardware code
 * @length: its length
 */
static void core_event_hardware_error(struct Core *core, const UBYTE *parameters, ULONG length)
{
    (void)parameters;
    (void)length;
    core_controller_failed(core);
}

/**
 * core_receive_event() - Dispatch one HCI event.
 * @core: the core
 * @packet: the event, header first
 * @length: its length in octets
 *
 * An event shorter than it says, or than its handler needs, is dropped.
 */
static void core_receive_event(struct Core *core, const UBYTE *packet, ULONG length)
{
    static const struct EventRow rows[] = {
        {HCI_EVENT_COMMAND_COMPLETE, sizeof(struct HciCommandComplete), command_event_complete},
        {HCI_EVENT_COMMAND_STATUS, sizeof(struct HciCommandStatus), command_event_status},
        {HCI_EVENT_HARDWARE_ERROR, 1, core_event_hardware_error},
        {HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS, 1, acl_event_completed_packets},
        {HCI_EVENT_REMOTE_FEATURES_COMPLETE, sizeof(struct HciRemoteFeaturesComplete), link_event_remote_features},
        {HCI_EVENT_REMOTE_EXTENDED_FEATURES_COMPLETE, sizeof(struct HciRemoteExtendedFeaturesComplete),
         link_event_remote_extended_features},
        {HCI_EVENT_LINK_KEY_REQUEST, HCI_ADDRESS_SIZE, security_event_link_key_request},
        {HCI_EVENT_LINK_KEY_NOTIFICATION, sizeof(struct HciLinkKeyNotification),
         security_event_link_key_notification},
        {HCI_EVENT_PIN_CODE_REQUEST, HCI_ADDRESS_SIZE, security_event_pin_code_request},
        {HCI_EVENT_IO_CAPABILITY_REQUEST, HCI_ADDRESS_SIZE, security_event_io_capability_request},
        {HCI_EVENT_IO_CAPABILITY_RESPONSE, sizeof(struct HciIoCapabilityReply),
         security_event_io_capability_response},
        {HCI_EVENT_USER_CONFIRMATION_REQUEST, sizeof(struct HciPasskeyReply),
         security_event_user_confirmation_request},
        {HCI_EVENT_USER_PASSKEY_REQUEST, HCI_ADDRESS_SIZE, security_event_user_passkey_request},
        {HCI_EVENT_USER_PASSKEY_NOTIFICATION, sizeof(struct HciPasskeyReply),
         security_event_user_passkey_notification},
        {HCI_EVENT_SIMPLE_PAIRING_COMPLETE, sizeof(struct HciSimplePairingComplete),
         security_event_simple_pairing_complete},
        {HCI_EVENT_AUTHENTICATION_COMPLETE, sizeof(struct HciAuthenticationComplete),
         security_event_authentication_complete},
        {HCI_EVENT_ENCRYPTION_CHANGE, sizeof(struct HciEncryptionChange), security_event_encryption_change},
        {HCI_EVENT_REMOTE_HOST_FEATURES, sizeof(struct HciRemoteHostFeatures), security_event_remote_host_features},
        {HCI_EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE, sizeof(struct HciEncryptionKeyRefreshComplete),
         security_event_key_refresh},
        {HCI_EVENT_LE_META, 1, le_event_meta},
        {HCI_EVENT_INQUIRY_COMPLETE, 1, discovery_event_inquiry_complete},
        {HCI_EVENT_INQUIRY_RESULT, 1, discovery_event_inquiry_result},
        {HCI_EVENT_INQUIRY_RESULT_WITH_RSSI, 1, discovery_event_inquiry_result_rssi},
        {HCI_EVENT_EXTENDED_INQUIRY_RESULT, 1, discovery_event_extended_inquiry_result},
        {HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE, 1 + HCI_ADDRESS_SIZE, discovery_event_remote_name},
        {HCI_EVENT_CONNECTION_COMPLETE, sizeof(struct HciConnectionComplete), link_event_connection_complete},
        {HCI_EVENT_CONNECTION_REQUEST, sizeof(struct HciConnectionRequest), link_event_connection_request},
        {HCI_EVENT_DISCONNECTION_COMPLETE, sizeof(struct HciDisconnectionComplete),
         link_event_disconnection_complete},
    };

    if (length < sizeof(struct HciEventHeader))
    {
        return;
    }

    const struct HciEventHeader *header = (const struct HciEventHeader *)packet;
    ULONG parameters = header->length;

    if (parameters > length - sizeof(*header))
    {
        return;
    }
    for (ULONG index = 0; index < sizeof(rows) / sizeof(rows[0]); index++)
    {
        if (rows[index].code == header->code && parameters >= rows[index].minimum)
        {
            rows[index].handler(core, packet + sizeof(*header), parameters);
            return;
        }
    }
}

/**
 * core_size() - How much memory a core needs.
 *
 * Return: the size of struct Core in octets.
 */
ULONG core_size(void)
{
    return sizeof(struct Core);
}

/**
 * core_init() - Make a core for one controller. It stays down until core_start().
 * @core: core_size() octets
 * @ops: what the core calls down; must outlive the core
 * @context: the platform's argument to them
 * @identity: who the transport says the controller is
 * @now: the time
 */
void core_init(struct Core *core, const struct CoreOps *ops, APTR context, const struct CoreIdentity *identity,
               ULONG now)
{
    core_clear(core, sizeof(*core));
    core->ops = ops;
    core->context = context;
    core->adapter.identity = *identity;
    core->adapter.state = CORE_STATE_DOWN;
    core->commands.credits = 1;
    timer_service_init(&core->timers, now);
    acl_reset(core);

    core_copy_text(core->wanted.name, sizeof(core->wanted.name), DEFAULT_NAME);
    core_set_class(core, DEFAULT_CLASS);
    core->wanted.scan = HCI_SCAN_PAGE;
}

/**
 * core_start() - Bring the controller up. CORE_EVENT_STATE says how it went.
 * @core: the core
 */
void core_start(struct Core *core)
{
    if (core->adapter.state == CORE_STATE_DOWN || core->adapter.state == CORE_STATE_FAILED)
    {
        core->bringup.attempts = 0;
        bringup_start(core);
    }
}

/**
 * core_stopped() - The Reset of core_stop() ended, answered or not: the controller is down.
 * @core: the core
 * @context: unused
 * @result: unused
 */
static void core_stopped(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    (void)result;
    core_set_state(core, CORE_STATE_DOWN);
}

/**
 * core_stop() - Take the controller down, before the transport is closed.
 * @core: the core
 *
 * The controller is left reset: some crash when they are closed without.
 * The state is CORE_STATE_STOPPING until the Reset is answered or timed
 * out, then CORE_STATE_DOWN; the transport is closed after that.
 */
void core_stop(struct Core *core)
{
    if (core->adapter.state == CORE_STATE_DOWN || core->adapter.state == CORE_STATE_STOPPING)
    {
        return;
    }
    core_teardown(core);
    core_set_state(core, CORE_STATE_STOPPING);
    if (command_new(core, HCI_RESET, 0) == NULL)
    {
        core_set_state(core, CORE_STATE_DOWN);
        return;
    }
    command_set_timeout(core, CORE_STOP_TIMEOUT);
    command_send(core, core_stopped, NULL);
}

/**
 * core_receive() - Take one packet from the transport.
 * @core: the core
 * @packet: the packet, type octet first
 * @length: its length in octets
 */
void core_receive(struct Core *core, const UBYTE *packet, ULONG length)
{
    if (length < 1 || core->adapter.state == CORE_STATE_DOWN)
    {
        return;
    }
    if (packet[0] == HCI_PACKET_EVENT)
    {
        core_receive_event(core, packet + 1, length - 1);
    }
    else if (packet[0] == HCI_PACKET_ACL)
    {
        acl_receive(core, packet + 1, length - 1);
    }
}

/**
 * core_time() - Tell the core the time, after the platform waited.
 * @core: the core
 * @now: the time in milliseconds; it may wrap
 *
 * Nothing runs. What the core arms from here on counts from this time.
 */
void core_time(struct Core *core, ULONG now)
{
    timer_set_time(&core->timers, now);
}

/**
 * core_run() - Move the time on: run the timers that are due.
 * @core: the core
 * @now: the time in milliseconds; it may wrap
 */
void core_run(struct Core *core, ULONG now)
{
    timer_run(&core->timers, now);
    command_pump(core);
    acl_pump(core);
}

/**
 * core_wait() - How long the platform may wait before the next core_run().
 * @core: the core
 *
 * Return: milliseconds, CORE_WAIT_FOREVER when nothing is timed.
 */
ULONG core_wait(const struct Core *core)
{
    return timer_next(&core->timers);
}

/**
 * core_writable() - The transport has room again after refusing a packet.
 * @core: the core
 */
void core_writable(struct Core *core)
{
    command_pump(core);
    acl_pump(core);
}

/**
 * core_want_firmware() - Ask the platform for a firmware file.
 * @core: the core
 * @name: the file's name
 */
void core_want_firmware(struct Core *core, const char *name)
{
    core_copy_text(core->firmwareName, sizeof(core->firmwareName), name);
    core->firmwareWanted = TRUE;
    core_post(core, CORE_EVENT_FIRMWARE_WANTED, 0, 0);
}

/**
 * core_firmware_name() - The firmware file asked for by CORE_EVENT_FIRMWARE_WANTED.
 * @core: the core
 *
 * Return: its name, without a path.
 */
const char *core_firmware_name(const struct Core *core)
{
    return core->firmwareName;
}

/**
 * core_firmware() - Give the core the firmware file it asked for.
 * @core: the core
 * @data: the file, NULL when there is none; kept until CORE_EVENT_FIRMWARE_DONE
 * @length: its length in octets
 *
 * A file nobody asked for is ignored.
 */
void core_firmware(struct Core *core, const UBYTE *data, ULONG length)
{
    if (core->firmwareWanted)
    {
        core->firmwareWanted = FALSE;
        core->bringup.module->firmware(core, data, length);
    }
}

/**
 * core_want_line() - Ask the platform to change the line to the controller.
 * @core: the core
 * @baud: the speed from now on
 * @powerCycle: first switch the controller off and on again
 * @done: what runs when the line is changed
 *
 * A request replaces one not answered yet.
 */
void core_want_line(struct Core *core, ULONG baud, BOOL powerCycle, LineDone done)
{
    core->line.baud = baud;
    core->line.powerCycle = powerCycle;
    core->lineDone = done;
    core_post(core, CORE_EVENT_LINE_WANTED, 0, 0);
}

/**
 * core_line() - The line change asked for by CORE_EVENT_LINE_WANTED.
 * @core: the core
 * @line: where to
 */
void core_line(const struct Core *core, struct CoreLine *line)
{
    *line = core->line;
}

/**
 * core_line_done() - The platform changed the line, or could not.
 * @core: the core
 * @done: FALSE when the transport refused
 *
 * An answer nobody asked for is ignored.
 */
void core_line_done(struct Core *core, BOOL done)
{
    LineDone next = core->lineDone;

    if (next != NULL)
    {
        core->lineDone = NULL;
        next(core, done);
    }
}

/**
 * core_info() - Copy out what is known about the controller.
 * @core: the core
 * @info: where to
 */
void core_info(const struct Core *core, struct CoreInfo *info)
{
    const struct Adapter *adapter = &core->adapter;

    info->state = adapter->state;
    info->degraded = adapter->degraded;
    info->hciVersion = adapter->hciVersion;
    info->lmpVersion = adapter->lmpVersion;
    info->hciRevision = adapter->hciRevision;
    info->lmpSubversion = adapter->lmpSubversion;
    info->manufacturer = adapter->manufacturer;
    info->aclLength = adapter->aclLength;
    info->aclPackets = adapter->aclPackets;
    info->address = adapter->address;
    core_copy(info->features, adapter->features, sizeof(info->features));
    info->setup = core->bringup.module != NULL ? core->bringup.module->name : NULL;
    info->le = core->adapter.le;
}

/**
 * core_set_name() - Set the name other devices see.
 * @core: the core
 * @name: the name in UTF-8; at most 248 octets are kept
 */
void core_set_name(struct Core *core, const char *name)
{
    core_copy_text(core->wanted.name, sizeof(core->wanted.name), name);
    if (core->adapter.state == CORE_STATE_RUNNING)
    {
        bringup_write_name(core);
    }
}

/**
 * core_set_class() - Set the class of device other devices see.
 * @core: the core
 * @classOfDevice: the 24-bit class
 */
void core_set_class(struct Core *core, ULONG classOfDevice)
{
    for (ULONG index = 0; index < HCI_CLASS_SIZE; index++)
    {
        core->wanted.classOfDevice[index] = (UBYTE)(classOfDevice >> (index * OCTET_BITS));
    }
    if (core->adapter.state == CORE_STATE_RUNNING)
    {
        bringup_write_class(core);
    }
}

/**
 * core_set_scan() - Set whether other devices can connect to and find this one.
 * @core: the core
 * @connectable: page scan on
 * @discoverable: inquiry scan on
 */
void core_set_scan(struct Core *core, BOOL connectable, BOOL discoverable)
{
    core->wanted.scan = (UBYTE)((connectable ? HCI_SCAN_PAGE : HCI_SCAN_NONE) |
                                (discoverable ? HCI_SCAN_INQUIRY : HCI_SCAN_NONE));
    if (core->adapter.state == CORE_STATE_RUNNING)
    {
        bringup_write_scan(core);
    }
}
