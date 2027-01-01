/* SPDX-License-Identifier: MPL-2.0 */
/*
 * HaraldHID - the HID service: Bluetooth keyboards and mice as input.
 *
 * A client of harald.library like any other. harald start runs it from
 * DEVS:Harald/Services when the stack starts, and it ends when the stack
 * stops or on Ctrl-C. The protocol and the reading of reports are the
 * portable host's (hid/host.h); this file is its platform: the session
 * with the stack, the clock, and what the host reports as input turned
 * into input.device events. BR/EDR devices are watched by the HID
 * service's identifier and served over channels, LE devices by the HID
 * Service's and served over GATT; the host tells them apart.
 *
 * Keys go to input.device with IND_ADDEVENT, so the system repeats them
 * as it repeats its own keyboard's. An input.device older than V47
 * (before AmigaOS 3.2) does not know that command: there they go with
 * IND_WRITEEVENT, and the program repeats them itself, as the Amiga's
 * keyboard does: the last key held that is no qualifier, after the delay
 * and at the rate of the system's preferences. A key-up that comes late
 * would repeat the key in the meantime: the program runs above the busy
 * programs it could be starved by. A key without an Amiga code is never
 * sent.
 */

#include <devices/input.h>
#include <devices/inputevent.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <intuition/preferences.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>
#include <proto/intuition.h>
#include <proto/timer.h>

#include <stddef.h>
#include <string.h>

#include "hid/amiga_keys.h"
#include "hid/host.h"

#define SERVICE_PRIORITY 10           /* above the programs that fill the screen while a key is down */
#define MILLISECONDS 1000u            /* in a second; microseconds in a millisecond */
#define WHEEL_STEPS_MAX 8             /* wheel notches of one report passed on */
#define LISTENERS 2u                  /* the control and the interrupt PSM */
#define BUTTONS 3u                    /* mouse buttons the system knows */
#define RAWKEY_WHEEL_UP 0x7A          /* the wheel turned away from the user, as a raw key (the NewMouse convention) */
#define RAWKEY_WHEEL_DOWN 0x7B        /* towards the user */
#define RAWKEY_WHEEL_LEFT 0x7C        /* tilted left */
#define RAWKEY_WHEEL_RIGHT 0x7D       /* tilted right */
#define USAGE_CAPS_LOCK 0x39u         /* Keyboard page: Caps Lock */
#define INPUT_ADDEVENT_VERSION 47     /* the first input.device that knows IND_ADDEVENT */
#define REPEAT_DELAY_DEFAULT 500u     /* milliseconds before a key repeats, when the preferences give none */
#define REPEAT_PERIOD_DEFAULT 50u     /* milliseconds between repeats, when the preferences give none */

static const char version[] __attribute__((used)) = "$VER: HaraldHID " TOOL_VERSION;

/* The host's GATT numbers and results are harald.library's: they pass through unchanged. */
_Static_assert(HID_HOST_GATT_SERVICES == (ULONG)HARALD_GATT_SERVICES, "HidHostGattKind");
_Static_assert(HID_HOST_GATT_COMMAND == (ULONG)HARALD_GATT_COMMAND, "HidHostGattKind");
_Static_assert(HID_HOST_UUID_SIZE == HARALD_UUID_SIZE, "HID_HOST_UUID_SIZE");
_Static_assert(HID_HOST_BLOCK_MAX == HARALD_DEVICE_DATA_SIZE, "HID_HOST_BLOCK_MAX");
_Static_assert(sizeof(struct HidHostGattService) == sizeof(struct HaraldGattService) &&
                   offsetof(struct HidHostGattService, last) == offsetof(struct HaraldGattService, last) &&
                   offsetof(struct HidHostGattService, uuid) == offsetof(struct HaraldGattService, uuid),
               "HidHostGattService");
_Static_assert(sizeof(struct HidHostGattCharacteristic) == sizeof(struct HaraldGattCharacteristic) &&
                   offsetof(struct HidHostGattCharacteristic, value) ==
                       offsetof(struct HaraldGattCharacteristic, value) &&
                   offsetof(struct HidHostGattCharacteristic, properties) ==
                       offsetof(struct HaraldGattCharacteristic, properties) &&
                   offsetof(struct HidHostGattCharacteristic, uuid) == offsetof(struct HaraldGattCharacteristic, uuid),
               "HidHostGattCharacteristic");
_Static_assert(sizeof(struct HidHostGattDescriptor) == sizeof(struct HaraldGattDescriptor) &&
                   offsetof(struct HidHostGattDescriptor, uuid) == offsetof(struct HaraldGattDescriptor, uuid),
               "HidHostGattDescriptor");

struct Library *HaraldBase;
struct Device *TimerBase;
struct IntuitionBase *IntuitionBase;

/* A service query under way: whose answer a request number will be. */
struct Query
{
    HaraldHandle device;  /* the device asked, HARALD_HANDLE_NONE for a free slot */
    LONG         request; /* the request number */
};

