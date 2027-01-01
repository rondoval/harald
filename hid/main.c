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
 * as it repeats its own keyboard's. An input.device without that command
 * (before AmigaOS 3.2) gets them with IND_WRITEEVENT, and what it then
 * leaves undone, dead keys and the repeat, is done here (hid/typing.h), at
 * the delay and rate of the system's preferences. Either way a key-up that
 * comes late would repeat
 * the key in the meantime: the program runs above the busy programs it
 * could be starved by. A key without an Amiga code is never sent.
 */

#include <devices/input.h>
#include <devices/inputevent.h>
#include <devices/newstyle.h>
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
#include "hid/typing.h"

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
#define ADDEVENT_VERSION 47           /* the oldest input.device that may know IND_ADDEVENT */
#define REPEAT_DELAY_DEFAULT 500u     /* milliseconds before a key repeats, when the preferences give none */
#define REPEAT_PERIOD_DEFAULT 50u     /* milliseconds between repeats, when the preferences give none */

static const char version[] __attribute__((used)) = "$VER: HaraldHID " TOOL_VERSION;

_Static_assert(TYPING_WAIT_FOREVER == HID_HOST_WAIT_FOREVER, "wait forever");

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
struct IntuitionBase *IntuitionBase; /* open only where the program repeats the keys itself */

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
    BOOL                addEvent;                  /* input.device has IND_ADDEVENT */
    struct Typing       typing;                    /* without it: the keys before, and the one that repeats */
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
 * service_raw_key() - Send a raw key that never repeats, going down or up.
 * @service: the program
 * @code: the Amiga raw key code
 * @down: down, not up
 */
static void service_raw_key(struct Service *service, UBYTE code, BOOL down)
{
    struct InputEvent event = {0};

    event.ie_Class = IECLASS_RAWKEY;
    event.ie_Code = (UWORD)(code | (down ? 0 : IECODE_UP_PREFIX));
    service_event(service, IND_WRITEEVENT, &event);
}

/**
 * service_key() - Send a key of a keyboard going down or up, or its repeat.
 * @service: the program
 * @usage: the key's usage ID, one with an Amiga raw key code
 * @down: down, not up
 * @repeat: IEQUALIFIER_REPEAT for a repeat, else 0
 *
 * An input.device without IND_ADDEVENT is told the keys typed before, as
 * it does not note them itself.
 */
static void service_key(struct Service *service, UWORD usage, BOOL down, UWORD repeat)
{
    struct InputEvent event = {0};
    const struct TypedKey *before = service->typing.before;
    UBYTE code = amiga_key_code(usage);
    UWORD qualifier = amiga_key_qualifier(usage);
    BOOL typed = (BOOL)(!service->addEvent && down && !(qualifier & AMIGA_QUALIFIER_HELD));

    event.ie_Class = IECLASS_RAWKEY;
    event.ie_Code = (UWORD)(code | (down ? 0 : IECODE_UP_PREFIX));
    event.ie_Qualifier = (UWORD)((qualifier & ~AMIGA_QUALIFIER_HELD) | repeat);
    if (typed)
    {
        event.ie_Prev1DownCode = before[0].code;
        event.ie_Prev1DownQual = before[0].qualifier;
        event.ie_Prev2DownCode = before[1].code;
        event.ie_Prev2DownQual = before[1].qualifier;
    }
    service_event(service, service->addEvent ? IND_ADDEVENT : IND_WRITEEVENT, &event);
    if (typed && repeat == 0)
    {
        typing_sent(&service->typing, code, (UBYTE)service->qualifiers);
    }
}

/**
 * preferred_ms() - A time of the preferences in milliseconds.
 * @time: the time
 * @otherwise: what to take when it is nothing
 *
 * Return: milliseconds.
 */
static ULONG preferred_ms(const struct timeval *time, ULONG otherwise)
{
    ULONG wanted = time->tv_secs * MILLISECONDS + time->tv_micro / MILLISECONDS;

    return wanted != 0 ? wanted : otherwise;
}

