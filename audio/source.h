/* SPDX-License-Identifier: MPL-2.0 */
/*
 * source.h - the audio source (Advanced Audio Distribution Profile 1.4.1,
 * the source role, over AVDTP 1.3 as GAVDP 1.3 profiles it), as its
 * platform sees it.
 *
 * The source is the portable part of the audio service: the stream set-up
 * protocol (AVDTP signalling, as initiator and as acceptor) for up to
 * AUDIO_SOURCE_DEVICES paired sinks, the choice of an SBC configuration,
 * the media packets' headers and the source's service record. It encodes
 * nothing and sends no media: the platform's encoder takes the
 * configuration the source reports, and the platform sends the packets.
 * It makes no operating-system calls and allocates nothing: the platform
 * gives it its memory (audio_source_size(), audio_source_init()), tells
 * it what the stack reports and the time, and takes what it wants done
 * (struct AudioSourceOps). One context runs a source; nothing here locks.
 * The memory must not move once it is initialised.
 *
 * The platform with harald.library (libraries/harald.h):
 *
 *     at start       audio_source_record() into the stack's service
 *                    database; HaraldWatchService() of
 *                    AUDIO_SOURCE_SINK_SERVICE; HaraldListen() on
 *                    AUDIO_SOURCE_PSM with AUDIO_SOURCE_SECURITY
 *     SERVICE_PRESENT of AUDIO_SOURCE_SINK_SERVICE   HaraldGetDeviceData()
 *                                with that tag, then audio_source_present()
 *                                and audio_source_connected()
 *     DEVICE_CHANGED, the device no longer connected   audio_source_gone()
 *     REQUEST_COMPLETE of a query   HaraldGetServices(), then
 *                                   audio_source_services(); with no
 *                                   answer when the query failed
 *     CHANNEL_OPEN with a listener  audio_source_present() first when the
 *                                   device is new to the source (it is told
 *                                   twice without harm), then
 *                                   audio_source_channel_incoming()
 *     CHANNEL_OPEN without one      audio_source_channel_opened()
 *     CHANNEL_CLOSED                audio_source_channel_closed()
 *     CHANNEL_DATA                  audio_source_channel_data()
 *     CHANNEL_WRITABLE              audio_source_channel_writable(); for the
 *                                   media channel it is the platform's own
 *     a player starts on a sink     audio_source_present() when the sink is
 *                                   not connected (HaraldGetDeviceData()
 *                                   first: asking for its records or opening
 *                                   a channel connects it), then
 *                                   audio_source_play()
 *     the player stops for now      audio_source_pause()
 *     the player is done with it    audio_source_release()
 *     after every wait              audio_source_time(); wait at most
 *                                   audio_source_wait() milliseconds
 *     at the end                    audio_source_stop()
 *
 * Media: struct AudioSourceOps.started says that a stream streams and
 * how: the media channel, its MTU and the SBC configuration. From then
 * until AUDIO_SOURCE_NOTICE_SUSPENDED or AUDIO_SOURCE_NOTICE_ENDED the
 * platform sends media packets on that channel with HaraldSend(): each is
 * audio_source_media_header() and as many whole SBC frames as
 * audio_source_frames() says, every frame encoded with the stream's
 * parameters and bitpool. A frame that does not fit a packet is not
 * fragmented: the source offers no way to (A2DP 4.3.4 (b)); with the
 * default bitpools a frame fits every MTU A2DP allows (5.2.1).
 *
 * Decided here:
 *
 * - One stream endpoint (SEID AUDIO_SOURCE_SEID): an audio source of SBC,
 *   44.1 and 48 kHz, mono, stereo and joint stereo (no dual channel), every
 *   block length, 8 subbands (4 is optional for a source), both allocation
 *   methods, bitpools 2 to 250. Its capabilities are the media transport
 *   and the media codec, also to Get All Capabilities: delay reporting,
 *   content protection, reporting, recovery, header compression and
 *   multiplexing are not offered. A Set Configuration that asks for one is
 *   refused with UNSUPPORTED_CONFIGURATION naming it (content protection
 *   with INVALID_CP_TYPE, A2DP 5.1.3); a Reconfigure that names a transport
 *   service with INVALID_CAPABILITIES; Security Control and Delay Report
 *   with NOT_SUPPORTED_COMMAND.
 * - One stream at a time. The endpoint is held by the device whose stream
 *   is configured, or to which the source's own Set Configuration is under
 *   way. A second sink sees it In Use in Discover, and its Set
 *   Configuration is refused with SEP_IN_USE. audio_source_play() for a
 *   second sink while another holds the endpoint or is being set up for
 *   the platform sends nothing and tells AUDIO_SOURCE_NOTICE_BUSY: the
 *   platform releases the first sink and plays again.
 * - The sink's AVDTP version, which decides between Get All Capabilities
 *   and Get Capabilities (GAVDP 3.1.1), comes from its service record (an
 *   SDP query when it is not known, A2DP 3.1) and is kept with the bond:
 *   that is the whole block (AUDIO_SOURCE_BLOCK_SIZE). A sink whose record
 *   cannot be read is asked with Get Capabilities, which every version
 *   answers (AVDTP 6.7); the source needs no capability beyond the basic
 *   ones. A General Reject of Get All Capabilities is answered by asking
 *   again with Get Capabilities.
 * - The source's set-up: Discover; for each endpoint that is an audio
 *   sink and not in use, in the order listed, Get (All) Capabilities until
 *   one gives a usable SBC configuration; Set Configuration (media
 *   transport and media codec); Open; the media channel; Start when the
 *   platform plays. One command of the source is under way at a time.
 * - Who sets up: a sink that connects by itself, as a speaker does that is
 *   switched on, often sets the stream up too, and then waits for the
 *   Start. The source leaves it to the sink: after the connection, after
 *   the sink's signalling channel and after each of its commands it waits
 *   AUDIO_SETUP_MS for the next step, and begins its own set-up only when
 *   none comes. A stream the sink set up is started as said below.
 * - The configuration chosen: the platform's rate when the sink has it,
 *   else the other of 44.1 and 48 kHz; joint stereo, else stereo, else
 *   mono; 16 blocks, else 12, 8, 4; 8 subbands; loudness, else SNR; the
 *   bitpool range from the larger of 2 and the sink's minimum to the
 *   highest value both allow up to the platform's ceiling (its default the
 *   high-quality value of A2DP Table 4.7 for the rate and mode). The
 *   stream's bitpool is the top of its range, or of the platform's ceiling
 *   within a range the sink chose.
 * - Who starts: AVDTP 6.3 lets only the configuring side start first,
 *   A2DP 3.2 has a source in OPEN start when it has sound. A stream the
 *   source configured is started at once; one the sink configured is left
 *   START_GRACE_MS for the sink's own Start, then started by the source.
 *   A stream the sink starts without the platform's asking is started all
 *   the same (struct AudioSourceOps.started): the platform pauses it.
 * - Collisions (AVDTP 9.11): a Set Configuration of the sink that arrives
 *   while the source's own waits for its answer is refused with BAD_STATE;
 *   when the sink refuses the source's with BAD_STATE or SEP_IN_USE, the
 *   source tries again after a delay drawn from the clock, at most
 *   COLLISION_RETRIES times. A configuration the sink makes meanwhile is
 *   taken, and the source's set-up given up. Start, Suspend, Close and
 *   Abort are taken from either side; the reject of the source's own that
 *   comes after the sink's moved the stream where the source wanted it is
 *   ignored.
 * - The signalling channel: one per device. A device that opens one
 *   while the source's own is still opening wins: the source's is closed.
 *   A sink that refuses the source's channel and stays connected is asked
 *   once more after AUDIO_SETUP_MS, unless it has opened its own by then.
 *   A second channel the device opens is the media channel when a stream
 *   waits for the device to open it, and is closed otherwise.
 * - Timers: the answer to a command is waited for T_GAVDP100 (3 s, the top
 *   of GAVDP's proposed range), to Suspend 10 s (sinks drain their buffers
 *   first: docs/device-behaviour). When it does not come: after Discover or
 *   Get (All) Capabilities the device is taken as lost and its signalling
 *   channel closed; after Set Configuration, Open, Start, Suspend or Close
 *   the stream is aborted; after Abort the channels are closed. The sink's
 *   next step (its Open after its Set Configuration, when the platform
 *   wants to play; its media channel after its Open; closing the media
 *   channel after its Close) is waited for 3 s (AVDTP 6.13), then the
 *   stream is aborted.
 * - Signals the source sends are fragmented to the signalling channel's
 *   MTU (8.3, 8.4.5); fragmented signals are reassembled up to
 *   AUDIO_SOURCE_SIGNAL_MAX octets. What 8.4.6 calls corrupt is dropped
 *   without an answer: a response that matches no command of the source,
 *   packets out of sequence, a message with fewer or more packets than its
 *   start announced, and the signal identifier 0. A command with an
 *   identifier AVDTP does not define gets a General Reject; one that is
 *   too short or too long BAD_LENGTH; an Abort for another endpoint no
 *   answer (8.16.2).
 * - Media packets: payload type AUDIO_SOURCE_PAYLOAD_TYPE, SSRC
 *   AUDIO_SOURCE_SSRC, the marker and the fragmentation bits 0.
 * - Release: Close of an open or streaming stream, Abort of a configured
 *   one, then the signalling channel is closed, whoever opened it.
 */