/* A device's mouse buttons as last reported. */
struct Mouse
{
    HaraldHandle device;  /* the device, HARALD_HANDLE_NONE for a free slot */
    ULONG        buttons; /* its buttons: bit n - 1 for button n */
};

/* The program's own key repeat, where input.device does not repeat the keys it is given. */
struct Repeat
{
    struct MsgPort     *port;      /* the timer's reply */
    struct timerequest *timer;     /* timer.device: the next repeat */
    UWORD               qualifier; /* the qualifier bits of the key alone */
    UBYTE               code;      /* the Amiga raw key code repeating, AMIGA_KEY_NONE for none */
    BOOL                armed;     /* the timer request is under way */
};

/* Everything the program works with. */
struct Service
{
    struct MsgPort     *port;                      /* the session's events */
    struct MsgPort     *replies;                   /* the devices' replies */
    struct IOStdReq    *input;                     /* input.device */
    struct timerequest *timer;                     /* timer.device: the host's next timeout */
    struct HidHost     *host;                      /* the portable host */
    HaraldHandle        session;                   /* the session */
    HaraldHandle        listeners[LISTENERS];      /* the control PSM's, the interrupt PSM's */
    struct Query        queries[HID_HOST_DEVICES]; /* the service queries under way */
    struct Mouse        mice[HID_HOST_DEVICES];    /* the mouse buttons held */
    UWORD               qualifiers;                /* the qualifier keys and buttons held, over all devices */
    UWORD               keyCommand;                /* IND_ADDEVENT, or IND_WRITEEVENT where input.device lacks it */
    struct Repeat       repeat;                    /* the key repeat, with IND_WRITEEVENT */
    BOOL                capsLock;                  /* Caps Lock is on */
    BOOL                capsPressed;               /* Caps Lock went down: the lock changes once the host has returned */
    BOOL                timerArmed;                /* the timer request is under way */
    BOOL                quit;                      /* the program was told to end */
    UBYTE               block[HID_HOST_BLOCK_MAX]; /* a device's block, on its way to the host */
};

/**
 * service_now() - The time.
 *
 * Return: milliseconds; the number wraps.
 */
static ULONG service_now(void)
{
    struct timeval now;

    GetSysTime(&now);

    return now.tv_secs * MILLISECONDS + now.tv_micro / MILLISECONDS;
}

/**
 * service_event() - Hand one event to input.device.
 * @service: the program
 * @command: IND_ADDEVENT for a key, which the system then repeats, or IND_WRITEEVENT
 * @event: the event; its qualifiers are added here
 */
static void service_event(struct Service *service, UWORD command, struct InputEvent *event)
{
    event->ie_Qualifier |= service->qualifiers;
    service->input->io_Command = command;
    service->input->io_Data = event;
    service->input->io_Length = sizeof(*event);
    (void)DoIO((struct IORequest *)service->input);
}

/**
 * service_raw_key() - Send a raw key going down or up.
 * @service: the program
 * @code: the Amiga raw key code
 * @down: down, not up
 * @qualifier: qualifier bits of this event alone
 * @command: IND_ADDEVENT or IND_WRITEEVENT
 */
static void service_raw_key(struct Service *service, UBYTE code, BOOL down, UWORD qualifier, UWORD command)
{
    struct InputEvent event = {0};

    event.ie_Class = IECLASS_RAWKEY;
    event.ie_Code = (UWORD)(code | (down ? 0 : IECODE_UP_PREFIX));
    event.ie_Qualifier = qualifier;
    service_event(service, command, &event);
}

/**
 * repeat_times() - The delay before a key repeats and the time between repeats.
 * @delay: where the delay goes
 * @period: where the time between repeats goes
 *
 * They are the system's preferences, as Input preferences set them.
 */
static void repeat_times(struct timeval *delay, struct timeval *period)
{
    struct Preferences preferences = {0};

    (void)GetPrefs(&preferences, (WORD)sizeof(preferences));
    *delay = preferences.KeyRptDelay;
    *period = preferences.KeyRptSpeed;
    if (delay->tv_secs == 0 && delay->tv_micro == 0)
    {
        delay->tv_micro = REPEAT_DELAY_DEFAULT * MILLISECONDS;
    }
    if (period->tv_secs == 0 && period->tv_micro == 0)
    {
        period->tv_micro = REPEAT_PERIOD_DEFAULT * MILLISECONDS;
    }
}

/**
 * repeat_arm() - Ask the timer for the next repeat.
 * @repeat: the repeat, its timer idle
 * @wait: how long from now
 */
static void repeat_arm(struct Repeat *repeat, const struct timeval *wait)
{
    repeat->timer->tr_node.io_Command = TR_ADDREQUEST;
    repeat->timer->tr_time = *wait;
    SendIO((struct IORequest *)repeat->timer);
    repeat->armed = TRUE;
}

