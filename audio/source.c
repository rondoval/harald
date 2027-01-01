/* SPDX-License-Identifier: MPL-2.0 */
/*
 * source.c - the audio source's devices: what the platform tells of them
 * and asks of them, and the time.
 *
 * A device is a paired sink the platform told of. Its AVDTP version comes
 * from the block kept with its bond, or else from its service record,
 * which is asked for at once; a record that cannot be read leaves it
 * unknown. What the platform asks (play, pause, release) is kept as the
 * device's wish, and stream.c works towards it whenever something
 * happens. A wish that cannot come about is given up: the platform is
 * told why, and the source does nothing more of its own for the device
 * until it is asked again.
 *
 * Each device has two timers: the answer to the source's command under
 * way (initiator.c), and one other wait (stream.c).
 */

#include "audio/source_private.h"

/**
 * audio_copy() - Copy octets; the areas do not overlap.
 * @to: where they go
 * @from: the octets
 * @length: how many
 */
void audio_copy(UBYTE *to, const UBYTE *from, ULONG length)
{
    for (ULONG index = 0; index < length; index++)
    {
        to[index] = from[index];
    }
}

/**
 * audio_clear() - Zero memory.
 * @memory: the memory
 * @length: its length in octets
 */
void audio_clear(APTR memory, ULONG length)
{
    UBYTE *octets = memory;

    for (ULONG index = 0; index < length; index++)
    {
        octets[index] = 0;
    }
}

/**
 * audio_source_size() - How much memory a source needs.
 *
 * Return: the size of a struct AudioSource in octets.
 */
ULONG audio_source_size(void)
{
    return sizeof(struct AudioSource);
}

/**
 * audio_source_init() - Make a source of memory.
 * @source: audio_source_size() octets, aligned for a ULONG
 * @ops: what the source calls; it must outlive the source
 * @context: the argument of those calls
 * @now: the time, in milliseconds; it may wrap
 */
void audio_source_init(struct AudioSource *source, const struct AudioSourceOps *ops, APTR context, ULONG now)
{
    audio_clear(source, sizeof(*source));
    source->ops = ops;
    source->context = context;
    source->now = now;
}

/**
 * audio_device_find() - Find a device by the platform's name for it.
 * @source: the source
 * @id: the name
 *
 * Return: the device, NULL when the source was not told of it.
 */
struct AudioDevice *audio_device_find(struct AudioSource *source, ULONG id)
{
    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        if (source->devices[slot].used && source->devices[slot].id == id)
        {
            return &source->devices[slot];
        }
    }

    return NULL;
}

/**
 * device_new() - Take a free slot for a device.
 * @source: the source
 * @id: the platform's name for the device
 *
 * Return: the device, NULL when AUDIO_SOURCE_DEVICES are served already.
 */
static struct AudioDevice *device_new(struct AudioSource *source, ULONG id)
{
    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        struct AudioDevice *device = &source->devices[slot];

        if (!device->used)
        {
            audio_clear(device, sizeof(*device));
            device->used = TRUE;
            device->id = id;
            return device;
        }
    }

    return NULL;
}

/**
 * audio_endpoint_holder() - The device that holds the source's stream endpoint.
 * @source: the source
 *
 * A device holds it while its stream is not idle, and while the source's
 * own Set Configuration to it waits for its answer.
 *
 * Return: the device, NULL when the endpoint is free.
 */
struct AudioDevice *audio_endpoint_holder(struct AudioSource *source)
{
    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        struct AudioDevice *device = &source->devices[slot];

        if (device->used && (device->state != AUDIO_SOURCE_STATE_IDLE || device->pending == AVDTP_SET_CONFIGURATION))
        {
            return device;
        }
    }

    return NULL;
}

/**
 * device_claims() - Whether a device holds the endpoint or is being set up for the platform.
 * @device: the device
 *
 * Return: TRUE when another device may not be played to.
 */
