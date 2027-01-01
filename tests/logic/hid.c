/* SPDX-License-Identifier: MPL-2.0 */
/*
 * hid.c - the logic program for the HID host (tests/README.md): the host
 * (hid/host.h) with a scripted platform around it, time moved by hand.
 *
 *     LogicHid @<file>       the steps, one a line, from a file
 *     LogicHid <step>...     or as arguments
 *
 * Numbers are decimal or 0x hexadecimal; octets are hexadecimal pairs and
 * are handed to the host in a buffer of exactly their size, so that a
 * read past them is the host build's to find. Each step, then the state
 * after it as step.N.*:
 *
 *     present=<device>[:<hex>]     hid_host_present(), with the block kept with the bond or none
 *     gone=<device>                hid_host_gone()
 *     services=<device>:<hex>      hid_host_services() with a query's answer
 *     no_services=<device>         hid_host_services() for a query that failed
 *     unplug=<device>              hid_host_unplug()
 *     stop                         hid_host_stop()
 *     opened=<channel>,<mtu>       hid_host_channel_opened()
 *     incoming=<device>,<psm>,<channel>,<mtu>   hid_host_channel_incoming()
 *     closed=<channel>             hid_host_channel_closed()
 *     data=<channel>:<hex>         hid_host_channel_data(); no octets for an empty message
 *     writable=<channel>           hid_host_channel_writable()
 *     leds=<mask>                  hid_host_leds()
 *     tick=<ms>                    move the time on and hid_host_time()
 *     full=<n>                     the platform's send has no room for the next n messages
 *     broken=<n>                   the platform's send refuses the next n messages for good
 *     no_open=<n>                  the platform cannot open the next n channels
 *     no_query=<n>                 the platform cannot ask for the next n service records
 *     gatt_present=<device>[:<hex>]   hid_host_gatt_present(), with the LE block kept with the bond or none
 *     answer[=<hex>]               hid_host_gatt_done() of the oldest request not yet answered, with
 *                                  HID_HOST_GATT_OK and its result (below)
 *     answer_error=<code>          the same with HID_HOST_GATT_ERROR and an attribute protocol error code
 *     answer_failed                the same with HID_HOST_GATT_FAILED
 *     answer_lost                  the same with HID_HOST_GATT_LINK_LOST
 *     gatt_done=<request>,<status>,<code>[:<hex>]   hid_host_gatt_done() as it is given, the octets raw
 *     gatt_value=<device>,<handle>:<hex>   hid_host_gatt_value()
 *     no_gatt=<n>                  the platform cannot make the next n GATT requests
 *     device=<index>               hid_host_device() as step.N.device.*
 *     key=<usage>                  amiga_key_code() and amiga_key_qualifier() as step.N.key.*
 *     consumer_key=<usage>         amiga_consumer_code() as step.N.consumer_key.code
 *     typed=<code>,<qualifier>     typing_sent() (hid/typing.h)
 *     hold=<usage>,<delay>,<period>   typing_hold()
 *     release=<usage>              typing_release()
 *     repeat                       typing_repeat() as step.N.typing.repeat
 *
 * Each of the last four prints the typing after it as step.N.typing.*: wait
 * (typing_wait()), held (the key's usage ID) and before.K.code and
 * before.K.qualifier, the last key first.
 *
 * The result of a search is written as its entries, every number
 * big-endian, and handed to the host as the arrays of host.h: a service
 * is its first and last handle and its UUID (20 octets), a characteristic
 * its declaration's and value's handle, its properties, an octet 0 and
 * its UUID (22), a descriptor its handle and its UUID (18). A read's
 * result is the value as it is.
 *
 * After each step: wait (hid_host_wait()), devices (how many the host
 * serves), pending (the GATT requests not yet answered), and what the
 * host called in the step, in order, as call.K:
 *
 *     query <device>
 *     open <device> <psm> <security> <channel>     the channel the platform gave, 0 for none
 *     close <channel>
 *     send <channel> <hex>
 *     store <device> <length>      the block itself as block.K, 64 octets each
 *     notify <device> ready|ended|refused|unplugged
 *     key <device> <usage> down|up
 *     consumer <device> <usage> down|up
 *     buttons <device> <mask>
 *     motion <device> <dx> <dy> <wheel> <pan>
 *     gatt <device> services <first> <last> <uuid>   with " none" when the platform could not ask
 *     gatt <device> characteristics|descriptors <first> <last>
 *     gatt <device> read <handle>
 *     gatt <device> write|command <handle> <hex>
 *     subscribe <device> <first> <last>
 *
 * The platform numbers its GATT requests from FIRST_REQUEST, one more for
 * each it makes.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "hid/amiga_keys.h"
#include "hid/host.h"
#include "hid/typing.h"

#define CALLS_MAX 600u          /* the host's calls kept for one step */
#define CALL_TEXT 200u          /* one call as text */
#define SEND_SHOWN 80u          /* octets of a sent message that are printed */
#define CHUNK_OCTETS 64u        /* octets of a block printed on one line */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* the value no hexadecimal digit has */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define FIRST_CHANNEL 100u      /* the first channel the platform gives the host */
#define NUMBERS_TEXT 64u        /* the numbers before a step's ':' */
#define SCRIPT_STEPS_MAX 2048   /* steps in a script file */
#define FIRST_REQUEST 1000u     /* the first GATT request number the platform gives the host */
#define PENDING_MAX 64u         /* GATT requests not yet answered that the platform keeps */
#define SERVICE_ENTRY 20u       /* a service in a script: first, last, UUID */
#define CHARACTERISTIC_ENTRY 22u /* a characteristic: handle, value, properties, 0, UUID */
#define DESCRIPTOR_ENTRY 18u    /* a descriptor: handle, UUID */
#define UUID_OFFSET_SERVICE 4u  /* where a service's UUID starts in its entry */
#define UUID_OFFSET_CHARACTERISTIC 6u /* a characteristic's */
#define UUID_OFFSET_DESCRIPTOR 2u /* a descriptor's */
#define PROPERTIES_OFFSET 4u    /* where a characteristic's properties are in its entry */
#define WORD_BITS 8u            /* the shift of a big-endian 16-bit number's first octet */