/**
 * repeat_stop() - No key repeats any more.
 * @repeat: the repeat
 */
static void repeat_stop(struct Repeat *repeat)
{
    if (repeat->armed)
    {
        AbortIO((struct IORequest *)repeat->timer);
        (void)WaitIO((struct IORequest *)repeat->timer);
        repeat->armed = FALSE;
    }
    repeat->code = AMIGA_KEY_NONE;
}

/**
 * repeat_key() - A key went down or up: start or stop its repeat.
 * @service: the program
 * @code: the key's Amiga raw key code
 * @down: down, not up
 * @qualifier: the key's own qualifier bits
 *
 * Only where input.device does not repeat (IND_WRITEEVENT). A key that
 * goes down repeats after the delay, unless it is a qualifier; the key that
 * repeats stops when it goes up, or when another one takes over.
 */
static void repeat_key(struct Service *service, UBYTE code, BOOL down, UWORD qualifier)
{
    struct Repeat *repeat = &service->repeat;
    struct timeval delay;
    struct timeval period;

    if (service->keyCommand != IND_WRITEEVENT || repeat->timer == NULL)
    {
        return;
    }
    if (down && !(qualifier & AMIGA_QUALIFIER_HELD))
    {
        repeat_stop(repeat);
        repeat->code = code;
        repeat->qualifier = qualifier;
        repeat_times(&delay, &period);
        repeat_arm(repeat, &delay);
    }
    else if (!down && code == repeat->code)
    {
        repeat_stop(repeat);
    }
}

/**
 * repeat_fire() - The repeat's timer is back: the key goes down once more.
 * @service: the program
 */
static void repeat_fire(struct Service *service)
{
    struct Repeat *repeat = &service->repeat;
    struct timeval delay;
    struct timeval period;

    if (!repeat->armed || CheckIO((struct IORequest *)repeat->timer) == NULL)
    {
        return;
    }
    (void)WaitIO((struct IORequest *)repeat->timer);
    repeat->armed = FALSE;
    if (repeat->code != AMIGA_KEY_NONE)
    {
        service_raw_key(service, repeat->code, TRUE, (UWORD)(repeat->qualifier | IEQUALIFIER_REPEAT),
                        IND_WRITEEVENT);
        repeat_times(&delay, &period);
        repeat_arm(repeat, &period);
    }
}

/**
 * service_caps_lock() - Caps Lock went down: it is a switch, as on the Amiga's keyboard.
 * @service: the program
 *
 * The key goes down when the lock comes on and up when it goes off, and
 * the keyboards' lights follow.
 */
static void service_caps_lock(struct Service *service)
{
    service->capsLock = (BOOL)!service->capsLock;
    if (service->capsLock)
    {
        service->qualifiers |= IEQUALIFIER_CAPSLOCK;
    }
    else
    {
        service->qualifiers &= (UWORD)~IEQUALIFIER_CAPSLOCK;
    }
    service_raw_key(service, amiga_key_code(USAGE_CAPS_LOCK), service->capsLock, 0, IND_WRITEEVENT);
    hid_host_leds(service->host, service->capsLock ? HID_HOST_LED_CAPS_LOCK : 0);
}

/**
 * op_key() - struct HidHostOps.key: a key went down or up.
 * @context: the program
 * @device: the device, unused
 * @usage: the key's usage ID on the Keyboard/Keypad page
 * @down: down, not up
 *
 * Caps Lock is a switch, not a key: it is noted, and the lock changes
 * after the host has returned, because its lights are set through the host.
 */
static void op_key(APTR context, ULONG device, UWORD usage, BOOL down)
{
    struct Service *service = context;
    UBYTE code = amiga_key_code(usage);
    UWORD qualifier = amiga_key_qualifier(usage);
    UWORD held = qualifier & AMIGA_QUALIFIER_HELD;

    (void)device;
    if (usage == USAGE_CAPS_LOCK)
    {
        service->capsPressed = (BOOL)(service->capsPressed || down);
        return;
    }
    if (code == AMIGA_KEY_NONE)
    {
        return;
    }
    if (down)
    {
        service->qualifiers |= held;
    }
    else
    {
        service->qualifiers &= (UWORD)~held;
    }
    service_raw_key(service, code, down, qualifier & (UWORD)~AMIGA_QUALIFIER_HELD, service->keyCommand);
    repeat_key(service, code, down, qualifier);
}

/**
 * op_consumer() - struct HidHostOps.consumer: a media key went down or up.
 * @context: the program
 * @device: the device, unused
 * @usage: the key's usage ID on the Consumer page
 * @down: down, not up
 */
static void op_consumer(APTR context, ULONG device, UWORD usage, BOOL down)
{
    struct Service *service = context;
    UBYTE code = amiga_consumer_code(usage);

    (void)device;
    if (code != AMIGA_KEY_NONE)
    {
        service_raw_key(service, code, down, 0, IND_WRITEEVENT);
    }
}

