/* SPDX-License-Identifier: MPL-2.0 */
/*
 * service.c - the audio service's decisions (service.h): the sink, the
 * player's start and stop, the volume.
 *
 * The source, the remote control and the player each know a device or a
 * stream only while they work with it; which device is the sink, and what
 * a player wants of it, is remembered here alone.
 */

#include "audio/service.h"

#include <string.h>

#include "audio/player.h"
#include "audio/remote.h"
#include "audio/source.h"

#define GAIN_STEP 0x1000u      /* what a volume key of a sink without a volume changes the gain by: a sixteenth */
#define PART_ALIGNMENT 16u     /* the parts' memory starts at a multiple of this; no type needs more */
#define BITPOOL_DEFAULT 0u     /* audio_source_play(): the source's own choice of the highest bitpool */

/* The service. The source's and the remote control's memory follows it. */
struct AudioService
{
    const struct AudioServiceOps *ops; /* what it calls */
    APTR                context;    /* the argument of those calls */
    struct AudioSource *source;     /* the audio source */
    struct Remote      *remote;     /* the remote control */
    ULONG               sink;       /* the sink the sound goes to, AUDIO_SERVICE_NONE for none */
    ULONG               rate;       /* the sampling frequency the driver plays at */
    ULONG               gain;       /* what the sound is scaled by here: a fraction of PLAYER_GAIN_FULL */
    UBYTE               level;      /* the sink's volume as last known, 0 to AUDIO_SERVICE_VOLUME_MAX */
    BOOL                levelKnown; /* level is valid */
    BOOL                chosen;     /* preferred is valid: the user chose a sink */
    UBYTE               preferred[AUDIO_SERVICE_ADDRESS_SIZE]; /* the address of the sink the user chose */
    BOOL                greeted;    /* the sink was connected to once, when the adapter came up */
    BOOL                playing;    /* a player plays: the driver runs */
    BOOL                blocked;    /* the sink is not played to yet: another device still holds the source's stream */
    BOOL                absolute;   /* the sink's own volume can be set */
    BOOL                remoteUp;   /* the remote control was told of the sink */
    UBYTE               block[AUDIO_SOURCE_BLOCK_SIZE]; /* a device's block, on its way to the source */
    ULONG               devices[AUDIO_SERVICE_DEVICES_MAX]; /* the devices looked through for a sink */
    struct Player       player;     /* the player */
};

_Static_assert(AUDIO_SOURCE_WAIT_FOREVER == AUDIO_SERVICE_WAIT_FOREVER && REMOTE_WAIT_FOREVER == AUDIO_SERVICE_WAIT_FOREVER,
               "wait forever");
_Static_assert(REMOTE_VOLUME_MAX == AUDIO_SERVICE_VOLUME_MAX, "the loudest volume");

_Static_assert((UBYTE)PLAYER_SEND_DONE == (UBYTE)AUDIO_SOURCE_SEND_DONE && (UBYTE)PLAYER_SEND_DONE == (UBYTE)REMOTE_SEND_DONE, "send: done");
_Static_assert((UBYTE)PLAYER_SEND_FULL == (UBYTE)AUDIO_SOURCE_SEND_FULL && (UBYTE)PLAYER_SEND_FULL == (UBYTE)REMOTE_SEND_FULL, "send: full");
_Static_assert((UBYTE)PLAYER_SEND_FAILED == (UBYTE)AUDIO_SOURCE_SEND_FAILED && (UBYTE)PLAYER_SEND_FAILED == (UBYTE)REMOTE_SEND_FAILED,
               "send: failed");

/**
 * op_query() - struct AudioSourceOps.query: passed on to the platform.
 * @context: the service
 * @device: the device
 *
 * Return: FALSE when it was not asked.
 */
static BOOL op_query(APTR context, ULONG device)
{
    struct AudioService *service = context;

    return service->ops->query(service->context, device);
}

/**
 * op_open() - The parts' open: passed on to the platform.
 * @context: the service
 * @device: the device
 * @psm: the PSM
 * @security: an enum HaraldSecurity
 *
 * Return: the channel, AUDIO_SERVICE_NONE when it cannot be opened.
 */
static ULONG op_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct AudioService *service = context;

    return service->ops->open(service->context, device, psm, security);
}

/**
 * op_close() - The parts' close: passed on to the platform.
 * @context: the service
 * @channel: the channel
 */
static void op_close(APTR context, ULONG channel)
{
    struct AudioService *service = context;

    service->ops->close(service->context, channel);
}