/* A GATT request the platform made and that is not answered yet. */
struct Pending
{
    ULONG number; /* its number */
    UBYTE kind;   /* enum HidHostGattKind */
};

/* The program's state. */
struct Program
{
    struct HidHost *host;                    /* the host under test */
    ULONG now;                               /* the time */
    struct Typing typing;                    /* the keys typed, apart from the host */
    ULONG nextChannel;                       /* the next channel open() gives */
    ULONG full;                              /* messages send() still has no room for */
    ULONG broken;                            /* messages send() still refuses for good */
    ULONG noOpen;                            /* channels open() still cannot open */
    ULONG noQuery;                           /* records query() still cannot ask for */
    ULONG noGatt;                            /* GATT requests gatt() still cannot make */
    ULONG nextRequest;                       /* the number the next GATT request gets */
    ULONG pendingCount;                      /* the GATT requests not yet answered */
    struct Pending pending[PENDING_MAX];     /* them, oldest first */
    ULONG callCount;                         /* the calls of this step */
    ULONG blockLength;                       /* the last block stored in this step */
    BOOL  stored;                            /* a block was stored in this step */
    char  calls[CALLS_MAX][CALL_TEXT];       /* the calls, as text */
    UBYTE block[HID_HOST_BLOCK_MAX];         /* the last block stored */
};

static struct Program program;

static void record(struct Program *state, const char *format, ...) __attribute__((format(printf, 2, 3)));

/**
 * record() - Keep one of the host's calls for the step's state.
 * @state: the program
 * @format: printf's format
 */
static void record(struct Program *state, const char *format, ...)
{
    va_list arguments;

    if (state->callCount == CALLS_MAX)
    {
        return;
    }
    va_start(arguments, format);
    vsnprintf(state->calls[state->callCount++], CALL_TEXT, format, arguments);
    va_end(arguments);
}

/**
 * format_hex() - Write octets as hexadecimal pairs.
 * @text: room for two characters an octet and a NUL
 * @data: the octets
 * @length: how many
 */
static void format_hex(char *text, const UBYTE *data, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        sprintf(text + index * HEX_PER_OCTET, "%02x", data[index]);
    }
    text[length * HEX_PER_OCTET] = '\0';
}

/**
 * hex_value() - The value of a hexadecimal digit.
 * @digit: the character
 *
 * Return: 0 to 15, or HEX_BASE for a character that is no digit.
 */
static ULONG hex_value(char digit)
{
    if (digit >= '0' && digit <= '9')
    {
        return (ULONG)(digit - '0');
    }
    if (digit >= 'a' && digit <= 'f')
    {
        return (ULONG)(digit - 'a') + LETTER_DIGIT_BASE;
    }
    if (digit >= 'A' && digit <= 'F')
    {
        return (ULONG)(digit - 'A') + LETTER_DIGIT_BASE;
    }

    return HEX_BASE;
}

/**
 * read_octets() - Read hexadecimal pairs into a buffer of exactly their size.
 * @text: the pairs, possibly none
 * @length: where the number of octets goes
 *
 * Return: the buffer, to be freed; NULL for a text that is not whole octets, or without memory.
 */
static UBYTE *read_octets(const char *text, ULONG *length)
{
    ULONG digits = (ULONG)strlen(text);
    UBYTE *octets = digits % HEX_PER_OCTET == 0 ? malloc(digits > 0 ? digits / HEX_PER_OCTET : 1) : NULL;

    for (ULONG index = 0; octets != NULL && index < digits; index += HEX_PER_OCTET)
    {
        ULONG high = hex_value(text[index]);
        ULONG low = hex_value(text[index + 1]);

        if (high == HEX_BASE || low == HEX_BASE)
        {
            free(octets);
            return NULL;
        }
        octets[index / HEX_PER_OCTET] = (UBYTE)((high << NIBBLE_BITS) | low);
    }
    *length = digits / HEX_PER_OCTET;

    return octets;
}