#ifndef HARALD_AUDIO_SOURCE_H
#define HARALD_AUDIO_SOURCE_H

#include <exec/types.h>

struct AudioSource;

#define AUDIO_SOURCE_SINK_SERVICE 0x110Bu     /* Audio Sink: the service to watch and query, the bond block's tag */
#define AUDIO_SOURCE_SERVICE 0x110Au          /* Audio Source: the class of the source's own record */
#define AUDIO_SOURCE_DEVICES 4u               /* sinks served at once; one of them streams */
#define AUDIO_SOURCE_SEID 1u                  /* the source's one stream endpoint */
#define AUDIO_SOURCE_CHANNEL_NONE 0u          /* no channel: HARALD_HANDLE_NONE */
#define AUDIO_SOURCE_WAIT_FOREVER 0xFFFFFFFFu /* audio_source_wait(): nothing is timed */
#define AUDIO_SOURCE_BLOCK_SIZE 3u            /* the block kept with a bond: a format octet, the sink's AVDTP version */
#define AUDIO_SOURCE_RECORD_SIZE 58u          /* the attribute list audio_source_record() writes */
#define AUDIO_SOURCE_SIGNAL_MAX 512u          /* the longest fragmented signal taken, its headers included */
#define AUDIO_SOURCE_MEDIA_HEADER 13u         /* a media packet's headers: RTP's 12 octets, SBC's payload header */
#define AUDIO_SOURCE_FRAMES_MAX 15u           /* SBC frames in one media packet: the payload header counts 4 bits */
#define AUDIO_SOURCE_SSRC 1u                  /* the synchronisation source of every media packet */
#define AUDIO_SOURCE_PAYLOAD_TYPE 96u         /* the RTP payload type: the first of the dynamic range (A2DP 4.3.3.2) */
#define AUDIO_SOURCE_RATE_44100 44100u        /* a sampling frequency the source streams at */
#define AUDIO_SOURCE_RATE_48000 48000u        /* the other */