/**
 * op_send() - The parts' send, the player's too: passed on to the platform.
 * @context: the service
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * The three parts name the outcomes alike: done, full, failed.
 *
 * Return: an enum AudioSourceSend.
 */
static UBYTE op_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    struct AudioService *service = context;

    return service->ops->send(service->context, channel, data, length);
}

/**
 * op_store() - struct AudioSourceOps.store: passed on to the platform.
 * @context: the service
 * @device: the device
 * @block: the block
 * @length: its length in octets
 */
static void op_store(APTR context, ULONG device, const UBYTE *block, ULONG length)
{
    struct AudioService *service = context;

    service->ops->store(service->context, device, block, length);
}

/**
 * service_playback() - Tell the remote control whether sound goes out.
 * @service: the service
 */
static void service_playback(struct AudioService *service)
{
    remote_playback(service->remote, service->player.active ? REMOTE_PLAYBACK_PLAYING : REMOTE_PLAYBACK_PAUSED);
}

/**
 * op_notify() - struct AudioSourceOps.notify: something happened to a device's stream.
 * @context: the service
 * @device: the device
 * @notice: an enum AudioSourceNotice
 *
 * Whatever it is, the sink's stream no longer streams. Only a sink that
 * was refused because another device holds the stream is tried again, by
 * service_unblock(); for the rest the next player that starts asks anew.
 */
static void op_notify(APTR context, ULONG device, UBYTE notice)
{
    struct AudioService *service = context;

    if (device == service->sink)
    {
        service->blocked = (BOOL)(notice == AUDIO_SOURCE_NOTICE_BUSY);
        player_stop(&service->player);
        service_playback(service);
    }
}

/**
 * op_started() - struct AudioSourceOps.started: a device's stream streams.
 * @context: the service
 * @device: the device
 * @stream: the stream
 *
 * The device is the sink from now on. The remote control learns of it,
 * once; a stream nobody plays to, or one at another rate than the
 * driver's, is paused.
 */
static void op_started(APTR context, ULONG device, const struct AudioSourceStream *stream)
{
    struct AudioService *service = context;
    struct AudioSourceDeviceInfo info;
    BOOL initiated = FALSE;

    for (ULONG index = 0; audio_source_device(service->source, index, &info); index++)
    {
        initiated = (BOOL)(initiated || (info.device == device && info.initiator));
    }
    service->blocked = FALSE;
    if (device != service->sink)
    {
        service->sink = device;
        service->remoteUp = FALSE;
        service->absolute = FALSE;
        service->gain = PLAYER_GAIN_FULL;
    }
    if (!service->remoteUp)
    {
        service->remoteUp = remote_audio_up(service->remote, device, initiated, initiated);
    }
    if (!service->playing || stream->rate != service->rate || !player_start(&service->player, stream))
    {
        audio_source_pause(service->source, device);
    }
    service_playback(service);
}

static const struct AudioSourceOps sourceOps = {op_query, op_open, op_close, op_send, op_store, op_notify, op_started};

/**
 * op_remote_notify() - struct RemoteOps.notify: something happened to a device's control channel.
 * @context: the service
 * @device: the device
 * @notice: an enum RemoteNotice
 *
 * Without the channel the sink's volume cannot be set.
 */
static void op_remote_notify(APTR context, ULONG device, UBYTE notice)
{
    struct AudioService *service = context;

    if (device == service->sink && notice != REMOTE_NOTICE_READY)
    {
        service->absolute = FALSE;
    }
}

/**
 * service_step() - Change the gain by a step, within nothing and full.
 * @service: the service
 * @up: louder
 */
static void service_step(struct AudioService *service, BOOL up)
{
    if (up)
    {
        service->gain = service->gain + GAIN_STEP < PLAYER_GAIN_FULL ? service->gain + GAIN_STEP : PLAYER_GAIN_FULL;
    }
    else
    {
        service->gain = service->gain > GAIN_STEP ? service->gain - GAIN_STEP : 0;
    }
}

/**
 * op_button() - struct RemoteOps.button: a button of a device went down or up.
 * @context: the service
 * @device: the device
 * @operation: an enum RemoteOperation
 * @down: it went down
 *
 * The volume keys of a sink that has no volume of its own change the
 * gain here. The other buttons do nothing yet.
 */