/**
 * split_operands() - Read the numbers before a step's ':' and find what follows it.
 * @operands: <number>[,<number>...][:<rest>]
 * @numbers: where the numbers go
 * @count: how many there must be
 * @rest: where the text behind the ':' goes, NULL when there is no ':'
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL split_operands(const char *operands, ULONG *numbers, ULONG count, const char **rest)
{
    char text[NUMBERS_TEXT];
    const char *colon = operands != NULL ? strchr(operands, ':') : NULL;
    size_t length = colon != NULL ? (size_t)(colon - operands) : 0;

    *rest = colon != NULL ? colon + 1 : NULL;
    if (colon == NULL)
    {
        return logic_numbers(operands, numbers, count);
    }
    if (length >= sizeof(text))
    {
        return FALSE;
    }
    memcpy(text, operands, length);
    text[length] = '\0';

    return logic_numbers(text, numbers, count);
}

/**
 * platform_query() - struct HidHostOps.query: ask for a device's service records.
 * @context: the program
 * @device: the device
 *
 * Return: FALSE while the script says the platform cannot ask.
 */
static BOOL platform_query(APTR context, ULONG device)
{
    struct Program *state = context;

    record(state, "query %lu", (unsigned long)device);
    if (state->noQuery > 0)
    {
        state->noQuery--;
        return FALSE;
    }

    return TRUE;
}

/**
 * platform_open() - struct HidHostOps.open: open a channel.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: what the channel needs
 *
 * Return: the channel; HID_HOST_CHANNEL_NONE while the script says the platform cannot open one.
 */
static ULONG platform_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Program *state = context;
    ULONG channel = HID_HOST_CHANNEL_NONE;

    if (state->noOpen > 0)
    {
        state->noOpen--;
    }
    else
    {
        channel = state->nextChannel++;
    }
    record(state, "open %lu %u %u %lu", (unsigned long)device, psm, security, (unsigned long)channel);

    return channel;
}

/**
 * platform_close() - struct HidHostOps.close: close a channel.
 * @context: the program
 * @channel: the channel
 */
static void platform_close(APTR context, ULONG channel)
{
    record(context, "close %lu", (unsigned long)channel);
}

/**
 * platform_send() - struct HidHostOps.send: send a message.
 * @context: the program
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * Return: an enum HidHostSend, as the script says.
 */
static UBYTE platform_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    struct Program *state = context;
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];

    format_hex(hex, data, length < SEND_SHOWN ? length : SEND_SHOWN);
    if (state->full > 0)
    {
        state->full--;
        record(state, "full %lu %s", (unsigned long)channel, hex);
        return HID_HOST_SEND_FULL;
    }
    if (state->broken > 0)
    {
        state->broken--;
        record(state, "broken %lu %s", (unsigned long)channel, hex);
        return HID_HOST_SEND_FAILED;
    }
    record(state, "send %lu %s", (unsigned long)channel, hex);

    return HID_HOST_SEND_DONE;
}

/**
 * platform_store() - struct HidHostOps.store: keep a block with a device's bond.
 * @context: the program
 * @device: the device
 * @block: the block
 * @length: its length in octets, 0 to remove it
 */
static void platform_store(APTR context, ULONG device, const UBYTE *block, ULONG length)
{
    struct Program *state = context;

    record(state, "store %lu %lu", (unsigned long)device, (unsigned long)length);
    if (length <= sizeof(state->block))
    {
        if (length > 0)
        {
            memcpy(state->block, block, length);
        }
        state->blockLength = length;
        state->stored = TRUE;
    }
}

/**
 * platform_notify() - struct HidHostOps.notify: something happened to a device.
 * @context: the program
 * @device: the device
 * @notice: an enum HidHostNotice
 */
static void platform_notify(APTR context, ULONG device, UBYTE notice)
{
    static const char *const names[] = {"ready", "ended", "refused", "unplugged"};

    record(context, "notify %lu %s", (unsigned long)device, notice < LOGIC_COUNT_OF(names) ? names[notice] : "?");
}

/**
 * platform_key() - struct HidHostOps.key: a key went down or up.
 * @context: the program
 * @device: the device
 * @usage: the key's usage ID
 * @down: down, not up
 */
static void platform_key(APTR context, ULONG device, UWORD usage, BOOL down)
{
    record(context, "key %lu %u %s", (unsigned long)device, usage, down ? "down" : "up");
}

/**
 * platform_consumer() - struct HidHostOps.consumer: a consumer key went down or up.
 * @context: the program
 * @device: the device
 * @usage: the key's usage ID
 * @down: down, not up
 */
static void platform_consumer(APTR context, ULONG device, UWORD usage, BOOL down)
{
    record(context, "consumer %lu %u %s", (unsigned long)device, usage, down ? "down" : "up");
}

/**
 * platform_buttons() - struct HidHostOps.buttons: the mouse buttons changed.
 * @context: the program
 * @device: the device
 * @buttons: all of them
 */
static void platform_buttons(APTR context, ULONG device, ULONG buttons)
{
    record(context, "buttons %lu %lu", (unsigned long)device, (unsigned long)buttons);
}

