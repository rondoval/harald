/* SPDX-License-Identifier: MPL-2.0 */
/*
 * channel.c - a device's two channels on the AVDTP PSM (AVDTP 5.4.6):
 * the signalling channel, one per device for as long as the device is
 * served, and the media channel of its stream.
 *
 * - The signalling channel is opened by the source when the platform
 *   plays to a sink that has none, or taken when the sink opens it. One
 *   the sink opens while the source's own is still opening wins, and the
 *   source's is closed: it is the one that is open already.
 * - A sink may refuse the source's signalling channel because it is about
 *   to open its own. The source asks once more, AUDIO_SETUP_MS later, when
 *   the sink has not opened one by then.
 * - The media channel is opened by whoever sent Open, once its answer
 *   accepted it (8.12.2). A second channel the sink opens is taken as the
 *   media channel while the stream waits for the sink to open it, and is
 *   closed otherwise.
 * - When the signalling channel goes, the session is over: the media
 *   channel is closed and the stream is idle, without a signal.
 * - When the media channel goes while the stream is open or streaming,
 *   the stream is aborted, so that both sides are idle again (GAVDP
 *   3.1.1's note on a transport that cannot be established).
 */

#include "audio/source_private.h"

/**
 * channel_drop() - Forget a channel.
 * @channel: the channel
 */
static void channel_drop(struct AudioChannel *channel)
{
    channel->state = AUDIO_CHANNEL_ABSENT;
    channel->id = AUDIO_SOURCE_CHANNEL_NONE;
    channel->mtu = 0;
}

/**
 * channel_take() - Make a channel of what the platform names.
 * @channel: the channel
 * @id: the platform's name for it
 * @mtu: the largest message to send on it
 * @state: an enum AudioChannelState
 */
static void channel_take(struct AudioChannel *channel, ULONG id, ULONG mtu, UBYTE state)
{
    channel->id = id;
    channel->mtu = mtu;
    channel->state = state;
}

/**
 * channel_owner() - Find the device a channel belongs to.
 * @source: the source
 * @channel: the platform's name for the channel
 * @media: where it goes whether it is the media channel
 *
 * Return: the device, NULL when the source has no such channel.
 */
static struct AudioDevice *channel_owner(struct AudioSource *source, ULONG channel, BOOL *media)
{
    for (ULONG slot = 0; slot < AUDIO_SOURCE_DEVICES; slot++)
    {
        struct AudioDevice *device = &source->devices[slot];

        if (!device->used || channel == AUDIO_SOURCE_CHANNEL_NONE)
        {
            continue;
        }
        if (device->signaling.state != AUDIO_CHANNEL_ABSENT && device->signaling.id == channel)
        {
            *media = FALSE;
            return device;
        }
        if (device->media.state != AUDIO_CHANNEL_ABSENT && device->media.id == channel)
        {
            *media = TRUE;
            return device;
        }
    }

    return NULL;
}

/**
 * channel_open_signaling() - Open a signalling channel to a device.
 * @source: the source
 * @device: the device
 *
 * A channel that cannot be opened gives the platform's wish up.
 */
void channel_open_signaling(struct AudioSource *source, struct AudioDevice *device)
{
    ULONG id = source->ops->open(source->context, device->id, AUDIO_SOURCE_PSM, AUDIO_SOURCE_SECURITY);

    if (id == AUDIO_SOURCE_CHANNEL_NONE)
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_FAILED);
        return;
    }
    channel_take(&device->signaling, id, 0, AUDIO_CHANNEL_OPENING);
}

/**
 * channel_open_media() - Open the media channel of a stream whose Open the sink accepted.
 * @source: the source
 * @device: the device
 *
 * A channel that cannot be opened aborts the stream, and the platform's
 * wish for it ends.
 */
void channel_open_media(struct AudioSource *source, struct AudioDevice *device)
{
    ULONG id = source->ops->open(source->context, device->id, AUDIO_SOURCE_PSM, AUDIO_SOURCE_SECURITY);

    if (id == AUDIO_SOURCE_CHANNEL_NONE)
    {
        audio_wish_end(device);
        initiator_abort(source, device);
        return;
    }
    channel_take(&device->media, id, 0, AUDIO_CHANNEL_OPENING);
}

