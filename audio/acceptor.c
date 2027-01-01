/* SPDX-License-Identifier: MPL-2.0 */
/*
 * acceptor.c - the sink's commands and the source's answers: the
 * acceptor role of AVDTP 1.3 (sections 6 and 8), which A2DP 5.1.1.1
 * makes mandatory for a source.
 *
 * Every command is checked in the order its reject reports: its length
 * (BAD_LENGTH), the endpoint it names (BAD_ACP_SEID), the state
 * (BAD_STATE, SEP_IN_USE, SEP_NOT_IN_USE), then its parameters. A reject
 * has the shape its command's reject has: Set Configuration's and
 * Reconfigure's name the first service category that failed (0 when none
 * applies), Start's and Suspend's the first endpoint, the others carry
 * the error code alone. An Abort that names no endpoint of the source's
 * gets no answer (8.16.2); a command with an identifier AVDTP does not
 * define gets a General Reject (8.18), one with the reserved identifier 0
 * nothing (8.4.6).
 *
 * What the sink does to the stream against the platform's wish (it
 * starts a stream the platform paused, suspends one it plays, closes or
 * aborts one it wants) is done, and the wish forgotten: the platform
 * hears of it and asks again if it still wants to.
 */

#include "audio/source_private.h"

#define ENDPOINT_LENGTH 1u      /* the parameters of a command that names one endpoint */
#define CONFIGURATION_HEAD 2u   /* Set Configuration's before its capabilities: the endpoint and the sink's */
#define DELAY_REPORT_LENGTH 3u  /* Delay Report's: the endpoint and the delay */

/**
 * refuse() - Reject a command with its error code alone.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: its signal identifier
 * @error: an enum AvdtpError
 */
static void refuse(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal, UBYTE error)
{
    signal_send(source, device, label, AVDTP_REJECT, signal, &error, sizeof(error));
}

/**
 * refuse_naming() - Reject a command, naming what failed first.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: its signal identifier
 * @what: the service category, or the endpoint's SEID as an octet holds it
 * @error: an enum AvdtpError
 */
static void refuse_naming(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                          UBYTE what, UBYTE error)
{
    struct AvdtpRejectNaming reject = {what, error};

    signal_send(source, device, label, AVDTP_REJECT, signal, (const UBYTE *)&reject, sizeof(reject));
}

/**
 * agree() - Accept a command.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: its signal identifier
 * @parameters: the answer's parameters, NULL for none
 * @length: their length
 */
static void agree(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                  const UBYTE *parameters, ULONG length)
{
    signal_send(source, device, label, AVDTP_ACCEPT, signal, parameters, length);
}

/**
 * target() - Check a command that names one endpoint and has a fixed length.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: its signal identifier
 * @parameters: its parameters: the endpoint first
 * @length: their length
 * @expected: the length the command has
 *
 * A command of another length is rejected with BAD_LENGTH, one for
 * another endpoint with BAD_ACP_SEID.
 *
 * Return: TRUE when the command may be carried out.
 */
static BOOL target(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                   const UBYTE *parameters, ULONG length, ULONG expected)
{
    if (length != expected)
    {
        refuse(source, device, label, signal, AVDTP_BAD_LENGTH);
        return FALSE;
    }
    if (AVDTP_SEID_OF(parameters[0]) != AUDIO_SOURCE_SEID)
    {
        refuse(source, device, label, signal, AVDTP_BAD_ACP_SEID);
        return FALSE;
    }

    return TRUE;
}

/**
 * accept_discover() - Discover: the source's one endpoint.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_DISCOVER
 * @parameters: none
 * @length: 0
 */