/**
 * platform_motion() - struct HidHostOps.motion: the pointer or a wheel moved.
 * @context: the program
 * @device: the device
 * @dx: to the right
 * @dy: towards the user
 * @wheel: away from the user
 * @pan: to the right
 */
static void platform_motion(APTR context, ULONG device, LONG dx, LONG dy, LONG wheel, LONG pan)
{
    record(context, "motion %lu %ld %ld %ld %ld", (unsigned long)device, (long)dx, (long)dy, (long)wheel, (long)pan);
}

/**
 * format_request() - Write a GATT request as LogicHid prints it, without its device.
 * @text: room for CALL_TEXT characters
 * @request: the request
 */
static void format_request(char *text, const struct HidHostGattRequest *request)
{
    static const char *const kinds[] = {"services", "characteristics", "descriptors", "read", "write", "command"};
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];
    const char *kind = request->kind < LOGIC_COUNT_OF(kinds) ? kinds[request->kind] : "?";

    format_hex(hex, request->data, request->data != NULL && request->length < SEND_SHOWN ? request->length : 0);
    if (request->kind == HID_HOST_GATT_SERVICES)
    {
        snprintf(text, CALL_TEXT, "%s %u %u %04x", kind, request->first, request->last, request->uuid);
    }
    else if (request->kind <= HID_HOST_GATT_DESCRIPTORS)
    {
        snprintf(text, CALL_TEXT, "%s %u %u", kind, request->first, request->last);
    }
    else
    {
        snprintf(text, CALL_TEXT, "%s %u%s%s", kind, request->first, request->kind >= HID_HOST_GATT_WRITE ? " " : "",
                 hex);
    }
}

/**
 * platform_gatt() - struct HidHostOps.gatt: make a GATT request.
 * @context: the program
 * @device: the device
 * @request: the request
 *
 * Return: the request's number; HID_HOST_REQUEST_NONE while the script says the platform cannot ask.
 */
static ULONG platform_gatt(APTR context, ULONG device, const struct HidHostGattRequest *request)
{
    struct Program *state = context;
    char text[CALL_TEXT];
    BOOL asked = (BOOL)(state->noGatt == 0 && state->pendingCount < PENDING_MAX);

    format_request(text, request);
    record(state, "gatt %lu %s%s", (unsigned long)device, text, asked ? "" : " none");
    if (!asked)
    {
        if (state->noGatt > 0)
        {
            state->noGatt--;
        }
        return HID_HOST_REQUEST_NONE;
    }
    state->pending[state->pendingCount].number = state->nextRequest;
    state->pending[state->pendingCount++].kind = request->kind;

    return state->nextRequest++;
}

/**
 * platform_subscribe() - struct HidHostOps.subscribe: take an LE device's notifications.
 * @context: the program
 * @device: the device
 * @first: the first handle, 0 to end that
 * @last: the last
 */
static void platform_subscribe(APTR context, ULONG device, UWORD first, UWORD last)
{
    record(context, "subscribe %lu %u %u", (unsigned long)device, first, last);
}

static const struct HidHostOps platformOps = {
    platform_query,   platform_open, platform_close,    platform_send,    platform_store,
    platform_notify,  platform_key,  platform_consumer, platform_buttons, platform_motion,
    platform_gatt,    platform_subscribe,
};

/**
 * step_present() - hid_host_present().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>[:<hex>]
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_present(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    const char *hex;
    ULONG device;
    ULONG length = 0;
    UBYTE *block = NULL;

    (void)prefix;
    if (!split_operands(operands, &device, 1, &hex))
    {
        return FALSE;
    }
    if (hex != NULL)
    {
        block = read_octets(hex, &length);
        if (block == NULL)
        {
            return FALSE;
        }
    }
    hid_host_present(state->host, device, block, length);
    free(block);

    return TRUE;
}

/**
 * step_gone() - hid_host_gone().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gone(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG device;

    (void)prefix;
    if (!logic_numbers(operands, &device, 1))
    {
        return FALSE;
    }
    hid_host_gone(state->host, device);

    return TRUE;
}

/**
 * step_services() - hid_host_services() with an answer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_services(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    const char *hex;
    ULONG device;
    ULONG length;
    UBYTE *answer;

    (void)prefix;
    if (!split_operands(operands, &device, 1, &hex) || hex == NULL)
    {
        return FALSE;
    }
    answer = read_octets(hex, &length);
    if (answer == NULL)
    {
        return FALSE;
    }
    hid_host_services(state->host, device, answer, length);
    free(answer);

    return TRUE;
}

/**
 * step_no_services() - hid_host_services() for a query that failed.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_no_services(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG device;

    (void)prefix;
    if (!logic_numbers(operands, &device, 1))
    {
        return FALSE;
    }
    hid_host_services(state->host, device, NULL, 0);

    return TRUE;
}

/**
 * step_unplug() - hid_host_unplug().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_unplug(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG device;

    (void)prefix;
    if (!logic_numbers(operands, &device, 1))
    {
        return FALSE;
    }
    hid_host_unplug(state->host, device);

    return TRUE;
}

/**
 * step_stop() - hid_host_stop().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands.
 */