/**
 * service_mouse() - Find the slot of a device's mouse buttons, or take one.
 * @service: the program
 * @device: the device
 *
 * Return: the slot, NULL when every one is another device's.
 */
static struct Mouse *service_mouse(struct Service *service, HaraldHandle device)
{
    struct Mouse *free = NULL;

    for (ULONG index = 0; index < HID_HOST_DEVICES; index++)
    {
        struct Mouse *mouse = &service->mice[index];

        if (mouse->device == device)
        {
            return mouse;
        }
        if (mouse->buttons == 0 && free == NULL)
        {
            free = mouse;
        }
    }
    if (free != NULL)
    {
        free->device = device;
    }

    return free;
}

/**
 * service_held_buttons() - The qualifier bits of the buttons held on any mouse.
 * @service: the program
 *
 * Return: IEQUALIFIER_LEFTBUTTON, IEQUALIFIER_RBUTTON and IEQUALIFIER_MIDBUTTON bits.
 */
static UWORD service_held_buttons(const struct Service *service)
{
    static const UWORD bits[BUTTONS] = {IEQUALIFIER_LEFTBUTTON, IEQUALIFIER_RBUTTON, IEQUALIFIER_MIDBUTTON};
    UWORD held = 0;

    for (ULONG index = 0; index < HID_HOST_DEVICES; index++)
    {
        for (ULONG button = 0; button < BUTTONS; button++)
        {
            held |= (service->mice[index].buttons >> button) & 1 ? bits[button] : 0;
        }
    }

    return held;
}

/**
 * op_buttons() - struct HidHostOps.buttons: a device's mouse buttons changed.
 * @context: the program
 * @device: the device
 * @buttons: all of them, bit n - 1 for button n
 *
 * The first three are the system's left, right and middle button.
 */
static void op_buttons(APTR context, ULONG device, ULONG buttons)
{
    static const UWORD codes[BUTTONS] = {IECODE_LBUTTON, IECODE_RBUTTON, IECODE_MBUTTON};
    static const UWORD all = IEQUALIFIER_LEFTBUTTON | IEQUALIFIER_RBUTTON | IEQUALIFIER_MIDBUTTON;
    struct Service *service = context;
    struct Mouse *mouse = service_mouse(service, device);

    if (mouse == NULL)
    {
        return;
    }
    for (ULONG button = 0; button < BUTTONS; button++)
    {
        ULONG bit = 1UL << button;

        if ((mouse->buttons ^ buttons) & bit)
        {
            struct InputEvent event = {0};

            mouse->buttons ^= bit;
            service->qualifiers = (UWORD)((service->qualifiers & ~all) | service_held_buttons(service));
            event.ie_Class = IECLASS_RAWMOUSE;
            event.ie_Code = (UWORD)(codes[button] | (buttons & bit ? 0 : IECODE_UP_PREFIX));
            event.ie_Qualifier = IEQUALIFIER_RELATIVEMOUSE;
            service_event(service, IND_WRITEEVENT, &event);
        }
    }
}

/**
 * service_wheel() - Send a wheel's turn as key taps.
 * @service: the program
 * @steps: notches; positive is the first direction
 * @first: the raw key of the positive direction
 * @second: the raw key of the negative direction
 */
static void service_wheel(struct Service *service, LONG steps, UBYTE first, UBYTE second)
{
    UBYTE code = steps > 0 ? first : second;
    LONG count = steps > 0 ? steps : -steps;

    for (LONG step = 0; step < count && step < WHEEL_STEPS_MAX; step++)
    {
        service_raw_key(service, code, TRUE, 0, IND_WRITEEVENT);
        service_raw_key(service, code, FALSE, 0, IND_WRITEEVENT);
    }
}

/**
 * op_motion() - struct HidHostOps.motion: the pointer or a wheel moved.
 * @context: the program
 * @device: the device, unused
 * @dx: to the right
 * @dy: down the screen
 * @wheel: away from the user
 * @pan: to the right
 */
static void op_motion(APTR context, ULONG device, LONG dx, LONG dy, LONG wheel, LONG pan)
{
    struct Service *service = context;

    (void)device;
    if (dx != 0 || dy != 0)
    {
        struct InputEvent event = {0};

        event.ie_Class = IECLASS_RAWMOUSE;
        event.ie_Code = IECODE_NOBUTTON;
        event.ie_Qualifier = IEQUALIFIER_RELATIVEMOUSE;
        event.ie_X = (WORD)dx;
        event.ie_Y = (WORD)dy;
        service_event(service, IND_WRITEEVENT, &event);
    }
    service_wheel(service, wheel, RAWKEY_WHEEL_UP, RAWKEY_WHEEL_DOWN);
    service_wheel(service, pan, RAWKEY_WHEEL_RIGHT, RAWKEY_WHEEL_LEFT);
}