static void accept_discover(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                            const UBYTE *parameters, ULONG length)
{
    struct AvdtpEndpoint endpoint;

    (void)parameters;
    if (length != 0)
    {
        refuse(source, device, label, signal, AVDTP_BAD_LENGTH);
        return;
    }
    endpoint.seid = AVDTP_SEID_OCTET(AUDIO_SOURCE_SEID);
    if (audio_endpoint_holder(source) != NULL)
    {
        endpoint.seid |= AVDTP_IN_USE;
    }
    endpoint.type = (UBYTE)(AVDTP_MEDIA_AUDIO << AVDTP_MEDIA_SHIFT);
    agree(source, device, label, signal, (const UBYTE *)&endpoint, sizeof(endpoint));
}

/**
 * accept_capabilities() - Get Capabilities and Get All Capabilities: the endpoint's, the same for both.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_GET_CAPABILITIES or AVDTP_GET_ALL_CAPABILITIES
 * @parameters: the endpoint
 * @length: 1
 */
static void accept_capabilities(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                                const UBYTE *parameters, ULONG length)
{
    UBYTE answer[AUDIO_ANSWER_MAX];

    if (target(source, device, label, signal, parameters, length, ENDPOINT_LENGTH))
    {
        agree(source, device, label, signal, answer, codec_capabilities(answer));
    }
}

/**
 * configuration_refusal() - Why a Set Configuration cannot be carried out.
 * @source: the source
 * @device: the device
 * @parameters: the command's parameters
 * @length: their length
 * @sbc: where the SBC configuration goes
 * @category: where the service category that failed goes
 *
 * The source's own Set Configuration to the device waiting for its answer
 * makes this one a collision (AVDTP 9.11): BAD_STATE.
 *
 * Return: AVDTP_OK, or an enum AvdtpError.
 */
static UBYTE configuration_refusal(struct AudioSource *source, const struct AudioDevice *device,
                                   const UBYTE *parameters, ULONG length, struct A2dpSbc *sbc, UBYTE *category)
{
    *category = AVDTP_CATEGORY_NONE;
    if (length < CONFIGURATION_HEAD)
    {
        return AVDTP_BAD_LENGTH;
    }
    if (AVDTP_SEID_OF(parameters[0]) != AUDIO_SOURCE_SEID)
    {
        return AVDTP_BAD_ACP_SEID;
    }
    if (device->pending == AVDTP_SET_CONFIGURATION)
    {
        return AVDTP_BAD_STATE;
    }
    if (audio_endpoint_holder(source) != NULL)
    {
        return AVDTP_SEP_IN_USE;
    }

    UBYTE initiator = AVDTP_SEID_OF(parameters[1]);

    if (initiator == AVDTP_SEID_FORBIDDEN || initiator == AVDTP_SEID_RESERVED)
    {
        return AVDTP_BAD_PAYLOAD_FORMAT;
    }

    return codec_check(parameters + CONFIGURATION_HEAD, length - CONFIGURATION_HEAD, FALSE, sbc, category);
}

/**
 * accept_set_configuration() - Set Configuration: the sink configures the source's endpoint.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_SET_CONFIGURATION
 * @parameters: the endpoint, the sink's endpoint, the service capabilities
 * @length: their length
 */
static void accept_set_configuration(struct AudioSource *source, struct AudioDevice *device, UBYTE label,
                                     UBYTE signal, const UBYTE *parameters, ULONG length)
{
    struct A2dpSbc sbc;
    UBYTE category;
    UBYTE error = configuration_refusal(source, device, parameters, length, &sbc, &category);

    if (error != AVDTP_OK)
    {
        refuse_naming(source, device, label, signal, category, error);
        return;
    }
    agree(source, device, label, signal, NULL, 0);
    device->configuration = sbc;
    device->remote = AVDTP_SEID_OF(parameters[1]);
    device->initiator = FALSE;
    stream_state(source, device, AUDIO_SOURCE_STATE_CONFIGURED);
    stream_advance(source, device);
}

/**
 * accept_get_configuration() - Get Configuration: the stream's configuration.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_GET_CONFIGURATION
 * @parameters: the endpoint
 * @length: 1
 *
 * It fails while the endpoint is not configured for this device (8.10).
 */