static BOOL step_stop(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    hid_host_stop(state->host);

    return operands == NULL;
}

/**
 * step_opened() - hid_host_channel_opened().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>,<mtu>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_opened(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    hid_host_channel_opened(state->host, numbers[0], numbers[1]);

    return TRUE;
}

/**
 * step_incoming() - hid_host_channel_incoming().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<psm>,<channel>,<mtu>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_incoming(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[4];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    hid_host_channel_incoming(state->host, numbers[0], (UWORD)numbers[1], numbers[2], numbers[3]);

    return TRUE;
}

/**
 * step_closed() - hid_host_channel_closed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_closed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG channel;

    (void)prefix;
    if (!logic_numbers(operands, &channel, 1))
    {
        return FALSE;
    }
    hid_host_channel_closed(state->host, channel);

    return TRUE;
}

/**
 * step_data() - hid_host_channel_data().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_data(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    const char *hex;
    ULONG channel;
    ULONG length;
    UBYTE *message;

    (void)prefix;
    if (!split_operands(operands, &channel, 1, &hex) || hex == NULL)
    {
        return FALSE;
    }
    message = read_octets(hex, &length);
    if (message == NULL)
    {
        return FALSE;
    }
    hid_host_channel_data(state->host, channel, message, length);
    free(message);

    return TRUE;
}

/**
 * step_writable() - hid_host_channel_writable().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_writable(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG channel;

    (void)prefix;
    if (!logic_numbers(operands, &channel, 1))
    {
        return FALSE;
    }
    hid_host_channel_writable(state->host, channel);

    return TRUE;
}

/**
 * step_leds() - hid_host_leds().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <mask>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_leds(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG leds;

    (void)prefix;
    if (!logic_numbers(operands, &leds, 1))
    {
        return FALSE;
    }
    hid_host_leds(state->host, (UBYTE)leds);

    return TRUE;
}

/**
 * step_tick() - Move the time on and tell the host.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <ms>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_tick(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG delay;

    (void)prefix;
    if (!logic_numbers(operands, &delay, 1))
    {
        return FALSE;
    }
    state->now += delay;
    hid_host_time(state->host, state->now);

    return TRUE;
}

/**
 * set_counter() - Read a step's one number into a counter of the script's.
 * @operands: <n>
 * @counter: where it goes
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL set_counter(const char *operands, ULONG *counter)
{
    return logic_numbers(operands, counter, 1);
}

/**
 * step_full() - The platform's send has no room for the next messages.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_full(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return set_counter(operands, &((struct Program *)context)->full);
}

/**
 * step_broken() - The platform's send refuses the next messages for good.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_broken(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return set_counter(operands, &((struct Program *)context)->broken);
}

/**
 * step_no_open() - The platform cannot open the next channels.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_no_open(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return set_counter(operands, &((struct Program *)context)->noOpen);
}

/**
 * step_no_query() - The platform cannot ask for the next service records.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_no_query(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return set_counter(operands, &((struct Program *)context)->noQuery);
}

/**
 * step_gatt_present() - hid_host_gatt_present().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>[:<hex>]
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gatt_present(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    const char *hex;
    ULONG device;
    ULONG length = 0;
    UBYTE *block = NULL;

    (void)prefix;
    if (!split_operands(operands, &device, 1, &hex))
    {
        return FALSE;
    }
    if (hex != NULL)
    {
        block = read_octets(hex, &length);
        if (block == NULL)
        {
            return FALSE;
        }
    }
    hid_host_gatt_present(state->host, device, block, length);
    free(block);

    return TRUE;
}

/**
 * big_word() - Read a big-endian 16-bit number.
 * @octets: its two octets
 *
 * Return: the number.
 */
static UWORD big_word(const UBYTE *octets)
{
    return (UWORD)((octets[0] << WORD_BITS) | octets[1]);
}

/**
 * entry_size() - The size of one entry of a search's result in a script.
 * @kind: the search: an enum HidHostGattKind
 *
 * Return: the entry's octets; 0 for a request that is no search.
 */
static ULONG entry_size(UBYTE kind)
{
    switch (kind)
    {
    case HID_HOST_GATT_SERVICES:
        return SERVICE_ENTRY;
    case HID_HOST_GATT_CHARACTERISTICS:
        return CHARACTERISTIC_ENTRY;
    case HID_HOST_GATT_DESCRIPTORS:
        return DESCRIPTOR_ENTRY;
    default:
        return 0;
    }
}

/**
 * convert_entry() - Turn one entry of a search's result into the host's structure.
 * @kind: the search: an enum HidHostGattKind
 * @entry: the entry as the script writes it
 * @results: the array of the host's structures
 * @index: which one
 */