/* The channels of AVDTP: signalling and media both use one PSM. */
enum AudioSourcePsm : UWORD
{
    AUDIO_SOURCE_PSM = 0x0019, /* AVDTP */
};

/*
 * What a channel needs of its connection: the numbers of enum
 * HaraldSecurity. Sinks are paired: authentication and encryption, on the
 * channels the source opens and on the listener alike.
 */
enum AudioSourceSecurity : UBYTE
{
    AUDIO_SOURCE_SECURITY = 2, /* HARALD_SECURITY_MEDIUM */
};

/* What struct AudioSourceOps.send says. */
enum AudioSourceSend : UBYTE
{
    AUDIO_SOURCE_SEND_DONE,   /* handed on */
    AUDIO_SOURCE_SEND_FULL,   /* no room now (HARALD_ERROR_FULL): audio_source_channel_writable() follows */
    AUDIO_SOURCE_SEND_FAILED, /* refused for good */
};

/* What the source tells the platform of a device (struct AudioSourceOps.notify). */
enum AudioSourceNotice : UBYTE
{
    AUDIO_SOURCE_NOTICE_SUSPENDED, /* the stream stopped streaming, by either side: send no more; it stays open */
    AUDIO_SOURCE_NOTICE_ENDED,     /* the stream is closed, aborted or lost: send no more */
    AUDIO_SOURCE_NOTICE_FAILED,    /* what audio_source_play() or _pause() asked for did not come about; may be asked again */
    AUDIO_SOURCE_NOTICE_REFUSED,   /* the sink has no endpoint and configuration the source can stream to */
    AUDIO_SOURCE_NOTICE_BUSY,      /* audio_source_play() refused: another sink holds the stream endpoint */
};

