/* SPDX-License-Identifier: MPL-2.0 */
/*
 * avdtp.c - the logic program for the audio source (tests/README.md): the
 * source (audio/source.h) with a scripted platform around it, time moved
 * by hand.
 *
 *     LogicAvdtp @<file>       the steps, one a line, from a file
 *     LogicAvdtp <step>...     or as arguments
 *
 * Numbers are decimal or 0x hexadecimal; octets are hexadecimal pairs and
 * are handed to the source in a buffer of exactly their size, so that a
 * read past them is the host build's to find. Each step, then the state
 * after it as step.N.*:
 *
 *     present=<device>[:<hex>]     audio_source_present(), with the block kept with the bond or none
 *     connected=<device>           audio_source_connected()
 *     gone=<device>                audio_source_gone()
 *     services=<device>:<hex>      audio_source_services() with a query's answer
 *     no_services=<device>         audio_source_services() for a query that failed
 *     opened=<channel>,<mtu>       audio_source_channel_opened()
 *     incoming=<device>,<psm>,<channel>,<mtu>   audio_source_channel_incoming()
 *     closed=<channel>             audio_source_channel_closed()
 *     data=<channel>:<hex>         audio_source_channel_data(); no octets for an empty message
 *     writable=<channel>           audio_source_channel_writable()
 *     play=<device>,<rate>,<bitpool>   audio_source_play()
 *     pause=<device>               audio_source_pause()
 *     release=<device>             audio_source_release()
 *     stop                         audio_source_stop()
 *     tick=<ms>                    move the time on and audio_source_time()
 *     full=<n>                     the platform's send has no room for the next n messages
 *     broken=<n>                   the platform's send refuses the next n messages for good
 *     no_open=<n>                  the platform cannot open the next n channels
 *     no_query=<n>                 the platform cannot ask for the next n service records
 *     device=<index>               audio_source_device() as step.N.device.*
 *     header=<sequence>,<timestamp>,<frames>,<capacity>   audio_source_media_header() as step.N.header.*
 *     frames=<mtu>,<length>        audio_source_frames() as step.N.frames
 *     record=<capacity>            audio_source_record() as step.N.record.*, 64 octets a line
 *
 * After each step: wait (audio_source_wait()), devices (how many the
 * source serves), and what the source called in the step, in order, as
 * call.K:
 *
 *     query <device>
 *     open <device> <psm> <security> <channel>     the channel the platform gave, 0 for none
 *     close <channel>
 *     send <channel> <hex>         full and broken instead of send when the script says so
 *     store <device> <hex>
 *     notify <device> suspended|ended|failed|refused|busy
 *     started <device> <channel> <mtu> <rate> <blocks> <subbands> <mode> <allocation> <bitpool> <minimum> <maximum>
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "audio/source.h"

#define CALLS_MAX 200u          /* the source's calls kept for one step */
#define CALL_TEXT 200u          /* one call as text */
#define SEND_SHOWN 80u          /* octets of a sent message that are printed */
#define CHUNK_OCTETS 64u        /* octets of a record printed on one line */
#define RECORD_ROOM 256u        /* the most room record= gives */
#define HEADER_ROOM 32u         /* the most room header= gives */
#define HEX_PER_OCTET 2u        /* hexadecimal digits in an octet */
#define HEX_BASE 16u            /* the value no hexadecimal digit has */
#define NIBBLE_BITS 4u          /* bits in a hexadecimal digit */
#define LETTER_DIGIT_BASE 10u   /* the value of the digit 'a' */
#define FIRST_CHANNEL 100u      /* the first channel the platform gives the source */
#define NUMBERS_TEXT 64u        /* the numbers before a step's ':' */
#define SCRIPT_STEPS_MAX 2048   /* steps in a script file */

/* The program's state. */
struct Program
{
    struct AudioSource *source;          /* the source under test */
    ULONG now;                           /* the time */
    ULONG nextChannel;                   /* the next channel open() gives */
    ULONG full;                          /* messages send() still has no room for */
    ULONG broken;                        /* messages send() still refuses for good */
    ULONG noOpen;                        /* channels open() still cannot open */
    ULONG noQuery;                       /* records query() still cannot ask for */
    ULONG callCount;                     /* the calls of this step */
    char  calls[CALLS_MAX][CALL_TEXT];   /* the calls, as text */
};