/**
 * channel_close_media() - Close a device's media channel, open or opening.
 * @source: the source
 * @device: the device
 */
void channel_close_media(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->media.state != AUDIO_CHANNEL_ABSENT)
    {
        source->ops->close(source->context, device->media.id);
        channel_drop(&device->media);
    }
}

/**
 * channel_end() - A device's signalling session is over.
 * @source: the source
 * @device: the device
 * @close: close the signalling channel too; FALSE when it is gone already
 *
 * The media channel is closed and the stream is idle; what was sent or
 * received of a signal and the command under way are forgotten. A wish of
 * the platform's that had no stream yet is given up as failed; one whose
 * stream ends is told by the stream's end.
 */
void channel_end(struct AudioSource *source, struct AudioDevice *device, BOOL close)
{
    BOOL setup = (BOOL)((device->wanted == AUDIO_WANT_PLAY || device->wanted == AUDIO_WANT_PAUSE) &&
                        !stream_live(device->state));

    channel_close_media(source, device);
    if (close && device->signaling.state != AUDIO_CHANNEL_ABSENT)
    {
        source->ops->close(source->context, device->signaling.id);
    }
    channel_drop(&device->signaling);
    signal_reset(device);
    device->pending = 0;
    device->wait = AUDIO_WAIT_NONE;
    stream_state(source, device, AUDIO_SOURCE_STATE_IDLE);
    if (setup)
    {
        audio_give_up(source, device, AUDIO_SOURCE_NOTICE_FAILED);
    }
    else
    {
        device->wanted = AUDIO_WANT_NONE;
    }
}

/**
 * audio_source_channel_opened() - A channel the source opened is open.
 * @source: the source
 * @channel: the channel, as struct AudioSourceOps.open returned it
 * @mtu: the largest message to send on it
 */
void audio_source_channel_opened(struct AudioSource *source, ULONG channel, ULONG mtu)
{
    BOOL media;
    struct AudioDevice *device = channel_owner(source, channel, &media);
    struct AudioChannel *opened = NULL;

    if (device != NULL)
    {
        opened = media ? &device->media : &device->signaling;
    }
    if (opened == NULL || opened->state != AUDIO_CHANNEL_OPENING)
    {
        return;
    }
    opened->state = AUDIO_CHANNEL_OPEN;
    opened->mtu = mtu;
    stream_advance(source, device);
}

/**
 * channel_take_signaling() - The device opened its signalling channel.
 * @source: the source
 * @device: the device
 * @channel: the channel
 * @mtu: the largest message to send on it
 *
 * The source's own, when it is still opening, is closed. The device is
 * given AUDIO_SETUP_MS to go on and set the stream up.
 */
static void channel_take_signaling(struct AudioSource *source, struct AudioDevice *device, ULONG channel, ULONG mtu)
{
    if (device->signaling.state == AUDIO_CHANNEL_OPENING)
    {
        source->ops->close(source->context, device->signaling.id);
    }
    channel_take(&device->signaling, channel, mtu, AUDIO_CHANNEL_OPEN);
    signal_reset(device);
    audio_wait_start(source, device, AUDIO_WAIT_SETUP, AUDIO_SETUP_MS);
    stream_advance(source, device);
}

/**
 * audio_source_channel_incoming() - A device opened a channel.
 * @source: the source
 * @device: the device, as audio_source_present() named it
 * @psm: the PSM it opened
 * @channel: the platform's name for the channel
 * @mtu: the largest message to send on it
 *
 * The channel is closed again when the device is not one the source was
 * told of, the PSM is not AVDTP's, or neither a signalling channel nor a
 * media channel is wanted of the device.
 */