static BOOL device_claims(const struct AudioDevice *device)
{
    return (BOOL)(device->used && (device->state != AUDIO_SOURCE_STATE_IDLE || device->pending == AVDTP_SET_CONFIGURATION ||
                                   device->wanted == AUDIO_WANT_PLAY || device->wanted == AUDIO_WANT_PAUSE));
}

/**
 * audio_wait_start() - Start a device's second timer.
 * @source: the source
 * @device: the device
 * @wait: what is waited for: an enum AudioWait
 * @delay: for how long, in milliseconds
 */
void audio_wait_start(struct AudioSource *source, struct AudioDevice *device, UBYTE wait, ULONG delay)
{
    device->wait = wait;
    device->waitDeadline = source->now + delay;
}

/**
 * audio_notify() - Tell the platform something of a device.
 * @source: the source
 * @device: the device
 * @notice: an enum AudioSourceNotice
 */
void audio_notify(const struct AudioSource *source, const struct AudioDevice *device, UBYTE notice)
{
    source->ops->notify(source->context, device->id, notice);
}

/**
 * audio_give_up() - What the platform asked of a device cannot come about.
 * @source: the source
 * @device: the device
 * @notice: why: an enum AudioSourceNotice
 *
 * The platform is told, the wish is forgotten and the set-up's endpoints
 * with it. What is open stays open.
 */
void audio_give_up(struct AudioSource *source, struct AudioDevice *device, UBYTE notice)
{
    device->wanted = AUDIO_WANT_NONE;
    device->candidateCount = 0;
    device->candidate = 0;
    device->retries = 0;
    device->reopened = FALSE;
    if (device->wait == AUDIO_WAIT_RETRY)
    {
        device->wait = AUDIO_WAIT_NONE;
    }
    audio_notify(source, device, notice);
}

/**
 * audio_wish_end() - The stream the platform wanted is gone: forget the wish.
 * @device: the device
 *
 * A release goes on: the signalling channel is still to be closed. Any
 * other wish is the platform's to make again, so that a sink that ends
 * every stream is not set up again and again.
 */
void audio_wish_end(struct AudioDevice *device)
{
    if (device->wanted != AUDIO_WANT_RELEASE)
    {
        device->wanted = AUDIO_WANT_NONE;
    }
}

/**
 * audio_source_present() - A paired sink is connected, or is to be connected.
 * @source: the source
 * @device: the platform's name for the device
 * @block: the block kept with its bond, NULL for none
 * @length: the block's length in octets
 *
 * Told of a device it knows already, the source does nothing. Without a
 * block of the source's the device's record is asked for. A fifth device
 * is refused.
 */
void audio_source_present(struct AudioSource *source, ULONG device, const UBYTE *block, ULONG length)
{
    if (audio_device_find(source, device) != NULL)
    {
        return;
    }

    struct AudioDevice *found = device_new(source, device);

    if (found == NULL)
    {
        source->ops->notify(source->context, device, AUDIO_SOURCE_NOTICE_REFUSED);
        return;
    }
    if (block == NULL || !record_block_read(block, length, &found->version))
    {
        found->querying = source->ops->query(source->context, device);
    }
}

/**
 * audio_source_connected() - A sink the source was told of has connected.
 * @source: the source
 * @device: the device
 *
 * It may have connected to set a stream up itself, as a speaker does that
 * is switched on. It is given AUDIO_SETUP_MS to begin before the source
 * opens a channel of its own. Nothing is waited for when a channel is
 * there or asked for already: then the source made the connection.
 */
void audio_source_connected(struct AudioSource *source, ULONG device)
{
    struct AudioDevice *found = audio_device_find(source, device);

    if (found != NULL && found->signaling.state == AUDIO_CHANNEL_ABSENT)
    {
        audio_wait_start(source, found, AUDIO_WAIT_SETUP, AUDIO_SETUP_MS);
    }
}