static void op_button(APTR context, ULONG device, UBYTE operation, BOOL down)
{
    struct AudioService *service = context;
    BOOL key = (BOOL)(operation == REMOTE_OPERATION_VOLUME_UP || operation == REMOTE_OPERATION_VOLUME_DOWN);

    if (device == service->sink && down && key && !service->absolute)
    {
        service_step(service, (BOOL)(operation == REMOTE_OPERATION_VOLUME_UP));
    }
}

/**
 * op_volume() - struct RemoteOps.volume: the device's volume is now this.
 * @context: the service
 * @device: the device
 * @volume: the volume, 0 to REMOTE_VOLUME_MAX
 *
 * It is kept for the programs that ask (audio_service_state()).
 */
static void op_volume(APTR context, ULONG device, UBYTE volume)
{
    struct AudioService *service = context;

    if (device == service->sink)
    {
        service->level = volume;
        service->levelKnown = TRUE;
    }
}

/**
 * op_absolute() - struct RemoteOps.absolute: whether the device's volume can be set.
 * @context: the service
 * @device: the device
 * @supported: it can
 *
 * A sink whose volume is set is sent the sound as it is.
 */
static void op_absolute(APTR context, ULONG device, BOOL supported)
{
    struct AudioService *service = context;

    if (device != service->sink)
    {
        return;
    }
    service->absolute = supported;
    service->gain = PLAYER_GAIN_FULL;
}

static const struct RemoteOps remoteOps = {op_open, op_close, op_send, op_remote_notify, op_button, op_volume, op_absolute};

/**
 * service_play() - Make the source play to the sink, connecting to it if need be.
 * @service: the service
 */
static void service_play(struct AudioService *service)
{
    service->blocked = FALSE;
    if (service->sink != AUDIO_SERVICE_NONE)
    {
        audio_source_play(service->source, service->sink, service->rate, BITPOOL_DEFAULT);
    }
}

/**
 * service_unblock() - Something happened that may have ended another device's stream: try the sink again.
 * @service: the service
 *
 * A sink the user changes to while a player plays is refused until the
 * sink before it has closed its stream, or has not answered in time. It
 * is refused again for as long as that takes.
 */
static void service_unblock(struct AudioService *service)
{
    if (service->blocked && service->playing)
    {
        service_play(service);
    }
}

/**
 * service_present() - A paired sink is connected, or is to be: tell the source, with the block kept for it.
 * @service: the service
 * @device: the device
 *
 * The first one is the sink.
 */
static void service_present(struct AudioService *service, ULONG device)
{
    ULONG length = service->ops->load(service->context, device, service->block, sizeof(service->block));

    audio_source_present(service->source, device, length != 0 ? service->block : NULL, length);
    if (service->sink == AUDIO_SERVICE_NONE)
    {
        service->sink = device;
    }
}

/**
 * service_is_sink() - Whether a device is a paired audio sink.
 * @service: the service
 * @device: the device
 * @found: where what the stack knows of it goes
 *
 * Return: TRUE when the stack knows it to have the Audio Sink service.
 */
static BOOL service_is_sink(const struct AudioService *service, ULONG device, struct AudioServiceDevice *found)
{
    return (BOOL)(service->ops->device(service->context, device, found) && found->paired && found->sink);
}

/**
 * service_is_chosen() - Whether a device is the sink the user chose.
 * @service: the service
 * @found: what the stack knows of the device
 *
 * Return: TRUE when the user chose one and this is it.
 */
static BOOL service_is_chosen(const struct AudioService *service, const struct AudioServiceDevice *found)
{
    return (BOOL)(service->chosen && memcmp(found->address, service->preferred, AUDIO_SERVICE_ADDRESS_SIZE) == 0);
}

/**
 * service_search() - Look for a sink among the paired devices.
 * @service: the service
 * @chosenOnly: only the one the user chose will do
 *
 * Return: the sink the user chose, else the first paired audio sink; AUDIO_SERVICE_NONE when there is none.
 */
static ULONG service_search(struct AudioService *service, BOOL chosenOnly)
{
    ULONG count = service->ops->devices(service->context, service->devices, AUDIO_SERVICE_DEVICES_MAX);
    ULONG first = AUDIO_SERVICE_NONE;

    for (ULONG index = 0; index < count; index++)
    {
        struct AudioServiceDevice found;

        if (!service_is_sink(service, service->devices[index], &found))
        {
            continue;
        }
        if (service_is_chosen(service, &found))
        {
            return service->devices[index];
        }
        first = first == AUDIO_SERVICE_NONE ? service->devices[index] : first;
    }

    return chosenOnly ? AUDIO_SERVICE_NONE : first;
}