/* Where a device's stream stands (AVDTP 9.1), audio_source_device(). */
enum AudioSourceState : UBYTE
{
    AUDIO_SOURCE_STATE_IDLE,       /* no stream */
    AUDIO_SOURCE_STATE_CONFIGURED, /* configured, not open */
    AUDIO_SOURCE_STATE_OPEN,       /* open: its media channel is open or opening */
    AUDIO_SOURCE_STATE_STREAMING,  /* streaming: media goes out */
    AUDIO_SOURCE_STATE_CLOSING,    /* being closed */
    AUDIO_SOURCE_STATE_ABORTING,   /* being aborted */
};

/* SBC channel modes: the values of the SBC frame header's channel_mode (A2DP B.5.1). */
enum AudioSourceMode : UBYTE
{
    AUDIO_SOURCE_MONO = 0,         /* one channel */
    AUDIO_SOURCE_DUAL_CHANNEL = 1, /* two channels coded apart; the source never chooses it */
    AUDIO_SOURCE_STEREO = 2,       /* two channels */
    AUDIO_SOURCE_JOINT_STEREO = 3, /* two channels, coded jointly where that pays */
};

/* SBC allocation methods: the values of the frame header's allocation_method. */
enum AudioSourceAllocation : UBYTE
{
    AUDIO_SOURCE_LOUDNESS = 0, /* loudness */
    AUDIO_SOURCE_SNR = 1,      /* signal to noise ratio */
};

/* A stream that streams, struct AudioSourceOps.started: what the encoder and the packets need. */
struct AudioSourceStream
{
    ULONG channel;    /* the media channel: the packets go there */
    ULONG mtu;        /* its largest payload: a packet is at most this long */
    ULONG rate;       /* the sampling frequency in Hz: AUDIO_SOURCE_RATE_44100 or _48000 */
    UBYTE blocks;     /* the block length: 4, 8, 12 or 16 */
    UBYTE subbands;   /* 4 or 8 */
    UBYTE mode;       /* enum AudioSourceMode */
    UBYTE allocation; /* enum AudioSourceAllocation */
    UBYTE bitpool;    /* the bitpool to encode with */
    UBYTE minimum;    /* the lowest bitpool the configuration allows */
    UBYTE maximum;    /* the highest */
    UBYTE reserved;   /* 0 */
};

/* One device, audio_source_device(). */
struct AudioSourceDeviceInfo
{
    ULONG device;    /* the platform's name for it */
    ULONG signaling; /* its signalling channel, AUDIO_SOURCE_CHANNEL_NONE for none */
    ULONG media;     /* its media channel */
    UWORD version;   /* its AVDTP version from its service record, 0 while it is not known */
    UBYTE state;     /* enum AudioSourceState of its stream */
    UBYTE remote;    /* the sink's SEID of the stream, 0 without one */
    UBYTE waiting;   /* the signal identifier of the source's command under way, 0 for none */
    BOOL  initiator; /* the source configured the stream */
};

