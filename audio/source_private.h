/* SPDX-License-Identifier: MPL-2.0 */
/*
 * source_private.h - the map of the audio source.
 *
 *     source.c      the device table, what the platform tells and asks of a device, the time
 *     channel.c     the channels: signalling and media, opened, taken, lost
 *     stream.c      a stream's state and what the platform is told of it; what is next for a device
 *     signal.c      AVDTP's framing: transaction labels, fragmentation, reassembly, the queue to send
 *     acceptor.c    the sink's commands and the source's answers (the acceptor role)
 *     initiator.c   the source's own commands, their answers and their timers (the initiator role)
 *     codec.c       SBC: the source's capabilities, reading a sink's, choosing and checking a configuration
 *     media.c       the media packet's headers, frames per packet
 *     record.c      the source's service record, the sink's AVDTP version from its record, the bond block
 *
 * signal.c knows nothing of what a signal means: it hands a whole
 * command to acceptor.c and a whole answer to initiator.c.
 */

#ifndef HARALD_AUDIO_SOURCE_PRIVATE_H
#define HARALD_AUDIO_SOURCE_PRIVATE_H

#include "audio/avdtp_wire.h"
#include "audio/source.h"

#define AUDIO_OUTBOX 4u        /* messages queued for a signalling channel */
#define AUDIO_MESSAGE_MAX 16u  /* the longest message the source sends: Set Configuration's 14 octets */
#define AUDIO_ENDPOINTS 8u     /* a sink's endpoints that are tried */
#define AUDIO_LABELS 16u       /* transaction labels there are */
#define AUDIO_ANSWER_MAX 12u   /* the longest parameters of an answer the source sends: a configuration */
#define AUDIO_SINK_MS 3000u    /* how long the sink's next step is waited for: AVDTP 6.13's figure */
#define AUDIO_SETUP_MS 2000u   /* how long a sink is given for each step of a set-up of its own; a working value */

/* A channel's state. */
enum AudioChannelState : UBYTE
{
    AUDIO_CHANNEL_ABSENT,  /* none */
    AUDIO_CHANNEL_OPENING, /* the source asked for it */
    AUDIO_CHANNEL_OPEN,    /* it carries messages */
};

/* What the platform wants of a device. */
enum AudioWant : UBYTE
{
    AUDIO_WANT_NONE,    /* nothing: the sink does what it likes */
    AUDIO_WANT_PLAY,    /* a streaming stream */
    AUDIO_WANT_PAUSE,   /* an open stream that does not stream */
    AUDIO_WANT_RELEASE, /* no stream and no signalling channel */
};

/* What a device's second timer waits for (the first is the answer to a command). */
enum AudioWait : UBYTE
{
    AUDIO_WAIT_NONE,  /* nothing */
    AUDIO_WAIT_SINK,  /* the sink's next step: its Open, its media channel, closing the media channel */
    AUDIO_WAIT_GRACE, /* the sink's own Start of a stream it configured */
    AUDIO_WAIT_RETRY, /* the time to try Set Configuration again after a collision */
    AUDIO_WAIT_SETUP, /* the next step of a set-up the sink may make itself: its signalling channel, a command */
};

/* One channel of a device. */
struct AudioChannel
{
    ULONG id;    /* the platform's name for it */
    ULONG mtu;   /* the largest message to send on it */
    UBYTE state; /* enum AudioChannelState */
};

/* Whole messages waiting to go out on a signalling channel, oldest first. */
struct AudioOutbox
{
    UBYTE messages[AUDIO_OUTBOX][AUDIO_MESSAGE_MAX]; /* each in a single packet's form: header, signal, parameters */
    UBYTE lengths[AUDIO_OUTBOX];                     /* their lengths */
    UBYTE head;                                      /* the oldest */
    UBYTE count;                                     /* how many */
    UBYTE sent;                                      /* packets of the oldest that went out */
};

/* A fragmented message being put together. */
struct AudioAssembly
{
    UBYTE data[AUDIO_SOURCE_SIGNAL_MAX]; /* the message in a single packet's form */
    ULONG length;                        /* its length so far */
    UBYTE expected;                      /* its packets: NOSP */
    UBYTE received;                      /* the packets taken */
    UBYTE label;                         /* its transaction label */
    BOOL  active;                        /* a start packet came and the end has not */
};

