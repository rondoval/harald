/* SPDX-License-Identifier: MPL-2.0 */
/*
 * service.c - the logic program for the audio service's decisions
 * (tests/README.md): the service (audio/service.h) with the real source,
 * remote control and player, a scripted stack around them, and time moved
 * by hand.
 *
 *     LogicService @<file>      the steps, one a line, from a file
 *     LogicService <step>...    or as arguments
 *
 * Numbers are decimal or 0x hexadecimal; octets are hexadecimal pairs and
 * are handed to the service in a buffer of exactly their size, so that a
 * read past them is the build's to find. Each step, then the state after it
 * as step.N.*. What the stack knows, which tells the service nothing by
 * itself:
 *
 *     device=<device>,<paired>,<connected>,<sink>:<address>   a device, new or changed; the flags are 0 or 1
 *     unknown=<device>             the stack does not know the device any more
 *     block=<device>:<hex>         the block kept with the device's bond; no octets for none
 *     no_open=<n>                  the stack cannot open the next n channels
 *
 * What the service is told:
 *
 *     chosen=0:<address>           audio_service_chosen()
 *     running                      audio_service_adapter_running()
 *     removed                      audio_service_adapter_removed()
 *     connected=<device>           audio_service_connected()
 *     changed=<device>             audio_service_device_changed()
 *     answer=<device>:<hex>        audio_service_answer(); no octets for a query that failed
 *     opened=<channel>,<mtu>       audio_service_channel_opened()
 *     incoming=<device>,<psm>,<channel>,<mtu>   audio_service_channel_incoming()
 *     closed=<channel>             audio_service_channel_closed()
 *     data=<channel>:<hex>         audio_service_channel_data()
 *     writable=<channel>           audio_service_channel_writable()
 *     play=<rate>                  audio_service_play()
 *     samples=<rate>,<frames>      audio_service_samples(), every sample SAMPLE
 *     pause                        audio_service_pause()
 *     volume=<volume>              audio_service_set_volume()
 *     set_sink=0:<address>         audio_service_set_sink()
 *     full=<n>                     the stack's send has no room for the next n packets
 *     tick=<ms>                    move the time on and audio_service_time()
 *     stop                         audio_service_stop()
 *
 * After each step: wait (audio_service_wait()), sink, streaming, volume and
 * volume_known (audio_service_state()), and what the service called in the
 * step, in order, as call.K; what only asks the stack is not listed:
 *
 *     store <device> <hex>
 *     choose <address>
 *     query <device>
 *     open <device> <psm> <security> <channel>     the channel the stack gave, 0 for none
 *     close <channel>
 *     send <channel> <hex>         the first SEND_SHOWN octets; "full" for a send the stack had no room for
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "audio/service.h"
#include "audio/source.h"

#define CALLS_MAX 200u          /* the service's calls kept for one step */
#define CALL_TEXT 200u          /* one call as text */
#define SEND_SHOWN 80u          /* octets of a sent packet that are printed */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* the value no hexadecimal digit has */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define FIRST_CHANNEL 100u      /* the first channel the stack gives the service */
#define NUMBERS_TEXT 64u        /* the numbers before a step's ':' */
#define SCRIPT_STEPS_MAX 2048   /* steps in a script file */
#define DEVICES_MAX 8u          /* devices the stack can know */
#define BLOCK_MAX 16u           /* the longest block kept with a bond */
#define CHANNELS 2u             /* left and right */
#define SAMPLE 8000             /* the value of every sample */

/* A device the stack knows. */
struct Known
{
    ULONG device;                    /* its number, 0 for a free entry */
    struct AudioServiceDevice facts; /* what the stack says of it */
    UBYTE block[BLOCK_MAX];          /* the block kept with its bond */
    ULONG blockLength;               /* its length, 0 for none */
};

/* The program's state. */
struct Program
{
    struct AudioService *service;        /* the service under test */
    ULONG now;                           /* the time */
    ULONG nextChannel;                   /* the next channel open() gives */
    ULONG full;                          /* packets send() still has no room for */
    ULONG noOpen;                        /* channels open() still cannot open */
    ULONG callCount;                     /* the calls of this step */
    struct Known known[DEVICES_MAX];     /* the devices the stack knows, in its order */
    char  calls[CALLS_MAX][CALL_TEXT];   /* the calls, as text */
};

static struct Program program;

static void record(struct Program *state, const char *format, ...) __attribute__((format(printf, 2, 3)));

/**
 * record() - Keep one of the service's calls for the step's state.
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
 * read_operands() - Read a step's numbers and the octets behind its ':'.
 * @operands: <number>[,<number>...]:<hex>
 * @numbers: where the numbers go
 * @count: how many there must be
 * @length: where the number of octets goes
 *
 * Return: the octets, to be freed; NULL for operands that do not read.
 */