static void convert_entry(UBYTE kind, const UBYTE *entry, UBYTE *results, ULONG index)
{
    if (kind == HID_HOST_GATT_SERVICES)
    {
        struct HidHostGattService *service = (struct HidHostGattService *)results + index;

        service->first = big_word(entry);
        service->last = big_word(entry + sizeof(UWORD));
        memcpy(service->uuid, entry + UUID_OFFSET_SERVICE, HID_HOST_UUID_SIZE);
    }
    else if (kind == HID_HOST_GATT_CHARACTERISTICS)
    {
        struct HidHostGattCharacteristic *characteristic = (struct HidHostGattCharacteristic *)results + index;

        characteristic->handle = big_word(entry);
        characteristic->value = big_word(entry + sizeof(UWORD));
        characteristic->properties = entry[PROPERTIES_OFFSET];
        characteristic->reserved = 0;
        memcpy(characteristic->uuid, entry + UUID_OFFSET_CHARACTERISTIC, HID_HOST_UUID_SIZE);
    }
    else
    {
        struct HidHostGattDescriptor *descriptor = (struct HidHostGattDescriptor *)results + index;

        descriptor->handle = big_word(entry);
        memcpy(descriptor->uuid, entry + UUID_OFFSET_DESCRIPTOR, HID_HOST_UUID_SIZE);
    }
}

/**
 * convert_result() - Turn a search's result as the script writes it into the host's arrays.
 * @kind: the request: an enum HidHostGattKind
 * @octets: the result, freed here when it is converted
 * @length: its length in octets; the converted result's length goes here
 *
 * Return: the result to hand the host, to be freed; NULL for one that is not whole entries, or without memory.
 */
static UBYTE *convert_result(UBYTE kind, UBYTE *octets, ULONG *length)
{
    static const ULONG hostSizes[] = {sizeof(struct HidHostGattService), sizeof(struct HidHostGattCharacteristic),
                                      sizeof(struct HidHostGattDescriptor)};
    ULONG size = entry_size(kind);

    if (size == 0)
    {
        return octets;
    }

    ULONG count = *length / size;
    UBYTE *results = *length % size == 0 ? malloc(count > 0 ? count * hostSizes[kind] : 1) : NULL;

    for (ULONG index = 0; results != NULL && index < count; index++)
    {
        convert_entry(kind, octets + index * size, results, index);
    }
    free(octets);
    *length = count * hostSizes[kind];

    return results;
}

/**
 * answer_oldest() - hid_host_gatt_done() of the oldest GATT request not yet answered.
 * @state: the program
 * @status: an enum HidHostGattStatus
 * @code: the attribute protocol's error code
 * @hex: the result as the script writes it, NULL for none
 *
 * Return: FALSE when no request waits, or the result does not read.
 */
static BOOL answer_oldest(struct Program *state, UBYTE status, UBYTE code, const char *hex)
{
    ULONG length = 0;
    UBYTE *result = NULL;

    if (state->pendingCount == 0)
    {
        return FALSE;
    }

    struct Pending oldest = state->pending[0];

    memmove(state->pending, state->pending + 1, (state->pendingCount - 1) * sizeof(state->pending[0]));
    state->pendingCount--;
    if (hex != NULL)
    {
        UBYTE *octets = read_octets(hex, &length);

        result = octets != NULL ? convert_result(oldest.kind, octets, &length) : NULL;
        if (result == NULL)
        {
            return FALSE;
        }
    }
    hid_host_gatt_done(state->host, oldest.number, status, code, result, length);
    free(result);

    return TRUE;
}

/**
 * step_answer() - Answer the oldest GATT request: done, with its result.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the result as hexadecimal pairs, none for an empty one
 *
 * Return: FALSE when no request waits, or the result does not read.
 */
static BOOL step_answer(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return answer_oldest(context, HID_HOST_GATT_OK, 0, operands != NULL ? operands : "");
}

/**
 * step_answer_error() - Answer the oldest GATT request with an error of the attribute protocol.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <code>
 *
 * Return: FALSE for operands that do not read, or when no request waits.
 */
static BOOL step_answer_error(void *context, const char *prefix, const char *operands)
{
    ULONG code;

    (void)prefix;

    return (BOOL)(logic_numbers(operands, &code, 1) && answer_oldest(context, HID_HOST_GATT_ERROR, (UBYTE)code, NULL));
}

/**
 * step_answer_failed() - The oldest GATT request got no usable answer.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands, or when no request waits.
 */
static BOOL step_answer_failed(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return (BOOL)(operands == NULL && answer_oldest(context, HID_HOST_GATT_FAILED, 0, NULL));
}

/**
 * step_answer_lost() - The oldest GATT request ended with the link lost.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: FALSE for operands, or when no request waits.
 */
static BOOL step_answer_lost(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return (BOOL)(operands == NULL && answer_oldest(context, HID_HOST_GATT_LINK_LOST, 0, NULL));
}

