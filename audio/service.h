/* SPDX-License-Identifier: MPL-2.0 */
/*
 * service.h - the audio service's decisions, as its platform sees them:
 * which paired speaker or headphones (the sink) the sound goes to, when it
 * is connected to, and whose volume is changed.
 *
 * The service is the portable part between the stack's events and three
 * others, which it owns: the audio source (audio/source.h), the remote
 * control (audio/remote.h) and the player (audio/player.h). It makes no
 * operating-system calls and allocates nothing: the platform gives it its
 * memory (audio_service_size(), audio_service_init()), tells it what the
 * stack and the AHI driver report and the time, and does what it asks for
 * (struct AudioServiceOps). One context runs a service; nothing here
 * locks. The memory must be aligned as AllocVec() aligns it, and must not
 * move once it is initialised.
 *
 * The platform with harald.library (libraries/harald.h) and the AHI
 * driver (audio/link.h):
 *
 *     at start                      audio_service_init(), then
 *                                   audio_service_chosen() with the choice
 *                                   kept from before
 *     an adapter runs               audio_service_adapter_running()
 *     ADAPTER_REMOVED               audio_service_adapter_removed()
 *     SERVICE_PRESENT               audio_service_connected()
 *     DEVICE_CHANGED                audio_service_device_changed()
 *     REQUEST_COMPLETE of a query   audio_service_answer()
 *     CHANNEL_OPEN with a listener  audio_service_channel_incoming()
 *     CHANNEL_OPEN without one      audio_service_channel_opened()
 *     CHANNEL_CLOSED                audio_service_channel_closed()
 *     CHANNEL_DATA                  audio_service_channel_data()
 *     CHANNEL_WRITABLE              audio_service_channel_writable()
 *     the driver's start            audio_service_play()
 *     the driver's sound            audio_service_samples()
 *     the driver's stop             audio_service_pause()
 *     a program's request           audio_service_set_volume() or
 *                                   audio_service_set_sink(), then
 *                                   audio_service_state()
 *     after every wait              audio_service_time(); wait at most
 *                                   audio_service_wait() milliseconds
 *     at the end                    audio_service_stop()
 *
 * Decided here:
 *
 * - The sink: the one that is connected, else the one the user chose, else
 *   the first paired device known to be an audio sink. It is connected to
 *   once when the adapter comes up, and when a player starts.
 * - A sink whose connection ended stays the sink: the next player connects
 *   to it again. One the user has forgotten does not, since connecting to
 *   it would pair with it again: the next player looks for another.
 * - A sink that connects by itself while a player plays is played to. It may
 *   set the stream up itself: the source waits for that (audio/source.h).
 * - There is one stream. When the user changes to another sink while a
 *   player plays, the sink before it closes its stream first; the new one
 *   is then connected to and played to, without the player's doing.
 * - The stream stays open while the player pauses: it is suspended, and
 *   started again with the next sound.
 * - Volume: the sink's volume is the sink's. AHI's output volume is not
 *   passed on: it is a preference AHI applies whenever a player starts,
 *   and set a pair of headphones to full each time (seen on hardware). A
 *   sink without a volume of its own gets its sound scaled here by its
 *   own volume keys.
 * - The sink's other buttons are accepted and do nothing yet.
 */

#ifndef HARALD_AUDIO_SERVICE_H
#define HARALD_AUDIO_SERVICE_H

#include <exec/types.h>

struct AudioService;

#define AUDIO_SERVICE_NONE 0u                  /* no device, no channel: HARALD_HANDLE_NONE */
#define AUDIO_SERVICE_ADDRESS_SIZE 6u          /* a device address, most significant octet first */
#define AUDIO_SERVICE_DEVICES_MAX 64u          /* devices looked through for a sink */
#define AUDIO_SERVICE_VOLUME_MAX 127u          /* the loudest volume of a sink */
#define AUDIO_SERVICE_WAIT_FOREVER 0xFFFFFFFFu /* audio_service_wait(): nothing is timed */

/* What the stack knows of a device, struct AudioServiceOps.device. */
struct AudioServiceDevice
{
    UBYTE address[AUDIO_SERVICE_ADDRESS_SIZE]; /* its address */
    BOOL  paired;                              /* it is paired */
    BOOL  connected;                           /* it is connected */
    BOOL  sink;                                /* it is known to have the Audio Sink service */
};