static UBYTE *read_operands(const char *operands, ULONG *numbers, ULONG count, ULONG *length)
{
    const char *rest;

    return split_operands(operands, numbers, count, &rest) && rest != NULL ? read_octets(rest, length) : NULL;
}

/**
 * known_find() - Find a device the stack knows.
 * @state: the program
 * @device: its number; 0 finds a free entry
 *
 * Return: the entry, NULL for none.
 */
static struct Known *known_find(struct Program *state, ULONG device)
{
    for (ULONG index = 0; index < DEVICES_MAX; index++)
    {
        if (state->known[index].device == device)
        {
            return &state->known[index];
        }
    }

    return NULL;
}

/**
 * platform_devices() - struct AudioServiceOps.devices.
 * @context: the program
 * @devices: where the numbers go
 * @max: how many fit there
 *
 * Return: how many were written.
 */
static ULONG platform_devices(APTR context, ULONG *devices, ULONG max)
{
    const struct Program *state = context;
    ULONG count = 0;

    for (ULONG index = 0; index < DEVICES_MAX && count < max; index++)
    {
        if (state->known[index].device != 0)
        {
            devices[count++] = state->known[index].device;
        }
    }

    return count;
}

/**
 * platform_device() - struct AudioServiceOps.device.
 * @context: the program
 * @device: the device
 * @found: where it goes
 *
 * Return: FALSE for a device the stack does not know.
 */
static BOOL platform_device(APTR context, ULONG device, struct AudioServiceDevice *found)
{
    const struct Known *known = known_find(context, device);

    if (known == NULL)
    {
        return FALSE;
    }
    *found = known->facts;

    return TRUE;
}

/**
 * platform_load() - struct AudioServiceOps.load.
 * @context: the program
 * @device: the device
 * @block: where the block goes
 * @capacity: the room there
 *
 * Return: its length, 0 for none.
 */
static ULONG platform_load(APTR context, ULONG device, UBYTE *block, ULONG capacity)
{
    const struct Known *known = known_find(context, device);

    if (known == NULL || known->blockLength > capacity)
    {
        return 0;
    }
    memcpy(block, known->block, known->blockLength);

    return known->blockLength;
}

/**
 * platform_store() - struct AudioServiceOps.store.
 * @context: the program
 * @device: the device
 * @block: the block
 * @length: its length in octets
 */
static void platform_store(APTR context, ULONG device, const UBYTE *block, ULONG length)
{
    struct Known *known = known_find(context, device);
    char hex[BLOCK_MAX * HEX_PER_OCTET + 1];
    ULONG kept = length < BLOCK_MAX ? length : BLOCK_MAX;

    if (known != NULL)
    {
        memcpy(known->block, block, kept);
        known->blockLength = kept;
    }
    format_hex(hex, block, kept);
    record(context, "store %lu %s", (unsigned long)device, hex);
}

/**
 * platform_choose() - struct AudioServiceOps.choose.
 * @context: the program
 * @address: the address
 */
static void platform_choose(APTR context, const UBYTE *address)
{
    char hex[AUDIO_SERVICE_ADDRESS_SIZE * HEX_PER_OCTET + 1];

    format_hex(hex, address, AUDIO_SERVICE_ADDRESS_SIZE);
    record(context, "choose %s", hex);
}

/**
 * platform_query() - struct AudioServiceOps.query.
 * @context: the program
 * @device: the device
 *
 * Return: TRUE: it is asked.
 */
static BOOL platform_query(APTR context, ULONG device)
{
    record(context, "query %lu", (unsigned long)device);

    return TRUE;
}

/**
 * platform_open() - struct AudioServiceOps.open: open a channel.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: what the channel needs
 *
 * Return: the channel; AUDIO_SERVICE_NONE while the script says the stack cannot open one.
 */
static ULONG platform_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Program *state = context;
    ULONG channel = AUDIO_SERVICE_NONE;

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
 * platform_close() - struct AudioServiceOps.close.
 * @context: the program
 * @channel: the channel
 */
static void platform_close(APTR context, ULONG channel)
{
    record(context, "close %lu", (unsigned long)channel);
}

/**
 * platform_send() - struct AudioServiceOps.send.
 * @context: the program
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * Return: AUDIO_SOURCE_SEND_FULL while the script says there is no room, else AUDIO_SOURCE_SEND_DONE.
 */
static UBYTE platform_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    struct Program *state = context;
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];

    if (state->full > 0)
    {
        state->full--;
        record(state, "send %lu full", (unsigned long)channel);
        return AUDIO_SOURCE_SEND_FULL;
    }
    format_hex(hex, data, length < SEND_SHOWN ? length : SEND_SHOWN);
    record(state, "send %lu %s", (unsigned long)channel, hex);

    return AUDIO_SOURCE_SEND_DONE;
}