/**
 * service_find_sink() - Tell the source of the sink to play to, looking for one when there is none.
 * @service: the service
 *
 * It is the sink there is, else the one the user chose, else the first
 * paired audio sink; the source connects to it when it is asked to play.
 * The sink there is is told again because the source forgets a device
 * whose connection ended, and does not play to one it does not know.
 */
static void service_find_sink(struct AudioService *service)
{
    ULONG sink = service->sink != AUDIO_SERVICE_NONE ? service->sink : service_search(service, FALSE);

    if (sink != AUDIO_SERVICE_NONE)
    {
        service_present(service, sink);
    }
}

/**
 * service_no_sink() - There is no sink any more: forget it and what is known of its volume.
 * @service: the service
 */
static void service_no_sink(struct AudioService *service)
{
    service->sink = AUDIO_SERVICE_NONE;
    service->blocked = FALSE;
    service->remoteUp = FALSE;
    service->absolute = FALSE;
    service->levelKnown = FALSE;
    service->gain = PLAYER_GAIN_FULL;
}

/**
 * service_use() - Play to another sink from now on.
 * @service: the service
 * @device: the sink
 *
 * The sink before it is let go; a player that plays is heard on the new
 * one as soon as the old one's stream has ended.
 */
static void service_use(struct AudioService *service, ULONG device)
{
    if (device == service->sink)
    {
        return;
    }
    if (service->sink != AUDIO_SERVICE_NONE)
    {
        player_stop(&service->player);
        audio_source_release(service->source, service->sink);
        remote_release(service->remote, service->sink);
    }
    service_no_sink(service);
    service_present(service, device);
    if (service->playing)
    {
        service_play(service);
    }
}

/**
 * service_room() - The memory a part takes, so that what follows it is aligned.
 * @size: the part's size in octets
 *
 * Return: the size, rounded up.
 */
static ULONG service_room(ULONG size)
{
    return (size + PART_ALIGNMENT - 1) / PART_ALIGNMENT * PART_ALIGNMENT;
}

/**
 * audio_service_size() - How much memory a service needs.
 *
 * Return: the size in octets, the source's and the remote control's memory included.
 */
ULONG audio_service_size(void)
{
    return service_room(sizeof(struct AudioService)) + service_room(audio_source_size()) + remote_size();
}

/**
 * audio_service_init() - Make a service of memory.
 * @service: audio_service_size() octets, aligned as AllocVec() aligns them
 * @ops: what the service calls; it must outlive the service
 * @context: the argument of those calls
 * @now: the time, in milliseconds; it may wrap
 */
void audio_service_init(struct AudioService *service, const struct AudioServiceOps *ops, APTR context, ULONG now)
{
    UBYTE *parts = (UBYTE *)service + service_room(sizeof(*service));

    memset(service, 0, sizeof(*service));
    service->ops = ops;
    service->context = context;
    service->source = (struct AudioSource *)parts;
    service->remote = (struct Remote *)(parts + service_room(audio_source_size()));
    service->sink = AUDIO_SERVICE_NONE;
    service->gain = PLAYER_GAIN_FULL;
    service->rate = AUDIO_SOURCE_RATE_44100;
    audio_source_init(service->source, &sourceOps, service, now);
    remote_init(service->remote, &remoteOps, service, now, now);
    player_init(&service->player, op_send, service);
}

/**
 * audio_service_chosen() - The user chose a sink before this start: prefer it.
 * @service: the service
 * @address: the sink's address
 */
void audio_service_chosen(struct AudioService *service, const UBYTE *address)
{
    memcpy(service->preferred, address, AUDIO_SERVICE_ADDRESS_SIZE);
    service->chosen = TRUE;
}

/**
 * audio_service_stop() - End everything: every stream and every channel is closed.
 * @service: the service
 */
void audio_service_stop(struct AudioService *service)
{
    audio_source_stop(service->source);
    remote_stop(service->remote);
}

/**
 * audio_service_adapter_running() - An adapter runs: connect to the sink, once.
 * @service: the service
 *
 * Headphones that are switched on when the machine starts are then ready
 * before the first sound, and their volume and buttons are served. The
 * stream is set up as for a player and paused when it starts, since
 * nobody plays: a connection with nothing on it is one a headset was seen
 * to end after a few seconds. It is tried once: a sink that does not
 * answer is connected to when a player starts, as ever.
 */