static struct Program program;

static void record(struct Program *state, const char *format, ...) __attribute__((format(printf, 2, 3)));

/**
 * record() - Keep one of the source's calls for the step's state.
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
 * set_counter() - Read a step's count into one of the program's counters.
 * @operands: <n>
 * @counter: the counter
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL set_counter(const char *operands, ULONG *counter)
{
    return logic_numbers(operands, counter, 1);
}

/**
 * platform_query() - struct AudioSourceOps.query: ask for a device's service records.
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
 * platform_open() - struct AudioSourceOps.open: open a channel.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: what the channel needs
 *
 * Return: the channel; AUDIO_SOURCE_CHANNEL_NONE while the script says the platform cannot open one.
 */
static ULONG platform_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Program *state = context;
    ULONG channel = AUDIO_SOURCE_CHANNEL_NONE;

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
 * platform_close() - struct AudioSourceOps.close: close a channel.
 * @context: the program
 * @channel: the channel
 */
static void platform_close(APTR context, ULONG channel)
{
    record(context, "close %lu", (unsigned long)channel);
}

/**
 * platform_send() - struct AudioSourceOps.send: send a message.
 * @context: the program
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * Return: an enum AudioSourceSend, as the script says.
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
        return AUDIO_SOURCE_SEND_FULL;
    }
    if (state->broken > 0)
    {
        state->broken--;
        record(state, "broken %lu %s", (unsigned long)channel, hex);
        return AUDIO_SOURCE_SEND_FAILED;
    }
    record(state, "send %lu %s", (unsigned long)channel, hex);

    return AUDIO_SOURCE_SEND_DONE;
}

/**
 * platform_store() - struct AudioSourceOps.store: keep a block with a device's bond.
 * @context: the program
 * @device: the device
 * @block: the block
 * @length: its length in octets
 */
static void platform_store(APTR context, ULONG device, const UBYTE *block, ULONG length)
{
    char hex[SEND_SHOWN * HEX_PER_OCTET + 1];

    format_hex(hex, block, length < SEND_SHOWN ? length : SEND_SHOWN);
    record(context, "store %lu %s", (unsigned long)device, hex);
}

/**
 * platform_notify() - struct AudioSourceOps.notify: something happened to a device.
 * @context: the program
 * @device: the device
 * @notice: an enum AudioSourceNotice
 */
static void platform_notify(APTR context, ULONG device, UBYTE notice)
{
    static const char *const names[] = {"suspended", "ended", "failed", "refused", "busy"};

    record(context, "notify %lu %s", (unsigned long)device, notice < LOGIC_COUNT_OF(names) ? names[notice] : "?");
}

/**
 * platform_started() - struct AudioSourceOps.started: a stream streams.
 * @context: the program
 * @device: the device
 * @stream: how
 */
static void platform_started(APTR context, ULONG device, const struct AudioSourceStream *stream)
{
    record(context, "started %lu %lu %lu %lu %u %u %u %u %u %u %u", (unsigned long)device,
           (unsigned long)stream->channel, (unsigned long)stream->mtu, (unsigned long)stream->rate, stream->blocks,
           stream->subbands, stream->mode, stream->allocation, stream->bitpool, stream->minimum, stream->maximum);
}

static const struct AudioSourceOps platformOps = {
    platform_query, platform_open,   platform_close,   platform_send,
    platform_store, platform_notify, platform_started,
};