/**
 * step_gatt_done() - hid_host_gatt_done() as the script gives it.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <request>,<status>,<code>[:<hex>], the octets handed on as they are
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gatt_done(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    const char *hex;
    ULONG numbers[3];
    ULONG length = 0;
    UBYTE *result = NULL;

    (void)prefix;
    if (!split_operands(operands, numbers, LOGIC_COUNT_OF(numbers), &hex))
    {
        return FALSE;
    }
    if (hex != NULL)
    {
        result = read_octets(hex, &length);
        if (result == NULL)
        {
            return FALSE;
        }
    }
    hid_host_gatt_done(state->host, numbers[0], (UBYTE)numbers[1], (UBYTE)numbers[2], result, length);
    free(result);

    return TRUE;
}

/**
 * step_gatt_value() - hid_host_gatt_value().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<handle>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gatt_value(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    const char *hex;
    ULONG numbers[2];
    ULONG length;
    UBYTE *value;

    (void)prefix;
    if (!split_operands(operands, numbers, LOGIC_COUNT_OF(numbers), &hex) || hex == NULL)
    {
        return FALSE;
    }
    value = read_octets(hex, &length);
    if (value == NULL)
    {
        return FALSE;
    }
    hid_host_gatt_value(state->host, numbers[0], (UWORD)numbers[1], value, length);
    free(value);

    return TRUE;
}

/**
 * step_no_gatt() - The platform cannot make the next GATT requests.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_no_gatt(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return set_counter(operands, &((struct Program *)context)->noGatt);
}

/**
 * step_device() - Print hid_host_device().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <index>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_device(void *context, const char *prefix, const char *operands)
{
    static const char *const states[] = {"query", "waiting", "connecting", "running", "refused"};
    struct Program *state = context;
    struct HidHostDeviceInfo info;
    ULONG index;

    if (!logic_numbers(operands, &index, 1))
    {
        return FALSE;
    }
    memset(&info, 0, sizeof(info));

    BOOL found = hid_host_device(state->host, index, &info);

    logic_print_flag(prefix, ".device.found", found);
    if (found)
    {
        logic_print_number(prefix, ".device.id", info.device);
        logic_print_text(prefix, ".device.state", info.state < LOGIC_COUNT_OF(states) ? states[info.state] : "?");
        logic_print_number(prefix, ".device.control", info.control);
        logic_print_number(prefix, ".device.interrupt", info.interrupt);
        logic_print_number(prefix, ".device.flags", info.flags);
        logic_print_number(prefix, ".device.subclass", info.subclass);
        logic_print_number(prefix, ".device.country", info.country);
        logic_print_number(prefix, ".device.parser_version", info.parserVersion);
    }

    return TRUE;
}

/**
 * step_key() - Print a key's Amiga raw key code and qualifier.
 * @context: the program, unused
 * @prefix: the step's prefix
 * @operands: <usage>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_key(void *context, const char *prefix, const char *operands)
{
    ULONG usage;

    (void)context;
    if (!logic_numbers(operands, &usage, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".key.code", amiga_key_code((UWORD)usage));
    logic_print_number(prefix, ".key.qualifier", amiga_key_qualifier((UWORD)usage));

    return TRUE;
}

/**
 * step_consumer_key() - Print a consumer key's Amiga raw key code.
 * @context: the program, unused
 * @prefix: the step's prefix
 * @operands: <usage>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_consumer_key(void *context, const char *prefix, const char *operands)
{
    ULONG usage;

    (void)context;
    if (!logic_numbers(operands, &usage, 1))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".consumer_key.code", amiga_consumer_code((UWORD)usage));

    return TRUE;
}

/**
 * print_typing() - Print the keys typed before and the key held.
 * @state: the program
 * @prefix: the step's prefix
 */
static void print_typing(const struct Program *state, const char *prefix)
{
    char key[LOGIC_KEY_TEXT];

    logic_print_number(prefix, ".typing.wait", typing_wait(&state->typing, state->now));
    logic_print_number(prefix, ".typing.held", state->typing.held);
    for (ULONG index = 0; index < TYPING_KEYS_BEFORE; index++)
    {
        logic_key(key, prefix, ".typing.before.%lu", (unsigned long)index);
        logic_print_number(key, ".code", state->typing.before[index].code);
        logic_print_number(key, ".qualifier", state->typing.before[index].qualifier);
    }
}

/**
 * step_typed() - Note a key whose down event went out.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <code>,<qualifier>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_typed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG values[2];

    if (!logic_numbers(operands, values, LOGIC_COUNT_OF(values)))
    {
        return FALSE;
    }
    typing_sent(&state->typing, (UBYTE)values[0], (UBYTE)values[1]);
    print_typing(state, prefix);

    return TRUE;
}

/**
 * step_hold() - A key that repeats goes down.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <usage>,<delay>,<period>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_hold(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG values[3];

    if (!logic_numbers(operands, values, LOGIC_COUNT_OF(values)))
    {
        return FALSE;
    }
    typing_hold(&state->typing, (UWORD)values[0], state->now, values[1], values[2]);
    print_typing(state, prefix);

    return TRUE;
}

/**
 * step_release() - A key goes up.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <usage>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_release(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG usage;

    if (!logic_numbers(operands, &usage, 1))
    {
        return FALSE;
    }
    typing_release(&state->typing, (UWORD)usage);
    print_typing(state, prefix);

    return TRUE;
}

/**
 * step_repeat() - Ask whether the key held is to be sent once more.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: none
 *
 * Return: TRUE.
 */
