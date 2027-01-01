/* SPDX-License-Identifier: MPL-2.0 */
/*
 * stream.c - a device's stream (AVDTP 9): its state, what the platform is
 * told when it changes, and what the source does next to bring about the
 * platform's wish.
 *
 * The platform is told of a stream once each time it starts streaming
 * (struct AudioSourceOps.started, with the configuration it has then;
 * not of one that starts at another rate than the platform plays at and
 * is set up anew for that, stream_match_rate()),
 * when it stops streaming and stays open (AUDIO_SOURCE_NOTICE_SUSPENDED),
 * and when a configured stream stops being one, whichever way
 * (AUDIO_SOURCE_NOTICE_ENDED).
 *
 * What is next, when no command of the source's is under way:
 *
 *     play, the sink has just connected  wait for its own set-up, AUDIO_SETUP_MS a step
 *     play, the sink refused the channel the same, once; then open one again
 *     play, no signalling channel        open one
 *     play, idle                         Discover: the set-up (initiator.c)
 *     play or pause, configured by the source   Open
 *     play, configured by the sink       wait for its Open (AUDIO_SINK_MS), then abort
 *     play, open with its media channel  Start; when the sink configured the
 *                                        stream, after START_GRACE_MS for its own
 *     play, a stream at another rate     Close (Abort while configured), then the
 *                                        set-up again (stream_match_rate())
 *     pause, streaming                   Suspend
 *     release                            Close (Abort while configured), then
 *                                        close the signalling channel
 *
 * The answers to the set-up's commands drive the set-up on (initiator.c).
 */

#include "audio/source_private.h"

#define START_GRACE_MS 1000u /* how long the sink may start a stream it configured first; a working value */

/**
 * stream_live() - Whether a state is that of a configured stream.
 * @state: an enum AudioSourceState
 *
 * Return: TRUE for configured, open and streaming.
 */
BOOL stream_live(UBYTE state)
{
    return (BOOL)(state == AUDIO_SOURCE_STATE_CONFIGURED || state == AUDIO_SOURCE_STATE_OPEN ||
                  state == AUDIO_SOURCE_STATE_STREAMING);
}

/**
 * stream_started() - Tell the platform a stream streams, and how.
 * @source: the source
 * @device: the device
 */
static void stream_started(const struct AudioSource *source, const struct AudioDevice *device)
{
    struct AudioSourceStream stream;

    audio_clear(&stream, sizeof(stream));
    codec_stream(&device->configuration, device->ceiling, &stream);
    stream.channel = device->media.id;
    stream.mtu = device->media.mtu;
    source->ops->started(source->context, device->id, &stream);
}

/**
 * stream_state() - Move a device's stream to a state, and tell the platform what it must know.
 * @source: the source
 * @device: the device
 * @state: an enum AudioSourceState
 *
 * A change of state ends the second timer: what it waited for belonged to
 * the state left. An idle stream has no sink endpoint and no configuration.
 * A stream that starts only to be closed at once, for another rate or
 * because the platform is done with the sink, is not told as started.
 */
void stream_state(struct AudioSource *source, struct AudioDevice *device, UBYTE state)
{
    UBYTE was = device->state;

    if (was == state)
    {
        return;
    }
    device->state = state;
    device->wait = AUDIO_WAIT_NONE;
    if (state == AUDIO_SOURCE_STATE_IDLE)
    {
        device->remote = 0;
        device->initiator = FALSE;
        device->mayStart = FALSE;
        audio_clear(&device->configuration, sizeof(device->configuration));
    }
    if (state == AUDIO_SOURCE_STATE_STREAMING)
    {
        device->mayStart = TRUE;
        stream_match_rate(device);
        if (!device->renew && device->wanted != AUDIO_WANT_RELEASE)
        {
            stream_started(source, device);
        }
    }
    else if (was == AUDIO_SOURCE_STATE_STREAMING && state == AUDIO_SOURCE_STATE_OPEN)
    {
        audio_notify(source, device, AUDIO_SOURCE_NOTICE_SUSPENDED);
    }
    else if (stream_live(was) && !stream_live(state))
    {
        audio_notify(source, device, AUDIO_SOURCE_NOTICE_ENDED);
    }
}