/**
 * op_query() - struct HidHostOps.query: ask a device for its HID service records.
 * @context: the program
 * @device: the device
 *
 * Return: FALSE when it could not be asked.
 */
static BOOL op_query(APTR context, ULONG device)
{
    struct Service *service = context;
    const struct HaraldUUID uuid = HARALD_UUID16(HID_HOST_SERVICE);

    for (ULONG index = 0; index < HID_HOST_DEVICES; index++)
    {
        struct Query *query = &service->queries[index];

        if (query->device == HARALD_HANDLE_NONE)
        {
            query->request = HaraldQueryServices(service->session, device, &uuid);
            if (query->request > 0)
            {
                query->device = device;
            }
            return (BOOL)(query->request > 0);
        }
    }

    return FALSE;
}

/**
 * op_open() - struct HidHostOps.open: open a channel to a device.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: an enum HaraldSecurity
 *
 * Return: the channel, HID_HOST_CHANNEL_NONE when it cannot be opened.
 */
static ULONG op_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Service *service = context;
    const struct HaraldChannelSpec spec = {psm, security, 0};
    LONG channel = HaraldOpenChannel(service->session, device, &spec);

    return channel > 0 ? (ULONG)channel : HID_HOST_CHANNEL_NONE;
}

/**
 * op_close() - struct HidHostOps.close: close a channel.
 * @context: the program, unused
 * @channel: the channel
 */
static void op_close(APTR context, ULONG channel)
{
    (void)context;
    (void)HaraldCloseChannel(channel);
}

/**
 * op_send() - struct HidHostOps.send: send one message on a channel.
 * @context: the program, unused
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * Return: an enum HidHostSend.
 */
static UBYTE op_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    LONG result = HaraldSend(channel, data, length);

    (void)context;
    if (result == HARALD_OK)
    {
        return HID_HOST_SEND_DONE;
    }

    return result == HARALD_ERROR_FULL ? HID_HOST_SEND_FULL : HID_HOST_SEND_FAILED;
}

/**
 * op_store() - struct HidHostOps.store: keep a block with a device's bond.
 * @context: the program
 * @device: the device
 * @block: the block
 * @length: its length in octets, 0 to remove it
 *
 * An LE device's block has the tag of the HID Service, a BR/EDR device's
 * that of the HID service.
 */
static void op_store(APTR context, ULONG device, const UBYTE *block, ULONG length)
{
    struct Service *service = context;
    struct HaraldDeviceInfo info;
    BOOL le = (BOOL)(HaraldGetDeviceInfo(device, &info, sizeof(info)) == HARALD_OK && (info.flags & HARALD_DEVICE_LE));

    (void)HaraldSetDeviceData(service->session, device, le ? HID_HOST_LE_SERVICE : HID_HOST_SERVICE, block, length);
}

/**
 * op_notify() - struct HidHostOps.notify: something happened to a device.
 * @context: the program
 * @device: the device
 * @notice: an enum HidHostNotice
 *
 * A device that pulled its virtual cable is forgotten.
 */
static void op_notify(APTR context, ULONG device, UBYTE notice)
{
    struct Service *service = context;

    if (notice == HID_HOST_NOTICE_UNPLUGGED)
    {
        (void)HaraldForget(service->session, device);
    }
}

/**
 * op_gatt() - struct HidHostOps.gatt: ask an LE device's attribute server.
 * @context: the program
 * @device: the device
 * @request: the request; a search for services is one for those of its uuid
 *
 * Return: the request's number, HID_HOST_REQUEST_NONE when the device cannot be asked.
 */
static ULONG op_gatt(APTR context, ULONG device, const struct HidHostGattRequest *request)
{
    struct Service *service = context;
    struct HaraldGattRequest asked = {0};
    const struct HaraldUUID uuid = HARALD_UUID16(request->uuid);

    asked.kind = request->kind;
    asked.filtered = (UBYTE)(request->kind == HID_HOST_GATT_SERVICES);
    asked.first = request->first;
    asked.last = request->last;
    asked.uuid = uuid;
    asked.data = request->data;
    asked.length = request->length;

    LONG number = HaraldGattRequest(service->session, device, &asked);

    return number > 0 ? (ULONG)number : HID_HOST_REQUEST_NONE;
}

/**
 * op_subscribe() - struct HidHostOps.subscribe: take an LE device's notifications from a range of handles.
 * @context: the program
 * @device: the device
 * @first: the first handle, 0 to end that
 * @last: the last
 */
static void op_subscribe(APTR context, ULONG device, UWORD first, UWORD last)
{
    struct Service *service = context;

    (void)HaraldGattNotify(service->session, device, first, last);
}