static void accept_get_configuration(struct AudioSource *source, struct AudioDevice *device, UBYTE label,
                                     UBYTE signal, const UBYTE *parameters, ULONG length)
{
    UBYTE answer[AUDIO_ANSWER_MAX];

    if (!target(source, device, label, signal, parameters, length, ENDPOINT_LENGTH))
    {
        return;
    }
    if (!stream_live(device->state))
    {
        refuse(source, device, label, signal, AVDTP_BAD_STATE);
        return;
    }
    agree(source, device, label, signal, answer, codec_configuration(&device->configuration, answer));
}

/**
 * reconfigure_refusal() - Why a Reconfigure cannot be carried out.
 * @device: the device
 * @parameters: the command's parameters
 * @length: their length
 * @sbc: where the SBC configuration goes
 * @category: where the service category that failed goes
 *
 * Return: AVDTP_OK, or an enum AvdtpError.
 */
static UBYTE reconfigure_refusal(const struct AudioDevice *device, const UBYTE *parameters, ULONG length,
                                 struct A2dpSbc *sbc, UBYTE *category)
{
    *category = AVDTP_CATEGORY_NONE;
    if (length < ENDPOINT_LENGTH)
    {
        return AVDTP_BAD_LENGTH;
    }
    if (AVDTP_SEID_OF(parameters[0]) != AUDIO_SOURCE_SEID)
    {
        return AVDTP_BAD_ACP_SEID;
    }
    if (device->state == AUDIO_SOURCE_STATE_IDLE)
    {
        return AVDTP_SEP_NOT_IN_USE;
    }
    if (device->state != AUDIO_SOURCE_STATE_OPEN)
    {
        return AVDTP_BAD_STATE;
    }

    return codec_check(parameters + ENDPOINT_LENGTH, length - ENDPOINT_LENGTH, TRUE, sbc, category);
}

/**
 * accept_reconfigure() - Reconfigure: the sink changes an open stream's codec parameters.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_RECONFIGURE
 * @parameters: the endpoint, the service capabilities
 * @length: their length
 *
 * The new configuration is the one the stream streams with next.
 */
static void accept_reconfigure(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                               const UBYTE *parameters, ULONG length)
{
    struct A2dpSbc sbc;
    UBYTE category;
    UBYTE error = reconfigure_refusal(device, parameters, length, &sbc, &category);

    if (error != AVDTP_OK)
    {
        refuse_naming(source, device, label, signal, category, error);
        return;
    }
    device->configuration = sbc;
    agree(source, device, label, signal, NULL, 0);
}

/**
 * accept_open() - Open: the sink opens the stream; its media channel is waited for.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_OPEN
 * @parameters: the endpoint
 * @length: 1
 *
 * An Open that crosses the source's own is a collision (9.11): BAD_STATE.
 */
static void accept_open(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                        const UBYTE *parameters, ULONG length)
{
    if (!target(source, device, label, signal, parameters, length, ENDPOINT_LENGTH))
    {
        return;
    }
    if (device->state != AUDIO_SOURCE_STATE_CONFIGURED || device->pending == AVDTP_OPEN)
    {
        refuse(source, device, label, signal, AVDTP_BAD_STATE);
        return;
    }
    agree(source, device, label, signal, NULL, 0);
    stream_state(source, device, AUDIO_SOURCE_STATE_OPEN);
    audio_wait_start(source, device, AUDIO_WAIT_SINK, AUDIO_SINK_MS);
}

/**
 * endpoints() - Check the endpoints a Start or a Suspend names.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_START or AVDTP_SUSPEND
 * @parameters: the endpoints
 * @length: how many
 *
 * The first that is not the source's is rejected with BAD_ACP_SEID;
 * none at all with BAD_LENGTH.
 *
 * Return: TRUE when every endpoint is the source's.
 */