/**
 * stream_rate() - The sampling frequency of a device's configuration.
 * @device: the device, its stream configured or its configuration chosen
 *
 * Return: the frequency in Hz.
 */
ULONG stream_rate(const struct AudioDevice *device)
{
    struct AudioSourceStream stream;

    audio_clear(&stream, sizeof(stream));
    codec_stream(&device->configuration, device->ceiling, &stream);

    return stream.rate;
}

/**
 * stream_match_rate() - Note whether a device's stream must be set up anew for the rate the platform plays at.
 * @device: the device, its rate as audio_source_play() gave it
 *
 * A stream keeps the configuration it was set up with, and that may be
 * older than the sound: headphones that are connected to before a player
 * starts get a stream at the rate guessed then, and a sink that sets the
 * stream up chooses for itself. Such a stream, when the platform plays to
 * it, is closed and set up anew at the sound's rate. That is tried once
 * for a rate, so that a sink without the rate is not asked again and again.
 */
void stream_match_rate(struct AudioDevice *device)
{
    if (device->wanted != AUDIO_WANT_PLAY || !stream_live(device->state) || stream_rate(device) == device->rate)
    {
        device->renew = FALSE;
    }
    else if (!device->renew && device->renewedFor != device->rate)
    {
        device->renew = TRUE;
        device->renewedFor = device->rate;
    }
}

/**
 * advance_renew() - End a stream that has another rate than the platform's sound.
 * @source: the source
 * @device: the device, its signalling channel open, no command under way, played to
 *
 * Once the stream is idle it is set up as any other.
 *
 * Return: TRUE while the stream is being ended; FALSE when there is none left to end.
 */
static BOOL advance_renew(struct AudioSource *source, struct AudioDevice *device)
{
    switch (device->state)
    {
    case AUDIO_SOURCE_STATE_OPEN:
    case AUDIO_SOURCE_STATE_STREAMING:
        initiator_simple(source, device, AVDTP_CLOSE);
        return TRUE;
    case AUDIO_SOURCE_STATE_CONFIGURED:
        initiator_abort(source, device);
        return TRUE;
    case AUDIO_SOURCE_STATE_IDLE:
        device->renew = FALSE;
        return FALSE;
    default:
        return TRUE;
    }
}

/**
 * advance_release() - Do what is next for a device the platform is done with.
 * @source: the source
 * @device: the device, with no command of the source's under way
 */
static void advance_release(struct AudioSource *source, struct AudioDevice *device)
{
    switch (device->state)
    {
    case AUDIO_SOURCE_STATE_OPEN:
    case AUDIO_SOURCE_STATE_STREAMING:
        initiator_simple(source, device, AVDTP_CLOSE);
        break;
    case AUDIO_SOURCE_STATE_CONFIGURED:
        initiator_abort(source, device);
        break;
    case AUDIO_SOURCE_STATE_IDLE:
        device->wanted = AUDIO_WANT_NONE;
        channel_end(source, device, TRUE);
        break;
    default:
        break;
    }
}

/**
 * advance_unconnected() - Open the signalling channel to a device the platform wants to play to.
 * @source: the source
 * @device: the device, without a signalling channel
 *
 * Not while a sink that connected, or refused the source's channel, may
 * still open its own.
 */
static void advance_unconnected(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->wanted == AUDIO_WANT_PLAY && device->wait == AUDIO_WAIT_NONE)
    {
        channel_open_signaling(source, device);
    }
}

/**
 * advance_idle() - Start the set-up of a stream the platform wants to play.
 * @source: the source
 * @device: the device: idle, its signalling channel open, no command under way
 *
 * Nothing is started while a collision's delay runs, or while the sink may
 * be setting the stream up itself: two set-ups at once get in each other's
 * way, and a sink's own only needs its Start from here. A sink that took the
 * endpoint since the platform asked makes the wish busy.
 */
static void advance_idle(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->wanted != AUDIO_WANT_PLAY || device->wait != AUDIO_WAIT_NONE)
    {
        return;
    }
    if (audio_endpoint_holder(source) != NULL)
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_BUSY);
        return;
    }
    initiator_discover(source, device);
}