static const struct HidHostOps serviceOps = {op_query,  op_open,  op_close,    op_send,    op_store,
                                             op_notify, op_key,   op_consumer, op_buttons, op_motion,
                                             op_gatt,   op_subscribe};

/**
 * service_block() - Read the block kept with a device's bond.
 * @service: the program
 * @device: the device
 * @tag: the block's tag
 *
 * Return: its length in octets; 0 when there is none, or it does not fit service->block.
 */
static ULONG service_block(struct Service *service, HaraldHandle device, ULONG tag)
{
    LONG length = HaraldGetDeviceData(service->session, device, tag, service->block, sizeof(service->block));

    return length > 0 && (ULONG)length <= sizeof(service->block) ? (ULONG)length : 0;
}

/**
 * service_present() - A paired HID device is connected: tell the host, with the block kept for it.
 * @service: the program
 * @device: the device
 */
static void service_present(struct Service *service, HaraldHandle device)
{
    ULONG length = service_block(service, device, HID_HOST_SERVICE);

    hid_host_present(service->host, device, length > 0 ? service->block : NULL, length);
}

/**
 * service_le_present() - A paired LE device with the HID Service is connected: tell the host, with its block.
 * @service: the program
 * @device: the device
 */
static void service_le_present(struct Service *service, HaraldHandle device)
{
    ULONG length = service_block(service, device, HID_HOST_LE_SERVICE);

    hid_host_gatt_present(service->host, device, length > 0 ? service->block : NULL, length);
}

/**
 * service_gatt_status() - How a GATT request ended, in the host's words.
 * @event: its HARALD_EVENT_REQUEST_COMPLETE
 *
 * Return: an enum HidHostGattStatus.
 */
static UBYTE service_gatt_status(const struct HaraldEvent *event)
{
    if (event->error == HARALD_OK)
    {
        return HID_HOST_GATT_OK;
    }
    if (event->error != HARALD_ERROR_DEVICE)
    {
        return HID_HOST_GATT_FAILED;
    }
    if (event->status == HARALD_GATT_ERROR)
    {
        return HID_HOST_GATT_ERROR;
    }

    return event->status == HARALD_GATT_LINK_LOST ? HID_HOST_GATT_LINK_LOST : HID_HOST_GATT_FAILED;
}

/**
 * service_answer() - A request ended: give the host a service query's answer, or a GATT request's result.
 * @service: the program
 * @event: the HARALD_EVENT_REQUEST_COMPLETE
 *
 * A request that is no query of the program's goes to the host as a GATT
 * request's; the host ignores those it did not make. Its result is read
 * where the event carries it, before the event is replied.
 */
static void service_answer(struct Service *service, const struct HaraldEvent *event)
{
    for (ULONG index = 0; index < HID_HOST_DEVICES; index++)
    {
        struct Query *query = &service->queries[index];

        if (query->device != HARALD_HANDLE_NONE && query->request == event->request)
        {
            HaraldHandle device = query->device;
            LONG length = event->error == HARALD_OK ? HaraldGetServices(service->session, event->request, NULL, 0) : 0;
            UBYTE *answer = length > 0 ? AllocVec((ULONG)length, MEMF_ANY) : NULL;

            query->device = HARALD_HANDLE_NONE;
            if (answer != NULL)
            {
                (void)HaraldGetServices(service->session, event->request, answer, (ULONG)length);
            }
            hid_host_services(service->host, device, answer, answer != NULL ? (ULONG)length : 0);
            FreeVec(answer);
            return;
        }
    }
    hid_host_gatt_done(service->host, (ULONG)event->request, service_gatt_status(event), (UBYTE)event->value,
                       event->error == HARALD_OK ? event->data : NULL, event->error == HARALD_OK ? event->length : 0);
}

/**
 * service_channel_open() - A channel is open: one the host opened, or one a device opened on a listener.
 * @service: the program
 * @event: the HARALD_EVENT_CHANNEL_OPEN
 */
static void service_channel_open(struct Service *service, const struct HaraldEvent *event)
{
    if (event->listener == HARALD_HANDLE_NONE)
    {
        hid_host_channel_opened(service->host, event->channel, event->value);
        return;
    }
    service_present(service, event->device);
    hid_host_channel_incoming(service->host, event->device,
                              event->listener == service->listeners[0] ? HID_HOST_PSM_CONTROL
                                                                       : HID_HOST_PSM_INTERRUPT,
                              event->channel, event->value);
}

/**
 * service_device_changed() - A device changed: one that is no longer connected is gone for the host.
 * @service: the program
 * @device: the device
 */
static void service_device_changed(struct Service *service, HaraldHandle device)
{
    struct HaraldDeviceInfo info;

    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) != HARALD_OK || !(info.flags & HARALD_DEVICE_CONNECTED))
    {
        hid_host_gone(service->host, device);
    }
}

/**
 * service_presented() - A paired device with a watched service is connected: BR/EDR or LE, by the service.
 * @service: the program
 * @event: the HARALD_EVENT_SERVICE_PRESENT
 */