/**
 * audio_source_services() - The answer to a device's service query, or its failure.
 * @source: the source
 * @device: the device
 * @answer: the answer: a sequence of attribute lists; NULL when the query failed
 * @length: its length in octets
 *
 * The AVDTP version found is kept with the bond. The answer is the
 * platform's again when this returns.
 */
void audio_source_services(struct AudioSource *source, ULONG device, const UBYTE *answer, ULONG length)
{
    struct AudioDevice *found = audio_device_find(source, device);

    if (found == NULL || !found->querying)
    {
        return;
    }
    found->querying = FALSE;
    found->version = answer != NULL ? record_version(answer, length) : 0;
    if (found->version != 0)
    {
        UBYTE block[AUDIO_SOURCE_BLOCK_SIZE];

        record_block_write(block, found->version);
        source->ops->store(source->context, found->id, block, sizeof(block));
    }
    stream_advance(source, found);
}

/**
 * audio_source_gone() - A device is no longer connected.
 * @source: the source
 * @device: the device
 *
 * Its stream has ended and the source forgets it. Its channels went with
 * the connection: none is closed, and what the stack still tells of them
 * is ignored.
 */
void audio_source_gone(struct AudioSource *source, ULONG device)
{
    struct AudioDevice *found = audio_device_find(source, device);

    if (found == NULL)
    {
        return;
    }
    stream_state(source, found, AUDIO_SOURCE_STATE_IDLE);
    audio_clear(found, sizeof(*found));
}

/**
 * audio_source_stop() - End everything.
 * @source: the source
 *
 * Every media channel and every signalling channel is closed, the
 * platform is told of every stream that ends, and every device is
 * forgotten. The source can be used again.
 */
void audio_source_stop(struct AudioSource *source)
{
    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        struct AudioDevice *device = &source->devices[slot];

        if (device->used)
        {
            device->wanted = AUDIO_WANT_NONE;
            channel_end(source, device, TRUE);
            audio_clear(device, sizeof(*device));
        }
    }
}

/**
 * audio_source_play() - The platform has sound for a sink.
 * @source: the source
 * @device: the sink, as audio_source_present() named it
 * @rate: the sound's sampling frequency in Hz; the stream's is preferred to be this
 * @bitpool: the highest bitpool wanted, 0 for the high-quality value of A2DP Table 4.7
 *
 * The stream is set up and started as far as it is not. A stream that is
 * configured at @rate keeps its configuration. One at another rate is
 * closed and set up anew, once for a rate: a sink that does not offer the
 * rate keeps the stream it has, and AudioSourceOps.started tells the rate
 * of that. A sink the source was not told of gets
 * AUDIO_SOURCE_NOTICE_FAILED, one while another holds the stream
 * endpoint AUDIO_SOURCE_NOTICE_BUSY.
 */
void audio_source_play(struct AudioSource *source, ULONG device, ULONG rate, UBYTE bitpool)
{
    struct AudioDevice *found = audio_device_find(source, device);

    if (found == NULL)
    {
        source->ops->notify(source->context, device, AUDIO_SOURCE_NOTICE_FAILED);
        return;
    }
    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        if (&source->devices[slot] != found && device_claims(&source->devices[slot]))
        {
            audio_notify(source, found, AUDIO_SOURCE_NOTICE_BUSY);
            return;
        }
    }
    found->wanted = AUDIO_WANT_PLAY;
    found->rate = rate;
    found->ceiling = bitpool;
    found->retries = 0;
    found->reopened = FALSE;
    stream_match_rate(found);
    stream_advance(source, found);
}

/**
 * audio_source_pause() - The platform has no sound for a sink for now.
 * @source: the source
 * @device: the sink
 *
 * A streaming stream is suspended; a set-up under way stops at an open
 * stream. Nothing is set up anew.
 */
void audio_source_pause(struct AudioSource *source, ULONG device)
{
    struct AudioDevice *found = audio_device_find(source, device);

    if (found == NULL)
    {
        return;
    }
    found->wanted = AUDIO_WANT_PAUSE;
    stream_advance(source, found);
}