void audio_service_adapter_running(struct AudioService *service)
{
    if (service->greeted)
    {
        return;
    }
    service->greeted = TRUE;
    service_find_sink(service);
    service_play(service);
}

/**
 * audio_service_adapter_removed() - An adapter is gone: a sink that was its device is the sink no longer.
 * @service: the service
 *
 * The devices of an adapter go with it, their handles too, and no event
 * says so for each. The sink is asked for: one the stack no longer knows
 * is let go, and the next adapter that runs is connected from as the
 * first was, so that headphones are heard again once their adapter is
 * back.
 */
void audio_service_adapter_removed(struct AudioService *service)
{
    struct AudioServiceDevice found;

    if (service->sink == AUDIO_SERVICE_NONE || service->ops->device(service->context, service->sink, &found))
    {
        return;
    }
    player_stop(&service->player);
    audio_source_gone(service->source, service->sink);
    remote_gone(service->remote, service->sink);
    service_no_sink(service);
    service->greeted = FALSE;
}

/**
 * audio_service_connected() - A paired sink has connected: the sink a player waits for is played to.
 * @service: the service
 * @device: the device
 *
 * One that connected by itself is left to set the stream up if it does;
 * the source sees to that (audio_source_connected()).
 */
void audio_service_connected(struct AudioService *service, ULONG device)
{
    service_present(service, device);
    audio_source_connected(service->source, device);
    if (service->playing && device == service->sink && !service->player.active)
    {
        service_play(service);
    }
}

/**
 * audio_service_device_changed() - A device changed: one no longer connected is gone for the parts.
 * @service: the service
 * @device: the device
 *
 * The sink that is gone stays the sink: the next player connects to it
 * again. One the user has forgotten does not, since connecting to it
 * would pair with it again: the next player looks for another.
 */
void audio_service_device_changed(struct AudioService *service, ULONG device)
{
    struct AudioServiceDevice found;
    BOOL known = service->ops->device(service->context, device, &found);

    if (known && found.connected)
    {
        return;
    }
    audio_source_gone(service->source, device);
    remote_gone(service->remote, device);
    if (device == service->sink)
    {
        player_stop(&service->player);
        service->remoteUp = FALSE;
        service->absolute = FALSE;
        if (known && !found.paired)
        {
            service_no_sink(service);
        }
    }
    service_unblock(service);
}

/**
 * audio_service_answer() - The answer to a query for a device's service records, or its failure.
 * @service: the service
 * @device: the device
 * @answer: the answer: a sequence of attribute lists; NULL when the query failed
 * @length: its length in octets
 */
void audio_service_answer(struct AudioService *service, ULONG device, const UBYTE *answer, ULONG length)
{
    audio_source_services(service->source, device, answer, length);
}

/**
 * audio_service_channel_opened() - A channel a part opened is open.
 * @service: the service
 * @channel: the channel
 * @mtu: the largest payload to send on it
 *
 * Both parts are told: each knows its own.
 */
void audio_service_channel_opened(struct AudioService *service, ULONG channel, ULONG mtu)
{
    audio_source_channel_opened(service->source, channel, mtu);
    remote_channel_opened(service->remote, channel, mtu);
}

/**
 * audio_service_channel_incoming() - A device opened a channel on one of the listeners.
 * @service: the service
 * @device: the device
 * @psm: the listener's PSM: AUDIO_SOURCE_PSM or REMOTE_PSM_CONTROL
 * @channel: the channel
 * @mtu: the largest payload to send on it
 */
void audio_service_channel_incoming(struct AudioService *service, ULONG device, UWORD psm, ULONG channel, ULONG mtu)
{
    if (psm == AUDIO_SOURCE_PSM)
    {
        service_present(service, device);
        audio_source_channel_incoming(service->source, device, psm, channel, mtu);
    }
    else
    {
        remote_channel_incoming(service->remote, device, psm, channel, mtu);
    }
}

/**
 * audio_service_channel_closed() - A channel closed, or never opened.
 * @service: the service
 * @channel: the channel
 */
void audio_service_channel_closed(struct AudioService *service, ULONG channel)
{
    audio_source_channel_closed(service->source, channel);
    remote_channel_closed(service->remote, channel);
    service_unblock(service);
}

/**
 * audio_service_channel_data() - A payload arrived on a channel.
 * @service: the service
 * @channel: the channel
 * @data: the payload, the platform's again when this returns
 * @length: its length in octets
 */