/**
 * advance_configured() - Open a configured stream, or wait for the sink to.
 * @source: the source
 * @device: the device, its stream configured, no command under way
 *
 * Only the side that configured a stream opens it (AVDTP 6.3). When that
 * was the sink, its Open is waited for while the platform wants to play.
 */
static void advance_configured(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->initiator)
    {
        initiator_simple(source, device, AVDTP_OPEN);
    }
    else if (device->wanted == AUDIO_WANT_PLAY && device->wait == AUDIO_WAIT_NONE)
    {
        audio_wait_start(source, device, AUDIO_WAIT_SINK, AUDIO_SINK_MS);
    }
}

/**
 * advance_open() - Start an open stream the platform wants to play.
 * @source: the source
 * @device: the device, its stream open, no command under way
 *
 * Its media channel must be open. A stream the sink configured and never
 * started is given START_GRACE_MS for the sink's own Start first.
 */
static void advance_open(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->media.state != AUDIO_CHANNEL_OPEN || device->wanted != AUDIO_WANT_PLAY)
    {
        return;
    }
    if (device->mayStart)
    {
        initiator_simple(source, device, AVDTP_START);
    }
    else if (device->wait == AUDIO_WAIT_NONE)
    {
        audio_wait_start(source, device, AUDIO_WAIT_GRACE, START_GRACE_MS);
    }
}

/**
 * advance_stream() - Do what is next for a device with an open signalling channel.
 * @source: the source
 * @device: the device, with no command of the source's under way, played to or paused
 */
static void advance_stream(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->renew && device->wanted == AUDIO_WANT_PLAY && advance_renew(source, device))
    {
        return;
    }
    switch (device->state)
    {
    case AUDIO_SOURCE_STATE_IDLE:
        advance_idle(source, device);
        break;
    case AUDIO_SOURCE_STATE_CONFIGURED:
        advance_configured(source, device);
        break;
    case AUDIO_SOURCE_STATE_OPEN:
        advance_open(source, device);
        break;
    case AUDIO_SOURCE_STATE_STREAMING:
        if (device->wanted == AUDIO_WANT_PAUSE)
        {
            initiator_simple(source, device, AVDTP_SUSPEND);
        }
        break;
    default:
        break;
    }
}

/**
 * stream_advance() - Do what is next for a device, towards what the platform wants of it.
 * @source: the source
 * @device: the device
 *
 * Called after everything that may let it go on: the platform asked, a
 * record was read, a channel opened or closed, an answer or a command
 * came, a wait ended. Nothing is done while the device's record is asked
 * for or a command of the source's waits for its answer.
 */
void stream_advance(struct AudioSource *source, struct AudioDevice *device)
{
    if (!device->used || device->querying || device->pending != 0 || device->wanted == AUDIO_WANT_NONE)
    {
        return;
    }
    if (device->wanted == AUDIO_WANT_RELEASE)
    {
        advance_release(source, device);
    }
    else if (device->signaling.state == AUDIO_CHANNEL_OPEN)
    {
        advance_stream(source, device);
    }
    else if (device->signaling.state == AUDIO_CHANNEL_ABSENT)
    {
        advance_unconnected(source, device);
    }
}

/**
 * stream_wait_over() - A device's second timer expired.
 * @source: the source
 * @device: the device
 *
 * The sink that did not take its next step in time has its stream
 * aborted; the grace for the sink's Start is over; a collision's delay is
 * over and Set Configuration is sent again, when the endpoint is still
 * free and the stream still wanted; the sink that connected makes no
 * set-up of its own, and the source makes it.
 */
void stream_wait_over(struct AudioSource *source, struct AudioDevice *device)
{
    UBYTE wait = device->wait;

    device->wait = AUDIO_WAIT_NONE;
    if (wait == AUDIO_WAIT_SINK && device->pending == 0)
    {
        initiator_abort(source, device);
    }
    else if (wait == AUDIO_WAIT_GRACE)
    {
        device->mayStart = TRUE;
    }
    else if (wait == AUDIO_WAIT_RETRY && device->pending == 0 && audio_endpoint_holder(source) == NULL &&
             (device->wanted == AUDIO_WANT_PLAY || device->wanted == AUDIO_WANT_PAUSE))
    {
        initiator_configure(source, device);
        return;
    }
    stream_advance(source, device);
}