static void service_presented(struct Service *service, const struct HaraldEvent *event)
{
    if (event->value == HID_HOST_LE_SERVICE)
    {
        service_le_present(service, event->device);
    }
    else
    {
        service_present(service, event->device);
    }
}

/**
 * service_take() - Take one event of the session's.
 * @service: the program
 * @event: the event
 */
static void service_take(struct Service *service, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_SERVICE_PRESENT:
        service_presented(service, event);
        break;
    case HARALD_EVENT_DEVICE_CHANGED:
        service_device_changed(service, event->device);
        break;
    case HARALD_EVENT_REQUEST_COMPLETE:
        service_answer(service, event);
        break;
    case HARALD_EVENT_CHANNEL_OPEN:
        service_channel_open(service, event);
        break;
    case HARALD_EVENT_CHANNEL_CLOSED:
        hid_host_channel_closed(service->host, event->channel);
        break;
    case HARALD_EVENT_CHANNEL_DATA:
        hid_host_channel_data(service->host, event->channel, event->data, event->length);
        break;
    case HARALD_EVENT_CHANNEL_WRITABLE:
        hid_host_channel_writable(service->host, event->channel);
        break;
    case HARALD_EVENT_GATT_VALUE:
        hid_host_gatt_value(service->host, event->device, (UWORD)event->value, event->data, event->length);
        break;
    case HARALD_EVENT_STACK_STOPPING:
        service->quit = TRUE;
        break;
    default:
        break;
    }
}

/**
 * service_arm() - Ask the timer for the host's next timeout.
 * @service: the program
 */
static void service_arm(struct Service *service)
{
    ULONG wait = hid_host_wait(service->host);

    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
        (void)SetSignal(0, 1UL << service->replies->mp_SigBit);
        service->timerArmed = FALSE;
    }
    if (wait != HID_HOST_WAIT_FOREVER)
    {
        service->timer->tr_node.io_Command = TR_ADDREQUEST;
        service->timer->tr_time.tv_secs = wait / MILLISECONDS;
        service->timer->tr_time.tv_micro = (wait % MILLISECONDS) * MILLISECONDS;
        SendIO((struct IORequest *)service->timer);
        service->timerArmed = TRUE;
    }
}

/**
 * service_loop() - Serve until the stack stops or the user breaks.
 * @service: the program, its session open
 */
static void service_loop(struct Service *service)
{
    ULONG events = 1UL << service->port->mp_SigBit;
    ULONG timer = 1UL << service->replies->mp_SigBit;
    ULONG repeat = service->repeat.port != NULL ? 1UL << service->repeat.port->mp_SigBit : 0;

    while (!service->quit)
    {
        struct Message *message;

        service_arm(service);

        ULONG signals = Wait(events | timer | repeat | SIGBREAKF_CTRL_C);

        if ((signals & timer) && service->timerArmed && CheckIO((struct IORequest *)service->timer) != NULL)
        {
            (void)WaitIO((struct IORequest *)service->timer);
            service->timerArmed = FALSE;
        }
        if (signals & repeat)
        {
            repeat_fire(service);
        }
        hid_host_time(service->host, service_now());
        while ((message = GetMsg(service->port)) != NULL)
        {
            service_take(service, (const struct HaraldEvent *)message);
            ReplyMsg(message);
        }
        if (service->capsPressed)
        {
            service->capsPressed = FALSE;
            service_caps_lock(service);
        }
        service->quit = (BOOL)(service->quit || (signals & SIGBREAKF_CTRL_C));
    }
}

/**
 * service_serve() - Open the session, serve, and close it.
 * @service: the program, its devices open
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started or the HID PSMs are another program's.
 */
static LONG service_serve(struct Service *service)
{
    const struct HaraldUUID uuid = HARALD_UUID16(HID_HOST_SERVICE);
    const struct HaraldUUID leUuid = HARALD_UUID16(HID_HOST_LE_SERVICE);
    const struct HaraldChannelSpec control = {HID_HOST_PSM_CONTROL, HID_HOST_SECURITY, 0};
    const struct HaraldChannelSpec interrupt = {HID_HOST_PSM_INTERRUPT, HID_HOST_SECURITY, 0};
    struct Message *message;
    LONG rc = RETURN_WARN;

    service->session = HaraldOpenSession(service->port);
    if (service->session == HARALD_HANDLE_NONE)
    {
        return RETURN_WARN;
    }

    LONG first = HaraldListen(service->session, &control);
    LONG second = HaraldListen(service->session, &interrupt);

    if (first > 0 && second > 0)
    {
        service->listeners[0] = (HaraldHandle)first;
        service->listeners[1] = (HaraldHandle)second;
        hid_host_init(service->host, &serviceOps, service, service_now());
        (void)HaraldWatchService(service->session, &uuid);
        (void)HaraldWatchService(service->session, &leUuid);
        service_loop(service);
        service_arm(service);
        hid_host_stop(service->host);
        rc = RETURN_OK;
    }
    HaraldCloseSession(service->session);
    while ((message = GetMsg(service->port)) != NULL)
    {
        ReplyMsg(message);
    }

    return rc;
}