void audio_service_channel_data(struct AudioService *service, ULONG channel, const UBYTE *data, ULONG length)
{
    audio_source_channel_data(service->source, channel, data, length);
    remote_channel_data(service->remote, channel, data, length);
    service_unblock(service);
}

/**
 * audio_service_channel_writable() - A channel has room again: the media channel's packets go out, the parts' messages too.
 * @service: the service
 * @channel: the channel
 */
void audio_service_channel_writable(struct AudioService *service, ULONG channel)
{
    if (service->player.active && channel == service->player.channel)
    {
        player_writable(&service->player);
    }
    audio_source_channel_writable(service->source, channel);
    remote_channel_writable(service->remote, channel);
}

/**
 * audio_service_play() - A player plays: connect to the sink if need be, and stream to it.
 * @service: the service
 * @rate: the sampling frequency the driver plays at
 */
void audio_service_play(struct AudioService *service, ULONG rate)
{
    service->playing = TRUE;
    service->rate = rate;
    service_find_sink(service);
    service_play(service);
}

/**
 * audio_service_samples() - Sound of the player's.
 * @service: the service
 * @rate: the sampling frequency the driver plays at
 * @samples: signed 16-bit, left then right; the platform's again when this returns
 * @frames: sample frames in samples
 *
 * Sound from a player that started before the service did counts as its
 * start.
 */
void audio_service_samples(struct AudioService *service, ULONG rate, const WORD *samples, ULONG frames)
{
    if (!service->playing)
    {
        audio_service_play(service, rate);
    }
    player_samples(&service->player, samples, frames, service->gain);
}

/**
 * audio_service_pause() - The player stopped: suspend the stream.
 * @service: the service
 */
void audio_service_pause(struct AudioService *service)
{
    service->playing = FALSE;
    if (service->sink != AUDIO_SERVICE_NONE)
    {
        audio_source_pause(service->source, service->sink);
    }
}

/**
 * audio_service_set_volume() - Set the sink's volume: its own when it has one, else the gain here.
 * @service: the service
 * @volume: the volume, 0 to AUDIO_SERVICE_VOLUME_MAX
 */
void audio_service_set_volume(struct AudioService *service, UBYTE volume)
{
    UBYTE level = volume < AUDIO_SERVICE_VOLUME_MAX ? volume : AUDIO_SERVICE_VOLUME_MAX;

    if (service->sink == AUDIO_SERVICE_NONE)
    {
        return;
    }
    if (service->absolute)
    {
        (void)remote_set_volume(service->remote, service->sink, level);
    }
    else
    {
        service->gain = ((ULONG)level + 1) * (PLAYER_GAIN_FULL / (AUDIO_SERVICE_VOLUME_MAX + 1));
    }
    service->level = level;
    service->levelKnown = TRUE;
}

/**
 * audio_service_set_sink() - The user chose a sink: remember it, and use it if it is a paired audio sink.
 * @service: the service
 * @address: the sink's address
 *
 * The platform keeps the choice for the next start.
 */
void audio_service_set_sink(struct AudioService *service, const UBYTE *address)
{
    audio_service_chosen(service, address);
    service->ops->choose(service->context, service->preferred);

    ULONG sink = service_search(service, TRUE);

    if (sink != AUDIO_SERVICE_NONE)
    {
        service_use(service, sink);
    }
}

/**
 * audio_service_state() - Copy out how things stand.
 * @service: the service
 * @state: where it goes
 */
void audio_service_state(const struct AudioService *service, struct AudioServiceState *state)
{
    state->sink = service->sink;
    state->streaming = service->player.active;
    state->volumeKnown = service->levelKnown;
    state->volume = service->level;
}

/**
 * audio_service_time() - Tell the service the time.
 * @service: the service
 * @now: the time, in milliseconds; it may wrap
 *
 * What has expired by now is acted on.
 */
void audio_service_time(struct AudioService *service, ULONG now)
{
    audio_source_time(service->source, now);
    remote_time(service->remote, now);
    service_unblock(service);
}

/**
 * audio_service_wait() - How long the platform may wait before the next audio_service_time().
 * @service: the service
 *
 * Return: milliseconds, AUDIO_SERVICE_WAIT_FOREVER when nothing is timed.
 */
ULONG audio_service_wait(const struct AudioService *service)
{
    ULONG source = audio_source_wait(service->source);
    ULONG remote = remote_wait(service->remote);

    return source < remote ? source : remote;
}