/**
 * step_present() - audio_source_present().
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
    audio_source_present(state->source, device, block, length);
    free(block);

    return TRUE;
}

/**
 * step_device_call() - Run a call that takes the source and one device.
 * @context: the program
 * @operands: <device>
 * @call: the call
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_device_call(void *context, const char *operands, void (*call)(struct AudioSource *, ULONG))
{
    struct Program *state = context;
    ULONG device;

    if (!logic_numbers(operands, &device, 1))
    {
        return FALSE;
    }
    call(state->source, device);

    return TRUE;
}

/**
 * step_connected() - audio_source_connected().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_connected(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(context, operands, audio_source_connected);
}

/**
 * step_gone() - audio_source_gone().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_gone(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(context, operands, audio_source_gone);
}

/**
 * step_pause() - audio_source_pause().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_pause(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(context, operands, audio_source_pause);
}

/**
 * step_release() - audio_source_release().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_release(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(context, operands, audio_source_release);
}

/**
 * step_services() - audio_source_services() with an answer.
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
    audio_source_services(state->source, device, answer, length);
    free(answer);

    return TRUE;
}

/**
 * step_no_services() - audio_source_services() for a query that failed.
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
    audio_source_services(state->source, device, NULL, 0);

    return TRUE;
}

/**
 * step_opened() - audio_source_channel_opened().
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
    audio_source_channel_opened(state->source, numbers[0], numbers[1]);

    return TRUE;
}

/**
 * step_incoming() - audio_source_channel_incoming().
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
    audio_source_channel_incoming(state->source, numbers[0], (UWORD)numbers[1], numbers[2], numbers[3]);

    return TRUE;
}

/**
 * step_closed() - audio_source_channel_closed().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_closed(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(context, operands, audio_source_channel_closed);
}

/**
 * step_writable() - audio_source_channel_writable().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <channel>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_writable(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return step_device_call(context, operands, audio_source_channel_writable);
}

/**
 * step_data() - audio_source_channel_data().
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
    audio_source_channel_data(state->source, channel, message, length);
    free(message);

    return TRUE;
}

/**
 * step_play() - audio_source_play().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <device>,<rate>,<bitpool>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_play(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG numbers[3];

    (void)prefix;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    audio_source_play(state->source, numbers[0], numbers[1], (UBYTE)numbers[2]);

    return TRUE;
}

/**
 * step_stop() - audio_source_stop().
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
    audio_source_stop(state->source);

    return operands == NULL;
}

/**
 * step_tick() - Move the time on and audio_source_time().
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <ms>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_tick(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG elapsed;

    (void)prefix;
    if (!logic_numbers(operands, &elapsed, 1))
    {
        return FALSE;
    }
    state->now += elapsed;
    audio_source_time(state->source, state->now);

    return TRUE;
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
 * step_device() - Print audio_source_device().
 * @context: the program
 * @prefix: the step's prefix
 * @operands: <index>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_device(void *context, const char *prefix, const char *operands)
{
    static const char *const states[] = {"idle", "configured", "open", "streaming", "closing", "aborting"};
    struct Program *state = context;
    struct AudioSourceDeviceInfo info;
    ULONG index;

    if (!logic_numbers(operands, &index, 1))
    {
        return FALSE;
    }
    memset(&info, 0, sizeof(info));

    BOOL found = audio_source_device(state->source, index, &info);

    logic_print_flag(prefix, ".device.found", found);
    if (found)
    {
        logic_print_number(prefix, ".device.id", info.device);
        logic_print_text(prefix, ".device.state", info.state < LOGIC_COUNT_OF(states) ? states[info.state] : "?");
        logic_print_number(prefix, ".device.signaling", info.signaling);
        logic_print_number(prefix, ".device.media", info.media);
        logic_print_number(prefix, ".device.version", info.version);
        logic_print_number(prefix, ".device.remote", info.remote);
        logic_print_number(prefix, ".device.waiting", info.waiting);
        logic_print_flag(prefix, ".device.initiator", info.initiator);
    }

    return TRUE;
}

/**
 * step_header() - Print audio_source_media_header().
 * @context: the program, unused
 * @prefix: the step's prefix
 * @operands: <sequence>,<timestamp>,<frames>,<capacity>
 *
 * Return: FALSE for operands that do not read, or a capacity above HEADER_ROOM.
 */