/*
 * What the source calls. A device is named by the platform's number for
 * it (a HaraldHandle), a channel by the one open() or
 * audio_source_channel_incoming() gave. Every function is called from
 * inside one of the source's own functions, and must not call the source
 * back.
 */
struct AudioSourceOps
{
    /* Ask the device for its Audio Sink service records (HaraldQueryServices()
     * of AUDIO_SOURCE_SINK_SERVICE). audio_source_services() follows.
     * FALSE: not asked. */
    BOOL (*query)(APTR context, ULONG device);
    /* Open a channel to the device (HaraldOpenChannel()). Returns the
     * channel, AUDIO_SOURCE_CHANNEL_NONE when it cannot be opened;
     * audio_source_channel_opened() or audio_source_channel_closed() follows. */
    ULONG (*open)(APTR context, ULONG device, UWORD psm, UBYTE security);
    /* Close a channel, open or opening (HaraldCloseChannel()). The source
     * forgets it at once: no audio_source_channel_closed() is wanted for
     * it, and one that comes is ignored. */
    void (*close)(APTR context, ULONG channel);
    /* Send one message on a channel (HaraldSend()). Returns an enum AudioSourceSend. */
    UBYTE (*send)(APTR context, ULONG channel, const UBYTE *data, ULONG length);
    /* Keep a block with the device's bond (HaraldSetDeviceData() with the
     * tag AUDIO_SOURCE_SINK_SERVICE). The block is the source's only until
     * the call returns. */
    void (*store)(APTR context, ULONG device, const UBYTE *block, ULONG length);
    /* Something happened to a device: an enum AudioSourceNotice. */
    void (*notify)(APTR context, ULONG device, UBYTE notice);
    /* The device's stream streams: send media as the stream says until
     * it is suspended or ends. The stream is the source's only until the
     * call returns. */
    void (*started)(APTR context, ULONG device, const struct AudioSourceStream *stream);
};

ULONG audio_source_size(void);
void audio_source_init(struct AudioSource *source, const struct AudioSourceOps *ops, APTR context, ULONG now);
void audio_source_stop(struct AudioSource *source);

void audio_source_present(struct AudioSource *source, ULONG device, const UBYTE *block, ULONG length);
void audio_source_connected(struct AudioSource *source, ULONG device);
void audio_source_gone(struct AudioSource *source, ULONG device);
void audio_source_services(struct AudioSource *source, ULONG device, const UBYTE *answer, ULONG length);

void audio_source_channel_opened(struct AudioSource *source, ULONG channel, ULONG mtu);
void audio_source_channel_incoming(struct AudioSource *source, ULONG device, UWORD psm, ULONG channel, ULONG mtu);
void audio_source_channel_closed(struct AudioSource *source, ULONG channel);
void audio_source_channel_data(struct AudioSource *source, ULONG channel, const UBYTE *data, ULONG length);
void audio_source_channel_writable(struct AudioSource *source, ULONG channel);

void audio_source_play(struct AudioSource *source, ULONG device, ULONG rate, UBYTE bitpool);
void audio_source_pause(struct AudioSource *source, ULONG device);
void audio_source_release(struct AudioSource *source, ULONG device);

void audio_source_time(struct AudioSource *source, ULONG now);
ULONG audio_source_wait(const struct AudioSource *source);

BOOL audio_source_device(const struct AudioSource *source, ULONG index, struct AudioSourceDeviceInfo *info);

ULONG audio_source_media_header(UBYTE *buffer, ULONG capacity, UWORD sequence, ULONG timestamp, UBYTE frames);
ULONG audio_source_frames(ULONG mtu, ULONG frameLength);
ULONG audio_source_record(UBYTE *buffer, ULONG capacity);

#endif /* HARALD_AUDIO_SOURCE_H */