/**
 * repeat_close() - Give back what repeat_open() took.
 * @repeat: the repeat
 */
static void repeat_close(struct Repeat *repeat)
{
    if (repeat->timer != NULL && repeat->timer->tr_node.io_Device != NULL)
    {
        repeat_stop(repeat);
        CloseDevice((struct IORequest *)repeat->timer);
    }
    DeleteIORequest((struct IORequest *)repeat->timer);
    DeleteMsgPort(repeat->port);
    CloseLibrary((struct Library *)IntuitionBase);
}

/**
 * repeat_open() - Take what the key repeat needs: intuition.library for the preferences, a port and a timer.
 * @repeat: the repeat, cleared
 *
 * Without them keys do not repeat, and nothing else changes; the timer
 * request is left NULL then.
 */
static void repeat_open(struct Repeat *repeat)
{
    repeat->code = AMIGA_KEY_NONE;
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", 0);
    repeat->port = CreateMsgPort();
    if (IntuitionBase == NULL || repeat->port == NULL)
    {
        return;
    }
    repeat->timer = (struct timerequest *)CreateIORequest(repeat->port, sizeof(struct timerequest));
    if (repeat->timer != NULL && OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, (struct IORequest *)repeat->timer, 0) != 0)
    {
        DeleteIORequest((struct IORequest *)repeat->timer);
        repeat->timer = NULL;
    }
}

/**
 * service_keys() - Choose how keys go to input.device, by its version.
 * @service: the program, input.device open
 *
 * IND_ADDEVENT from V47 on, which the system repeats; IND_WRITEEVENT
 * before, with the program's own repeat.
 */
static void service_keys(struct Service *service)
{
    service->keyCommand = service->input->io_Device->dd_Library.lib_Version >= INPUT_ADDEVENT_VERSION
                              ? IND_ADDEVENT
                              : IND_WRITEEVENT;
    if (service->keyCommand == IND_WRITEEVENT)
    {
        repeat_open(&service->repeat);
    }
}

/**
 * service_close() - Give back what service_open() took.
 * @service: the program
 */
static void service_close(struct Service *service)
{
    repeat_close(&service->repeat);
    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
    }
    if (TimerBase != NULL)
    {
        CloseDevice((struct IORequest *)service->timer);
    }
    if (service->input != NULL && service->input->io_Device != NULL)
    {
        CloseDevice((struct IORequest *)service->input);
    }
    DeleteIORequest((struct IORequest *)service->timer);
    DeleteIORequest((struct IORequest *)service->input);
    DeleteMsgPort(service->replies);
    DeleteMsgPort(service->port);
    FreeVec(service->host);
    CloseLibrary(HaraldBase);
}

/**
 * service_open() - Take what the program needs: the library, its ports, input.device, timer.device, the host's memory.
 * @service: the program, cleared
 *
 * Return: FALSE when something is missing; service_close() gives back what was taken.
 */
static BOOL service_open(struct Service *service)
{
    HaraldBase = OpenLibrary((STRPTR)HARALD_NAME, 0);
    service->port = CreateMsgPort();
    service->replies = CreateMsgPort();
    service->host = AllocVec(hid_host_size(), MEMF_ANY | MEMF_CLEAR);
    if (HaraldBase == NULL || service->port == NULL || service->replies == NULL || service->host == NULL)
    {
        return FALSE;
    }
    service->input = (struct IOStdReq *)CreateIORequest(service->replies, sizeof(struct IOStdReq));
    service->timer = (struct timerequest *)CreateIORequest(service->replies, sizeof(struct timerequest));
    if (service->input == NULL || service->timer == NULL)
    {
        return FALSE;
    }
    if (OpenDevice((STRPTR)"input.device", 0, (struct IORequest *)service->input, 0) != 0)
    {
        service->input->io_Device = NULL;
        return FALSE;
    }
    service_keys(service);
    if (OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, (struct IORequest *)service->timer, 0) != 0)
    {
        return FALSE;
    }
    TimerBase = service->timer->tr_node.io_Device;

    return TRUE;
}

/**
 * main() - Serve Bluetooth keyboards and mice until the stack stops.
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started, RETURN_FAIL.
 */
int main(void)
{
    static struct Service service;
    LONG rc = RETURN_FAIL;

    if (service_open(&service))
    {
        LONG priority = SetTaskPri(FindTask(NULL), SERVICE_PRIORITY);

        rc = service_serve(&service);
        (void)SetTaskPri(FindTask(NULL), priority);
    }
    service_close(&service);

    return rc;
}