static BOOL step_header(void *context, const char *prefix, const char *operands)
{
    ULONG numbers[4];
    UBYTE buffer[HEADER_ROOM];
    char hex[HEADER_ROOM * HEX_PER_OCTET + 1];

    (void)context;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)) || numbers[3] > HEADER_ROOM)
    {
        return FALSE;
    }

    ULONG length = audio_source_media_header(numbers[3] > 0 ? buffer : NULL, numbers[3], (UWORD)numbers[0],
                                             numbers[1], (UBYTE)numbers[2]);

    format_hex(hex, buffer, length);
    logic_print_number(prefix, ".header.length", length);
    logic_print_text(prefix, ".header.data", hex);

    return TRUE;
}

/**
 * step_frames() - Print audio_source_frames().
 * @context: the program, unused
 * @prefix: the step's prefix
 * @operands: <mtu>,<length>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_frames(void *context, const char *prefix, const char *operands)
{
    ULONG numbers[2];

    (void)context;
    if (!logic_numbers(operands, numbers, LOGIC_COUNT_OF(numbers)))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".frames", audio_source_frames(numbers[0], numbers[1]));

    return TRUE;
}

/**
 * step_record() - Print audio_source_record(), in lines of CHUNK_OCTETS.
 * @context: the program, unused
 * @prefix: the step's prefix
 * @operands: <capacity>
 *
 * Return: FALSE for operands that do not read, or a capacity above RECORD_ROOM.
 */
static BOOL step_record(void *context, const char *prefix, const char *operands)
{
    UBYTE *buffer;
    ULONG capacity;
    char text[CHUNK_OCTETS * HEX_PER_OCTET + 1];
    char key[LOGIC_KEY_TEXT];

    (void)context;
    if (!logic_numbers(operands, &capacity, 1) || capacity > RECORD_ROOM)
    {
        return FALSE;
    }
    buffer = malloc(capacity > 0 ? capacity : 1);
    if (buffer == NULL)
    {
        return FALSE;
    }

    ULONG length = audio_source_record(buffer, capacity);

    logic_print_number(prefix, ".record.length", length);
    for (ULONG start = 0; start < length; start += CHUNK_OCTETS)
    {
        ULONG count = length - start < CHUNK_OCTETS ? length - start : CHUNK_OCTETS;

        format_hex(text, buffer + start, count);
        logic_key(key, prefix, ".record.data.%lu", (unsigned long)(start / CHUNK_OCTETS));
        kv_str(key, text);
    }
    free(buffer);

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
    struct AudioSourceDeviceInfo info;
    char key[LOGIC_KEY_TEXT];
    ULONG devices = 0;

    while (audio_source_device(state->source, devices, &info))
    {
        devices++;
    }
    logic_print_number(prefix, ".wait", audio_source_wait(state->source));
    logic_print_number(prefix, ".devices", devices);
    for (ULONG index = 0; index < state->callCount; index++)
    {
        logic_key(key, prefix, ".call.%lu", (unsigned long)index);
        kv_str(key, state->calls[index]);
    }
    state->callCount = 0;
}

static const struct LogicStep steps[] = {
    {"present", step_present},
    {"connected", step_connected},
    {"gone", step_gone},
    {"services", step_services},
    {"no_services", step_no_services},
    {"opened", step_opened},
    {"incoming", step_incoming},
    {"closed", step_closed},
    {"data", step_data},
    {"writable", step_writable},
    {"play", step_play},
    {"pause", step_pause},
    {"release", step_release},
    {"stop", step_stop},
    {"tick", step_tick},
    {"full", step_full},
    {"broken", step_broken},
    {"no_open", step_no_open},
    {"no_query", step_no_query},
    {"device", step_device},
    {"header", step_header},
    {"frames", step_frames},
    {"record", step_record},
};

static const struct LogicProgram logicProgram = {"avdtp", steps, LOGIC_COUNT_OF(steps), print_state};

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
    program.source = malloc(audio_source_size());
    program.nextChannel = FIRST_CHANNEL;
    if (argc == 0 || program.source == NULL)
    {
        kv_begin("avdtp");
        kv_environment("the script cannot be read, or there is no memory");
        return kv_end(KV_RC_ENVIRONMENT);
    }
    audio_source_init(program.source, &platformOps, &program, program.now);

    return logic_main(&logicProgram, &program, argc, argv);
}