static BOOL endpoints(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                      const UBYTE *parameters, ULONG length)
{
    if (length == 0)
    {
        refuse_naming(source, device, label, signal, AVDTP_CATEGORY_NONE, AVDTP_BAD_LENGTH);
        return FALSE;
    }
    for (ULONG index = 0; index < length; index++)
    {
        UBYTE seid = AVDTP_SEID_OF(parameters[index]);

        if (seid != AUDIO_SOURCE_SEID)
        {
            refuse_naming(source, device, label, signal, AVDTP_SEID_OCTET(seid), AVDTP_BAD_ACP_SEID);
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * accept_start() - Start: the sink starts the stream.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_START
 * @parameters: the endpoints
 * @length: how many
 *
 * The stream must be open with its media channel open.
 */
static void accept_start(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                         const UBYTE *parameters, ULONG length)
{
    if (!endpoints(source, device, label, signal, parameters, length))
    {
        return;
    }
    if (device->state != AUDIO_SOURCE_STATE_OPEN || device->media.state != AUDIO_CHANNEL_OPEN)
    {
        refuse_naming(source, device, label, signal, AVDTP_SEID_OCTET(AUDIO_SOURCE_SEID), AVDTP_BAD_STATE);
        return;
    }
    agree(source, device, label, signal, NULL, 0);
    if (device->wanted == AUDIO_WANT_PAUSE)
    {
        device->wanted = AUDIO_WANT_NONE;
    }
    stream_state(source, device, AUDIO_SOURCE_STATE_STREAMING);
    stream_advance(source, device);
}

/**
 * accept_suspend() - Suspend: the sink stops the stream streaming.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_SUSPEND
 * @parameters: the endpoints
 * @length: how many
 */
static void accept_suspend(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                           const UBYTE *parameters, ULONG length)
{
    if (!endpoints(source, device, label, signal, parameters, length))
    {
        return;
    }
    if (device->state != AUDIO_SOURCE_STATE_STREAMING)
    {
        refuse_naming(source, device, label, signal, AVDTP_SEID_OCTET(AUDIO_SOURCE_SEID), AVDTP_BAD_STATE);
        return;
    }
    agree(source, device, label, signal, NULL, 0);
    if (device->wanted == AUDIO_WANT_PLAY)
    {
        device->wanted = AUDIO_WANT_NONE;
    }
    stream_state(source, device, AUDIO_SOURCE_STATE_OPEN);
}

/**
 * accept_close() - Close: the sink releases the stream and closes its media channel.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_CLOSE
 * @parameters: the endpoint
 * @length: 1
 *
 * A media channel the source is still opening is closed at once; an
 * open one is the sink's to close (6.13), and is waited for.
 */
static void accept_close(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                         const UBYTE *parameters, ULONG length)
{
    if (!target(source, device, label, signal, parameters, length, ENDPOINT_LENGTH))
    {
        return;
    }
    if (device->state != AUDIO_SOURCE_STATE_OPEN && device->state != AUDIO_SOURCE_STATE_STREAMING)
    {
        refuse(source, device, label, signal, AVDTP_BAD_STATE);
        return;
    }
    agree(source, device, label, signal, NULL, 0);
    audio_wish_end(device);
    stream_state(source, device, AUDIO_SOURCE_STATE_CLOSING);
    if (device->media.state == AUDIO_CHANNEL_OPEN)
    {
        audio_wait_start(source, device, AUDIO_WAIT_SINK, AUDIO_SINK_MS);
        return;
    }
    channel_close_media(source, device);
    stream_state(source, device, AUDIO_SOURCE_STATE_IDLE);
    stream_advance(source, device);
}

/**
 * accept_abort() - Abort: the sink returns the stream to idle from any state.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_ABORT
 * @parameters: the endpoint
 * @length: 1
 *
 * The media channel is closed by the source; a command of the source's
 * for the stream is forgotten, and its answer dropped.
 */
static void accept_abort(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                         const UBYTE *parameters, ULONG length)
{
    if (length != ENDPOINT_LENGTH || AVDTP_SEID_OF(parameters[0]) != AUDIO_SOURCE_SEID)
    {
        return;
    }
    agree(source, device, label, signal, NULL, 0);
    if (device->state == AUDIO_SOURCE_STATE_IDLE)
    {
        return;
    }
    audio_wish_end(device);
    device->pending = 0;
    stream_state(source, device, AUDIO_SOURCE_STATE_ABORTING);
    channel_close_media(source, device);
    stream_state(source, device, AUDIO_SOURCE_STATE_IDLE);
    stream_advance(source, device);
}

/**
 * accept_security_control() - Security Control: refused, content protection is not offered.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_SECURITY_CONTROL
 * @parameters: the endpoint and the scheme's data
 * @length: their length, at least 1
 */
static void accept_security_control(struct AudioSource *source, struct AudioDevice *device, UBYTE label,
                                    UBYTE signal, const UBYTE *parameters, ULONG length)
{
    if (target(source, device, label, signal, parameters, length, length > 0 ? length : ENDPOINT_LENGTH))
    {
        refuse(source, device, label, signal, AVDTP_NOT_SUPPORTED_COMMAND);
    }
}

/**
 * accept_delay_report() - Delay Report: refused, delay reporting is not offered.
 * @source: the source
 * @device: the device
 * @label: the command's transaction label
 * @signal: AVDTP_DELAY_REPORT
 * @parameters: the endpoint and the delay
 * @length: 3
 */
static void accept_delay_report(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                                const UBYTE *parameters, ULONG length)
{
    if (target(source, device, label, signal, parameters, length, DELAY_REPORT_LENGTH))
    {
        refuse(source, device, label, signal, AVDTP_NOT_SUPPORTED_COMMAND);
    }
}

/* What answers each command, by its signal identifier. */
static void (*const acceptors[AVDTP_SIGNAL_LAST + 1])(struct AudioSource *source, struct AudioDevice *device,
                                                      UBYTE label, UBYTE signal, const UBYTE *parameters,
                                                      ULONG length) = {
    [AVDTP_DISCOVER] = accept_discover,
    [AVDTP_GET_CAPABILITIES] = accept_capabilities,
    [AVDTP_SET_CONFIGURATION] = accept_set_configuration,
    [AVDTP_GET_CONFIGURATION] = accept_get_configuration,
    [AVDTP_RECONFIGURE] = accept_reconfigure,
    [AVDTP_OPEN] = accept_open,
    [AVDTP_START] = accept_start,
    [AVDTP_CLOSE] = accept_close,
    [AVDTP_SUSPEND] = accept_suspend,
    [AVDTP_ABORT] = accept_abort,
    [AVDTP_SECURITY_CONTROL] = accept_security_control,
    [AVDTP_GET_ALL_CAPABILITIES] = accept_capabilities,
    [AVDTP_DELAY_REPORT] = accept_delay_report,
};

/**
 * acceptor_command() - A command came from the sink: answer it.
 * @source: the source
 * @device: the device
 * @label: its transaction label
 * @signal: its signal identifier
 * @parameters: its parameters
 * @length: their length
 *
 * While the source leaves the set-up to the sink, a command that did not
 * configure the stream yet gives the sink AUDIO_SETUP_MS for the next.
 */
void acceptor_command(struct AudioSource *source, struct AudioDevice *device, UBYTE label, UBYTE signal,
                      const UBYTE *parameters, ULONG length)
{
    if (signal == AVDTP_RESERVED)
    {
        return;
    }
    if (signal > AVDTP_SIGNAL_LAST)
    {
        signal_send(source, device, label, AVDTP_GENERAL_REJECT, signal, NULL, 0);
        return;
    }
    acceptors[signal](source, device, label, signal, parameters, length);
    if (device->wait == AUDIO_WAIT_SETUP)
    {
        audio_wait_start(source, device, AUDIO_WAIT_SETUP, AUDIO_SETUP_MS);
    }
}