static const struct AudioServiceOps platformOps = {
    platform_devices, platform_device, platform_load,  platform_store, platform_choose,
    platform_query,   platform_open,   platform_close, platform_send,
};

/**
 * step_device() - The stack knows a device, or knows something new of it.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<paired>,<connected>,<sink>:<address>
 *
 * Return: FALSE for operands that do not read, or with DEVICES_MAX known.
 */
static BOOL step_device(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[4];
    ULONG length = 0;
    UBYTE *address = read_operands(operands, numbers, LOGIC_COUNT_OF(numbers), &length);
    struct Known *known = NULL;

    (void)prefix;
    if (address != NULL && length == AUDIO_SERVICE_ADDRESS_SIZE)
    {
        known = known_find(state, numbers[0]);
        known = known != NULL ? known : known_find(state, 0);
    }
    if (known != NULL)
    {
        known->device = numbers[0];
        memcpy(known->facts.address, address, AUDIO_SERVICE_ADDRESS_SIZE);
        known->facts.paired = (BOOL)(numbers[1] != 0);
        known->facts.connected = (BOOL)(numbers[2] != 0);
        known->facts.sink = (BOOL)(numbers[3] != 0);
    }
    free(address);

    return (BOOL)(known != NULL);
}

/**
 * step_unknown() - The stack does not know a device any more.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read, or a device it did not know.
 */
static BOOL step_unknown(void *context, const char *prefix, const char *operands)
{
    ULONG device;
    struct Known *known = logic_numbers(operands, &device, 1) ? known_find(context, device) : NULL;

    (void)prefix;
    if (known == NULL)
    {
        return FALSE;
    }
    memset(known, 0, sizeof(*known));

    return TRUE;
}

/**
 * step_block() - The block kept with a device's bond.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>:<hex>
 *
 * Return: FALSE for operands that do not read, or a device the stack does not know.
 */
static BOOL step_block(void *context, const char *prefix, const char *operands)
{
    ULONG device = 0;
    ULONG length = 0;
    UBYTE *block = read_operands(operands, &device, 1, &length);
    struct Known *known = block != NULL && length <= BLOCK_MAX ? known_find(context, device) : NULL;

    (void)prefix;
    if (known != NULL)
    {
        memcpy(known->block, block, length);
        known->blockLength = length;
    }
    free(block);

    return (BOOL)(known != NULL);
}

/**
 * step_no_open() - The stack cannot open the next channels.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_no_open(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    state->noOpen = number;

    return TRUE;
}

/**
 * step_full() - The stack's send has no room for the next packets.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <n>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_full(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    state->full = number;

    return TRUE;
}

/**
 * step_chosen() - audio_service_chosen().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: 0:<address>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_chosen(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[1];
    ULONG length = 0;
    UBYTE *octets = read_operands(operands, numbers, LOGIC_COUNT_OF(numbers), &length);

    (void)prefix;
    if (octets == NULL || length != AUDIO_SERVICE_ADDRESS_SIZE)
    {
        free(octets);
        return FALSE;
    }
    audio_service_chosen(state->service, octets);
    free(octets);

    return TRUE;
}

/**
 * step_set_sink() - audio_service_set_sink().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: 0:<address>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_set_sink(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[1];
    ULONG length = 0;
    UBYTE *octets = read_operands(operands, numbers, LOGIC_COUNT_OF(numbers), &length);

    (void)prefix;
    if (octets == NULL || length != AUDIO_SERVICE_ADDRESS_SIZE)
    {
        free(octets);
        return FALSE;
    }
    audio_service_set_sink(state->service, octets);
    free(octets);

    return TRUE;
}

/**
 * step_running() - audio_service_adapter_running().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: TRUE.
 */
static BOOL step_running(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    (void)operands;
    audio_service_adapter_running(state->service);

    return TRUE;
}

/**
 * step_removed() - audio_service_adapter_removed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: TRUE.
 */
static BOOL step_removed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    (void)operands;
    audio_service_adapter_removed(state->service);

    return TRUE;
}