void audio_source_channel_incoming(struct AudioSource *source, ULONG device, UWORD psm, ULONG channel, ULONG mtu)
{
    struct AudioDevice *owner = audio_device_find(source, device);

    if (owner == NULL || psm != AUDIO_SOURCE_PSM)
    {
        source->ops->close(source->context, channel);
        return;
    }
    if (owner->signaling.state != AUDIO_CHANNEL_OPEN)
    {
        channel_take_signaling(source, owner, channel, mtu);
        return;
    }
    if (owner->state != AUDIO_SOURCE_STATE_OPEN || owner->media.state != AUDIO_CHANNEL_ABSENT)
    {
        source->ops->close(source->context, channel);
        return;
    }
    channel_take(&owner->media, channel, mtu, AUDIO_CHANNEL_OPEN);
    if (owner->wait == AUDIO_WAIT_SINK)
    {
        owner->wait = AUDIO_WAIT_NONE;
    }
    stream_advance(source, owner);
}

/**
 * channel_media_closed() - A device's media channel closed, or never opened.
 * @source: the source
 * @device: the device; its media channel is forgotten already
 *
 * A stream that was being closed or aborted is idle now; an open or
 * streaming one has lost its transport and is aborted, and the
 * platform's wish for it ends.
 */
static void channel_media_closed(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->state == AUDIO_SOURCE_STATE_CLOSING || device->state == AUDIO_SOURCE_STATE_ABORTING)
    {
        stream_state(source, device, AUDIO_SOURCE_STATE_IDLE);
    }
    else if (stream_live(device->state))
    {
        audio_wish_end(device);
        initiator_abort(source, device);
    }
    stream_advance(source, device);
}

/**
 * channel_refused() - The sink refused the source's signalling channel: leave it time for its own, once.
 * @source: the source
 * @device: the device, its signalling channel closed
 *
 * The platform's wish to play stays. When the sink opens no channel in
 * time, the source asks for its own again (stream.c). A sink whose
 * connection ended does not come here: the platform has told of that
 * (audio_source_gone()) and the source has forgotten the device.
 *
 * Return: FALSE when the channel was open, nobody plays, or it was refused before.
 */
static BOOL channel_refused(struct AudioSource *source, struct AudioDevice *device)
{
    if (device->signaling.state != AUDIO_CHANNEL_OPENING || device->wanted != AUDIO_WANT_PLAY || device->reopened)
    {
        return FALSE;
    }
    channel_drop(&device->signaling);
    device->reopened = TRUE;
    audio_wait_start(source, device, AUDIO_WAIT_SETUP, AUDIO_SETUP_MS);

    return TRUE;
}

/**
 * audio_source_channel_closed() - A channel closed, or one the source asked for never opened.
 * @source: the source
 * @channel: the channel; its name is free from now on
 */
void audio_source_channel_closed(struct AudioSource *source, ULONG channel)
{
    BOOL media;
    struct AudioDevice *device = channel_owner(source, channel, &media);

    if (device == NULL)
    {
        return;
    }
    if (!media)
    {
        if (!channel_refused(source, device))
        {
            channel_end(source, device, FALSE);
        }
        return;
    }
    channel_drop(&device->media);
    channel_media_closed(source, device);
}

/**
 * audio_source_channel_data() - A message arrived on a channel.
 * @source: the source
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * Signals are taken; what arrives on a media channel is dropped (no
 * service that sends anything back is configured).
 */
void audio_source_channel_data(struct AudioSource *source, ULONG channel, const UBYTE *data, ULONG length)
{
    BOOL media;
    struct AudioDevice *device = channel_owner(source, channel, &media);

    if (device != NULL && !media && device->signaling.state == AUDIO_CHANNEL_OPEN)
    {
        signal_receive(source, device, data, length);
    }
}

/**
 * audio_source_channel_writable() - A channel that refused a message has room again.
 * @source: the source
 * @channel: the channel
 *
 * The signals that found no room go out now. A media channel is the platform's own.
 */
void audio_source_channel_writable(struct AudioSource *source, ULONG channel)
{
    BOOL media;
    struct AudioDevice *device = channel_owner(source, channel, &media);

    if (device != NULL && !media)
    {
        signal_flush(source, device);
    }
}