/**
 * audio_source_release() - The platform is done with a sink.
 * @source: the source
 * @device: the sink
 *
 * Its stream is closed (aborted while it is only configured), then its
 * signalling channel. The device stays known.
 */
void audio_source_release(struct AudioSource *source, ULONG device)
{
    struct AudioDevice *found = audio_device_find(source, device);

    if (found == NULL)
    {
        return;
    }
    found->wanted = AUDIO_WANT_RELEASE;
    if (found->wait == AUDIO_WAIT_RETRY)
    {
        found->wait = AUDIO_WAIT_NONE;
    }
    stream_advance(source, found);
}

/**
 * remaining() - How long a timer still runs.
 * @source: the source
 * @deadline: when it expires
 * @running: whether it runs at all
 *
 * Return: milliseconds, 0 when it has expired; AUDIO_SOURCE_WAIT_FOREVER when it does not run.
 */
static ULONG remaining(const struct AudioSource *source, ULONG deadline, BOOL running)
{
    LONG left = (LONG)(deadline - source->now);

    if (!running)
    {
        return AUDIO_SOURCE_WAIT_FOREVER;
    }

    return left > 0 ? (ULONG)left : 0;
}

/**
 * device_remaining() - How long until a device's next timer expires.
 * @source: the source
 * @device: the device
 *
 * Return: milliseconds, 0 when one has expired; AUDIO_SOURCE_WAIT_FOREVER when the device times nothing.
 */
static ULONG device_remaining(const struct AudioSource *source, const struct AudioDevice *device)
{
    ULONG answer = remaining(source, device->answerDeadline, (BOOL)(device->used && device->pending != 0));
    ULONG wait = remaining(source, device->waitDeadline, (BOOL)(device->used && device->wait != AUDIO_WAIT_NONE));

    return answer < wait ? answer : wait;
}

/**
 * audio_source_time() - Tell the source the time.
 * @source: the source
 * @now: the time, in milliseconds; it may wrap
 *
 * What has expired by now is acted on.
 */
void audio_source_time(struct AudioSource *source, ULONG now)
{
    source->now = now;
    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        struct AudioDevice *device = &source->devices[slot];

        if (device->used && device->pending != 0 && remaining(source, device->answerDeadline, TRUE) == 0)
        {
            initiator_timeout(source, device);
        }
        if (device->used && device->wait != AUDIO_WAIT_NONE && remaining(source, device->waitDeadline, TRUE) == 0)
        {
            stream_wait_over(source, device);
        }
    }
}

/**
 * audio_source_wait() - How long the platform may wait before the next audio_source_time().
 * @source: the source
 *
 * Return: milliseconds, AUDIO_SOURCE_WAIT_FOREVER when nothing is timed.
 */
ULONG audio_source_wait(const struct AudioSource *source)
{
    ULONG wait = AUDIO_SOURCE_WAIT_FOREVER;

    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        ULONG left = device_remaining(source, &source->devices[slot]);

        if (left < wait)
        {
            wait = left;
        }
    }

    return wait;
}

/**
 * audio_source_device() - Copy out what the source knows of one of its devices.
 * @source: the source
 * @index: which device, counting those the source serves from 0
 * @info: where it goes
 *
 * Return: FALSE when the source serves no more than @index devices.
 */
BOOL audio_source_device(const struct AudioSource *source, ULONG index, struct AudioSourceDeviceInfo *info)
{
    ULONG seen = 0;

    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        const struct AudioDevice *device = &source->devices[slot];

        if (!device->used || seen++ != index)
        {
            continue;
        }
        info->device = device->id;
        info->signaling = device->signaling.id;
        info->media = device->media.id;
        info->version = device->version;
        info->state = device->state;
        info->remote = device->remote;
        info->waiting = device->pending;
        info->initiator = device->initiator;
        return TRUE;
    }

    return FALSE;
}