/* One device: its channels, its stream and the source's procedure. */
struct AudioDevice
{
    ULONG id;               /* the platform's name for it */
    ULONG rate;             /* the rate audio_source_play() asked for */
    ULONG renewedFor;       /* the rate the stream was last set up anew for, 0 for none: no second time for the same */
    ULONG answerDeadline;   /* when the answer to the command under way is given up */
    ULONG waitDeadline;     /* when the second timer expires */
    UWORD version;          /* the sink's AVDTP version, 0 while it is not known */
    BOOL  used;             /* the slot holds a device */
    BOOL  querying;         /* its record is asked for */
    BOOL  initiator;        /* the source configured the stream */
    BOOL  mayStart;         /* the source may start the stream: it configured it, or it started once, or the grace is over */
    BOOL  fallback;         /* Get All Capabilities was refused: Get Capabilities is used */
    BOOL  reopened;         /* the sink refused the signalling channel once: it is asked for a second time, and no third */
    BOOL  renew;            /* the stream has another rate than the platform's sound: it is closed and set up anew */
    UBYTE wanted;           /* enum AudioWant */
    UBYTE ceiling;          /* the bitpool ceiling audio_source_play() gave, 0 for the default */
    UBYTE state;            /* enum AudioSourceState of the stream */
    UBYTE remote;           /* the sink's SEID: of the stream, or of the configuration under way */
    UBYTE pending;          /* the signal identifier of the source's command under way, 0 for none */
    UBYTE label;            /* its transaction label */
    UBYTE nextLabel;        /* the label of the source's next command */
    UBYTE wait;             /* enum AudioWait of the second timer */
    UBYTE retries;          /* Set Configurations tried again after a collision */
    UBYTE candidateCount;   /* the sink's endpoints worth trying */
    UBYTE candidate;        /* the one tried now */
    UBYTE candidates[AUDIO_ENDPOINTS]; /* their SEIDs, in the order Discover gave them */
    struct A2dpSbc configuration;      /* the stream's SBC configuration; the source's choice while it is sent */
    struct AudioChannel signaling;     /* the signalling channel */
    struct AudioChannel media;         /* the media channel */
    struct AudioOutbox outbox;         /* signals waiting to go out */
    struct AudioAssembly assembly;     /* a fragmented signal coming in */
};

/* The source. */
struct AudioSource
{
    const struct AudioSourceOps *ops;                /* what it calls */
    APTR               context;                      /* the argument of those calls */
    ULONG              now;                          /* the time last told */
    struct AudioDevice devices[AUDIO_SOURCE_DEVICES]; /* the devices */
};

/* source.c */
void audio_copy(UBYTE *to, const UBYTE *from, ULONG length);
void audio_clear(APTR memory, ULONG length);
struct AudioDevice *audio_device_find(struct AudioSource *source, ULONG id);
struct AudioDevice *audio_endpoint_holder(struct AudioSource *source);
void audio_wait_start(struct AudioSource *source, struct AudioDevice *device, UBYTE wait, ULONG delay);
void audio_notify(const struct AudioSource *source, const struct AudioDevice *device, UBYTE notice);
void audio_give_up(struct AudioSource *source, struct AudioDevice *device, UBYTE notice);
void audio_wish_end(struct AudioDevice *device);

/* channel.c */
void channel_open_media(struct AudioSource *source, struct AudioDevice *device);
void channel_open_signaling(struct AudioSource *source, struct AudioDevice *device);
void channel_close_media(struct AudioSource *source, struct AudioDevice *device);
void channel_end(struct AudioSource *source, struct AudioDevice *device, BOOL close);

/* stream.c */
void stream_state(struct AudioSource *source, struct AudioDevice *device, UBYTE state);
void stream_advance(struct AudioSource *source, struct AudioDevice *device);
ULONG stream_rate(const struct AudioDevice *device);
void stream_match_rate(struct AudioDevice *device);
void stream_wait_over(struct AudioSource *source, struct AudioDevice *device);
BOOL stream_live(UBYTE state);

/* signal.c */
void signal_receive(struct AudioSource *source, struct AudioDevice *device, const UBYTE *data, ULONG length);
void signal_flush(struct AudioSource *source, struct AudioDevice *device);
void signal_reset(struct AudioDevice *device);
void signal_send(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE message, UBYTE signal,
                 const UBYTE *parameters, ULONG length);

/* acceptor.c */
void acceptor_command(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                      const UBYTE *parameters, ULONG length);

/* initiator.c */
void initiator_answer(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE message,
                      UBYTE signal, const UBYTE *parameters, ULONG length);
void initiator_command(struct AudioSource *source, struct AudioDevice *device, UBYTE signal, const UBYTE *parameters,
                       ULONG length);
void initiator_discover(struct AudioSource *source, struct AudioDevice *device);
void initiator_configure(struct AudioSource *source, struct AudioDevice *device);
void initiator_abort(struct AudioSource *source, struct AudioDevice *device);
void initiator_simple(struct AudioSource *source, struct AudioDevice *device, UBYTE signal);
void initiator_timeout(struct AudioSource *source, struct AudioDevice *device);

/* codec.c */
ULONG codec_capabilities(UBYTE *buffer);
ULONG codec_configuration(const struct A2dpSbc *sbc, UBYTE *buffer);
BOOL codec_choose(const UBYTE *capabilities, ULONG length, ULONG rate, UBYTE ceiling, struct A2dpSbc *chosen);
UBYTE codec_check(const UBYTE *capabilities, ULONG length, BOOL reconfigure, struct A2dpSbc *sbc, UBYTE *category);
void codec_stream(const struct A2dpSbc *sbc, UBYTE ceiling, struct AudioSourceStream *stream);

/* record.c */
UWORD record_version(const UBYTE *answer, ULONG length);
BOOL record_block_read(const UBYTE *block, ULONG length, UWORD *version);
void record_block_write(UBYTE *block, UWORD version);

#endif /* HARALD_AUDIO_SOURCE_PRIVATE_H */