/**
 * service_hold() - A key went down or up: where input.device does not repeat it, start or end its repeat here.
 * @service: the program
 * @usage: the key's usage ID
 * @down: down, not up
 *
 * The delay and the rate are the system's preferences. Qualifiers do not
 * repeat, and leave the key that does alone.
 */
static void service_hold(struct Service *service, UWORD usage, BOOL down)
{
    struct Preferences preferences = {0};

    if (service->addEvent)
    {
        return;
    }
    if (!down)
    {
        typing_release(&service->typing, usage);
        return;
    }
    if (amiga_key_qualifier(usage) & AMIGA_QUALIFIER_HELD)
    {
        return;
    }
    if (IntuitionBase != NULL)
    {
        (void)GetPrefs(&preferences, sizeof(preferences));
    }
    typing_hold(&service->typing, usage, service_now(), preferred_ms(&preferences.KeyRptDelay, REPEAT_DELAY_DEFAULT),
                preferred_ms(&preferences.KeyRptSpeed, REPEAT_PERIOD_DEFAULT));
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
    service_raw_key(service, amiga_key_code(USAGE_CAPS_LOCK), service->capsLock);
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
    UWORD held = amiga_key_qualifier(usage) & AMIGA_QUALIFIER_HELD;

    (void)device;
    if (usage == USAGE_CAPS_LOCK)
    {
        service->capsPressed = (BOOL)(service->capsPressed || down);
        return;
    }
    if (amiga_key_code(usage) == AMIGA_KEY_NONE)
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
    service_key(service, usage, down, 0);
    service_hold(service, usage, down);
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
        service_raw_key(service, code, down);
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
        service_raw_key(service, code, TRUE);
        service_raw_key(service, code, FALSE);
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
 * service_arm() - Ask the timer for the host's next timeout, or the next repeat of a key when that is sooner.
 * @service: the program
 */
static void service_arm(struct Service *service)
{
    ULONG host = hid_host_wait(service->host);
    ULONG repeat = typing_wait(&service->typing, service_now());
    ULONG wait = host < repeat ? host : repeat;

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

    while (!service->quit)
    {
        struct Message *message;

        service_arm(service);

        ULONG signals = Wait(events | timer | SIGBREAKF_CTRL_C);

        if ((signals & timer) && service->timerArmed && CheckIO((struct IORequest *)service->timer) != NULL)
        {
            (void)WaitIO((struct IORequest *)service->timer);
            service->timerArmed = FALSE;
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
        if (typing_repeat(&service->typing, service_now()))     /* after the events: a key that went up is none */
        {
            service_key(service, service->typing.held, TRUE, IEQUALIFIER_REPEAT);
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
 * service_has_add_event() - Whether input.device knows IND_ADDEVENT.
 * @input: a request of it, idle
 *
 * The device is asked for its commands: a replacement for the 68k, version
 * 50, has another command under that number, with which a key repeats for
 * ever. One older than V47 is not asked; it cannot have it.
 *
 * Return: TRUE when the device lists the command.
 */
static BOOL service_has_add_event(struct IOStdReq *input)
{
    struct NSDeviceQueryResult result = {0};

    if (input->io_Device->dd_Library.lib_Version < ADDEVENT_VERSION)
    {
        return FALSE;
    }
    input->io_Command = NSCMD_DEVICEQUERY;
    input->io_Data = &result;
    input->io_Length = sizeof(result);
    input->io_Actual = 0;
    if (DoIO((struct IORequest *)input) != 0 || input->io_Actual < sizeof(result) ||
        result.nsdqr_SupportedCommands == NULL)
    {
        return FALSE;
    }
    for (const UWORD *command = result.nsdqr_SupportedCommands; *command != 0; command++)
    {
        if (*command == IND_ADDEVENT)
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * service_close() - Give back what service_open() took.
 * @service: the program
 */
static void service_close(struct Service *service)
{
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
    CloseLibrary((struct Library *)IntuitionBase);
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
    service->addEvent = service_has_add_event(service->input);
    if (!service->addEvent)
    {
        IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", 0);
    }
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