/**
 * step_connected() - audio_service_connected().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_connected(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    audio_service_connected(state->service, number);

    return TRUE;
}

/**
 * step_changed() - audio_service_device_changed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_changed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    audio_service_device_changed(state->service, number);

    return TRUE;
}

/**
 * step_answer() - audio_service_answer().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_answer(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[1];
    ULONG length = 0;
    UBYTE *octets = read_operands(operands, numbers, LOGIC_COUNT_OF(numbers), &length);

    (void)prefix;
    if (octets == NULL)
    {
        free(octets);
        return FALSE;
    }
    audio_service_answer(state->service, numbers[0], length > 0 ? octets : NULL, length);
    free(octets);

    return TRUE;
}

/**
 * step_opened() - audio_service_channel_opened().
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
    audio_service_channel_opened(state->service, numbers[0], numbers[1]);

    return TRUE;
}

/**
 * step_incoming() - audio_service_channel_incoming().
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
    audio_service_channel_incoming(state->service, numbers[0], (UWORD)numbers[1], numbers[2], numbers[3]);

    return TRUE;
}

/**
 * step_closed() - audio_service_channel_closed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_closed(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    audio_service_channel_closed(state->service, number);

    return TRUE;
}

/**
 * step_data() - audio_service_channel_data().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>:<hex>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_data(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[1];
    ULONG length = 0;
    UBYTE *octets = read_operands(operands, numbers, LOGIC_COUNT_OF(numbers), &length);

    (void)prefix;
    if (octets == NULL)
    {
        free(octets);
        return FALSE;
    }
    audio_service_channel_data(state->service, numbers[0], octets, length);
    free(octets);

    return TRUE;
}

/**
 * step_writable() - audio_service_channel_writable().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_writable(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    audio_service_channel_writable(state->service, number);

    return TRUE;
}

/**
 * step_play() - audio_service_play().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <rate>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_play(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    audio_service_play(state->service, number);

    return TRUE;
}

/**
 * step_samples() - audio_service_samples().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <rate>,<frames>
 *
 * Return: FALSE for operands that do not read, or without memory.
 */
static BOOL step_samples(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[2];
    WORD *samples;

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    samples = malloc(numbers[1] * CHANNELS * sizeof(WORD));
    if (samples == NULL)
    {
        return FALSE;
    }
    for (ULONG index = 0; index < numbers[1] * CHANNELS; index++)
    {
        samples[index] = SAMPLE;
    }
    audio_service_samples(state->service, numbers[0], samples, numbers[1]);
    free(samples);

    return TRUE;
}

/**
 * step_pause() - audio_service_pause().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: TRUE.
 */
static BOOL step_pause(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    (void)operands;
    audio_service_pause(state->service);

    return TRUE;
}

/**
 * step_volume() - audio_service_set_volume().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <volume>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_volume(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    audio_service_set_volume(state->service, (UBYTE)number);

    return TRUE;
}

/**
 * step_tick() - Move the time on and tell the service.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <ms>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_tick(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG number;

    (void)prefix;
    if (!logic_numbers(operands, &number, 1))
    {
        return FALSE;
    }
    state->now += number;
    audio_service_time(state->service, state->now);

    return TRUE;
}

/**
 * step_stop() - audio_service_stop().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: none
 *
 * Return: TRUE.
 */
static BOOL step_stop(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    (void)operands;
    audio_service_stop(state->service);

    return TRUE;
}

/**
 * print_state() - Print the state after a step, and forget the step's calls.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    struct Program *state = (struct Program *)context;
    struct AudioServiceState now;
    char key[LOGIC_KEY_TEXT];

    audio_service_state(state->service, &now);
    logic_print_number(prefix, ".wait", audio_service_wait(state->service));
    logic_print_number(prefix, ".sink", now.sink);
    logic_print_flag(prefix, ".streaming", now.streaming);
    logic_print_flag(prefix, ".volume_known", now.volumeKnown);
    logic_print_number(prefix, ".volume", now.volume);
    for (ULONG index = 0; index < state->callCount; index++)
    {
        logic_key(key, prefix, ".call.%lu", (unsigned long)index);
        kv_str(key, state->calls[index]);
    }
    state->callCount = 0;
}

static const struct LogicStep steps[] = {
    {"device", step_device},
    {"unknown", step_unknown},
    {"block", step_block},
    {"no_open", step_no_open},
    {"full", step_full},
    {"chosen", step_chosen},
    {"set_sink", step_set_sink},
    {"running", step_running},
    {"removed", step_removed},
    {"connected", step_connected},
    {"changed", step_changed},
    {"answer", step_answer},
    {"opened", step_opened},
    {"incoming", step_incoming},
    {"closed", step_closed},
    {"data", step_data},
    {"writable", step_writable},
    {"play", step_play},
    {"samples", step_samples},
    {"pause", step_pause},
    {"volume", step_volume},
    {"tick", step_tick},
    {"stop", step_stop},
};

static const struct LogicProgram logicProgram = {"service", steps, LOGIC_COUNT_OF(steps), print_state};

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
    program.service = malloc(audio_service_size());
    program.nextChannel = FIRST_CHANNEL;
    if (argc == 0 || program.service == NULL)
    {
        kv_begin("service");
        kv_environment("the script cannot be read, or there is no memory");
        return kv_end(KV_RC_ENVIRONMENT);
    }
    audio_service_init(program.service, &platformOps, &program, program.now);

    return logic_main(&logicProgram, &program, argc, argv);
}