static BOOL step_repeat(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)operands;
    logic_print_number(prefix, ".typing.repeat", typing_repeat(&state->typing, state->now) ? 1 : 0);
    print_typing(state, prefix);

    return TRUE;
}

/**
 * print_block() - Print the block stored in a step.
 * @state: the program
 * @prefix: the step's prefix
 */
static void print_block(const struct Program *state, const char *prefix)
{
    char text[CHUNK_OCTETS * HEX_PER_OCTET + 1];
    char key[LOGIC_KEY_TEXT];

    for (ULONG start = 0; start < state->blockLength; start += CHUNK_OCTETS)
    {
        ULONG count = state->blockLength - start < CHUNK_OCTETS ? state->blockLength - start : CHUNK_OCTETS;

        format_hex(text, state->block + start, count);
        logic_key(key, prefix, ".block.%lu", (unsigned long)(start / CHUNK_OCTETS));
        kv_str(key, text);
    }
}

/**
 * print_state() - Print the state after a step, and forget the step's calls.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    struct Program *state = (struct Program *)context;
    struct HidHostDeviceInfo info;
    char key[LOGIC_KEY_TEXT];
    ULONG devices = 0;

    while (hid_host_device(state->host, devices, &info))
    {
        devices++;
    }
    logic_print_number(prefix, ".wait", hid_host_wait(state->host));
    logic_print_number(prefix, ".devices", devices);
    logic_print_number(prefix, ".pending", state->pendingCount);
    for (ULONG index = 0; index < state->callCount; index++)
    {
        logic_key(key, prefix, ".call.%lu", (unsigned long)index);
        kv_str(key, state->calls[index]);
    }
    if (state->stored)
    {
        print_block(state, prefix);
    }
    state->callCount = 0;
    state->stored = FALSE;
}

static const struct LogicStep steps[] = {
    {"present", step_present},
    {"gone", step_gone},
    {"services", step_services},
    {"no_services", step_no_services},
    {"unplug", step_unplug},
    {"stop", step_stop},
    {"opened", step_opened},
    {"incoming", step_incoming},
    {"closed", step_closed},
    {"data", step_data},
    {"writable", step_writable},
    {"leds", step_leds},
    {"tick", step_tick},
    {"full", step_full},
    {"broken", step_broken},
    {"no_open", step_no_open},
    {"no_query", step_no_query},
    {"gatt_present", step_gatt_present},
    {"answer", step_answer},
    {"answer_error", step_answer_error},
    {"answer_failed", step_answer_failed},
    {"answer_lost", step_answer_lost},
    {"gatt_done", step_gatt_done},
    {"gatt_value", step_gatt_value},
    {"no_gatt", step_no_gatt},
    {"device", step_device},
    {"key", step_key},
    {"consumer_key", step_consumer_key},
    {"typed", step_typed},
    {"hold", step_hold},
    {"release", step_release},
    {"repeat", step_repeat},
};

static const struct LogicProgram logicProgram = {"hid", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * read_script() - Read a script file's lines as arguments.
 * @name: the file's name
 * @arguments: where the arguments go, from index 1
 * @max: how many fit there
 *
 * Return: the argument count with the program's name, 0 when the file cannot be read.
 */
static int read_script(const char *name, char **arguments, int max)
{
    FILE *file = fopen(name, "rb");
    long size = 0;
    char *text;
    int count = 1;

    if (file == NULL)
    {
        return 0;
    }
    if (fseek(file, 0, SEEK_END) == 0)
    {
        size = ftell(file);
        rewind(file);
    }
    text = size > 0 ? malloc((size_t)size + 1) : NULL;
    if (text == NULL || fread(text, 1, (size_t)size, file) != (size_t)size)
    {
        fclose(file);
        return 0;
    }
    fclose(file);
    text[size] = '\0';
    for (char *line = strtok(text, "\r\n"); line != NULL && count < max; line = strtok(NULL, "\r\n"))
    {
        arguments[count++] = line;
    }

    return count;
}

/**
 * main() - Take the steps.
 * @argc: the argument count
 * @argv: the steps, or @<file> naming a file of them
 *
 * Return: logic_main()'s return code; KV_RC_ENVIRONMENT without a readable script or without memory.
 */
int main(int argc, char **argv)
{
    static char *script[SCRIPT_STEPS_MAX];

    if (argc == 2 && argv[1][0] == '@')
    {
        script[0] = argv[0];
        argc = read_script(argv[1] + 1, script, SCRIPT_STEPS_MAX);
        argv = script;
    }
    program.host = malloc(hid_host_size());
    program.nextChannel = FIRST_CHANNEL;
    program.nextRequest = FIRST_REQUEST;
    if (argc == 0 || program.host == NULL)
    {
        kv_begin("hid");
        kv_environment("the script cannot be read, or there is no memory");
        return kv_end(KV_RC_ENVIRONMENT);
    }
    hid_host_init(program.host, &platformOps, &program, program.now);

    return logic_main(&logicProgram, &program, argc, argv);
}