/* How things stand, audio_service_state(). */
struct AudioServiceState
{
    ULONG sink;        /* the sink, AUDIO_SERVICE_NONE for none */
    BOOL  streaming;   /* sound goes out to it now */
    BOOL  volumeKnown; /* volume is valid */
    UBYTE volume;      /* its volume as last known, 0 to AUDIO_SERVICE_VOLUME_MAX */
};

/*
 * What the service calls. A device is named by the platform's number for
 * it (a HaraldHandle), a channel by the one open() or
 * audio_service_channel_incoming() gave. Every function is called from
 * inside one of the service's own functions, and must not call the service
 * back.
 */
struct AudioServiceOps
{
    /* The devices the stack knows (HaraldGetDevices()): up to max of them
     * into devices. Returns how many it wrote. */
    ULONG (*devices)(APTR context, ULONG *devices, ULONG max);
    /* What the stack knows of a device (HaraldGetDeviceInfo()). FALSE when
     * it does not know the device any more; found is then not valid. */
    BOOL (*device)(APTR context, ULONG device, struct AudioServiceDevice *found);
    /* The block kept with a device's bond (HaraldGetDeviceData() with the
     * tag AUDIO_SOURCE_SINK_SERVICE). Returns its length, 0 when there is
     * none or it does not fit capacity. */
    ULONG (*load)(APTR context, ULONG device, UBYTE *block, ULONG capacity);
    /* Keep a block with a device's bond (HaraldSetDeviceData() with that
     * tag). The block is the service's only until the call returns. */
    void (*store)(APTR context, ULONG device, const UBYTE *block, ULONG length);
    /* Keep the address of the sink the user chose, for the next start. */
    void (*choose)(APTR context, const UBYTE *address);
    /* Ask the device for its Audio Sink service records
     * (HaraldQueryServices()). audio_service_answer() follows. FALSE: not
     * asked. */
    BOOL (*query)(APTR context, ULONG device);
    /* Open a channel to the device (HaraldOpenChannel()); security is an
     * enum HaraldSecurity. Returns the channel, AUDIO_SERVICE_NONE when it
     * cannot be opened. */
    ULONG (*open)(APTR context, ULONG device, UWORD psm, UBYTE security);
    /* Close a channel, open or opening (HaraldCloseChannel()). */
    void (*close)(APTR context, ULONG channel);
    /* Send one message on a channel (HaraldSend()). Returns an enum
     * AudioSourceSend. */
    UBYTE (*send)(APTR context, ULONG channel, const UBYTE *data, ULONG length);
};

ULONG audio_service_size(void);
void audio_service_init(struct AudioService *service, const struct AudioServiceOps *ops, APTR context, ULONG now);
void audio_service_chosen(struct AudioService *service, const UBYTE *address);
void audio_service_stop(struct AudioService *service);

void audio_service_adapter_running(struct AudioService *service);
void audio_service_adapter_removed(struct AudioService *service);
void audio_service_connected(struct AudioService *service, ULONG device);
void audio_service_device_changed(struct AudioService *service, ULONG device);
void audio_service_answer(struct AudioService *service, ULONG device, const UBYTE *answer, ULONG length);

void audio_service_channel_opened(struct AudioService *service, ULONG channel, ULONG mtu);
void audio_service_channel_incoming(struct AudioService *service, ULONG device, UWORD psm, ULONG channel, ULONG mtu);
void audio_service_channel_closed(struct AudioService *service, ULONG channel);
void audio_service_channel_data(struct AudioService *service, ULONG channel, const UBYTE *data, ULONG length);
void audio_service_channel_writable(struct AudioService *service, ULONG channel);

void audio_service_play(struct AudioService *service, ULONG rate);
void audio_service_samples(struct AudioService *service, ULONG rate, const WORD *samples, ULONG frames);
void audio_service_pause(struct AudioService *service);

void audio_service_set_volume(struct AudioService *service, UBYTE volume);
void audio_service_set_sink(struct AudioService *service, const UBYTE *address);
void audio_service_state(const struct AudioService *service, struct AudioServiceState *state);

void audio_service_time(struct AudioService *service, ULONG now);
ULONG audio_service_wait(const struct AudioService *service);

#endif /* HARALD_AUDIO_SERVICE_H */
