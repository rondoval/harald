/* SPDX-License-Identifier: MPL-2.0 */
/*
 * HaraldAudio - the audio service: the sound of the AHI driver harald.audio
 * to a paired wireless speaker or headphones.
 *
 * A client of harald.library around the portable service (audio/service.h),
 * which decides which sink the sound goes to and drives the stream, the
 * volume and the encoder. The driver hands the program the sound through
 * the public port of audio/link.h. One loop takes the session's events,
 * the driver's messages and the timer; what the service wants of the
 * stack is done by the functions named op_.
 */

#include <devices/timer.h>
#include <dos/dos.h>
#include <exec/memory.h>
#include <libraries/harald.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/harald.h>
#include <proto/timer.h>

#include <string.h>

#include "audio/link.h"
#include "audio/remote.h"
#include "audio/service.h"
#include "audio/source.h"

#define SERVICE_PRIORITY 6     /* just above ordinary programs and the schedulers that demote them */
#define MILLISECONDS 1000u     /* in a second; microseconds in a millisecond */
#define ADAPTERS_MAX 8u        /* adapters looked at when the program starts */
#define RECORDS 3u             /* the service records published: the source, and the remote control's two */
#define RECORD_ROOM 128u       /* room for the longest of them */
#define QUERY_NONE 0           /* no query of a device's service records is under way */
#define CHOICE_FILE "Harald/audio-sink" /* where the chosen sink's address is kept, under ENVARC: and ENV: */

static const char version[] __attribute__((used)) = "$VER: HaraldAudio " TOOL_VERSION;

struct Library *HaraldBase;
struct Device *TimerBase;

/* What the program works with. */
struct Service
{
    struct MsgPort      *port;          /* the session's events */
    struct MsgPort      *link;          /* the driver's messages: the public port */
    struct MsgPort      *replies;       /* the timer request's replies */
    struct timerequest  *timer;         /* the timer request */
    struct AudioService *audio;         /* the portable service */
    HaraldHandle         session;       /* the session */
    HaraldHandle         listenAudio;   /* the listener on the stream set-up's PSM */
    HaraldHandle         listenControl; /* the listener on the remote control's PSM */
    HaraldHandle         queried;       /* the device whose service records are asked for */
    LONG                 query;         /* that query's request number, QUERY_NONE for none */
    BOOL                 timerArmed;    /* the timer request is under way */
    BOOL                 quit;          /* the program was told to end */
};

_Static_assert(AUDIO_SERVICE_NONE == HARALD_HANDLE_NONE, "no handle");
_Static_assert(AUDIO_SERVICE_ADDRESS_SIZE == AUDIO_LINK_ADDRESS_SIZE && AUDIO_SERVICE_ADDRESS_SIZE == HARALD_ADDRESS_SIZE,
               "a device address");
_Static_assert(AUDIO_SERVICE_VOLUME_MAX == AUDIO_LINK_VOLUME_MAX, "the loudest volume");

/**
 * service_now() - The time.
 *
 * Return: milliseconds; the number wraps.
 */
static ULONG service_now(void)
{
    struct timeval now;

    GetSysTime(&now);

    return now.tv_secs * MILLISECONDS + now.tv_micro / MILLISECONDS;
}

/**
 * op_devices() - struct AudioServiceOps.devices: the devices the stack knows.
 * @context: the program
 * @devices: where they go
 * @max: how many fit there
 *
 * Return: how many were written.
 */
static ULONG op_devices(APTR context, ULONG *devices, ULONG max)
{
    const struct Service *service = context;
    LONG count = HaraldGetDevices(service->session, devices, max);

    if (count <= 0)
    {
        return 0;
    }

    return (ULONG)count < max ? (ULONG)count : max;
}

/**
 * op_device() - struct AudioServiceOps.device: what the stack knows of a device.
 * @context: the program, unused
 * @device: the device
 * @found: where it goes
 *
 * Return: FALSE when the stack does not know the device any more.
 */
static BOOL op_device(APTR context, ULONG device, struct AudioServiceDevice *found)
{
    struct HaraldDeviceInfo info;

    (void)context;
    if (HaraldGetDeviceInfo(device, &info, sizeof(info)) != HARALD_OK)
    {
        return FALSE;
    }
    memcpy(found->address, info.address, sizeof(found->address));
    found->paired = (BOOL)((info.flags & HARALD_DEVICE_BONDED) != 0);
    found->connected = (BOOL)((info.flags & HARALD_DEVICE_CONNECTED) != 0);
    found->sink = FALSE;
    for (ULONG index = 0; index < info.serviceCount && index < HARALD_DEVICE_SERVICES; index++)
    {
        found->sink = (BOOL)(found->sink || info.services[index] == AUDIO_SOURCE_SINK_SERVICE);
    }

    return TRUE;
}

/**
 * op_load() - struct AudioServiceOps.load: the block kept with a device's bond.
 * @context: the program
 * @device: the device
 * @block: where it goes
 * @capacity: the room there
 *
 * Return: its length, 0 for none.
 */
static ULONG op_load(APTR context, ULONG device, UBYTE *block, ULONG capacity)
{
    const struct Service *service = context;
    LONG length = HaraldGetDeviceData(service->session, device, AUDIO_SOURCE_SINK_SERVICE, block, capacity);

    return length > 0 && (ULONG)length <= capacity ? (ULONG)length : 0;
}

/**
 * op_query() - struct AudioServiceOps.query: ask a device for its Audio Sink service records.
 * @context: the program
 * @device: the device
 *
 * Return: FALSE when it could not be asked, or another query is under way.
 */
static BOOL op_query(APTR context, ULONG device)
{
    struct Service *service = context;
    const struct HaraldUUID uuid = HARALD_UUID16(AUDIO_SOURCE_SINK_SERVICE);

    if (service->query != QUERY_NONE)
    {
        return FALSE;
    }

    LONG request = HaraldQueryServices(service->session, device, &uuid);

    if (request <= 0)
    {
        return FALSE;
    }
    service->query = request;
    service->queried = device;

    return TRUE;
}

/**
 * op_open() - struct AudioServiceOps.open: open a channel to a device.
 * @context: the program
 * @device: the device
 * @psm: the PSM
 * @security: an enum HaraldSecurity
 *
 * Return: the channel, 0 when it cannot be opened.
 */
static ULONG op_open(APTR context, ULONG device, UWORD psm, UBYTE security)
{
    struct Service *service = context;
    const struct HaraldChannelSpec spec = {psm, security, 0};
    LONG channel = HaraldOpenChannel(service->session, device, &spec);

    return channel > 0 ? (ULONG)channel : HARALD_HANDLE_NONE;
}

/**
 * op_close() - struct AudioServiceOps.close: close a channel.
 * @context: the program, unused
 * @channel: the channel
 */
static void op_close(APTR context, ULONG channel)
{
    (void)context;
    (void)HaraldCloseChannel(channel);
}

/**
 * op_send() - struct AudioServiceOps.send: send one message on a channel.
 * @context: the program, unused
 * @channel: the channel
 * @data: the message
 * @length: its length in octets
 *
 * Return: an enum AudioSourceSend.
 */
static UBYTE op_send(APTR context, ULONG channel, const UBYTE *data, ULONG length)
{
    LONG result = HaraldSend(channel, data, length);

    (void)context;
    if (result == HARALD_OK)
    {
        return AUDIO_SOURCE_SEND_DONE;
    }

    return result == HARALD_ERROR_FULL ? AUDIO_SOURCE_SEND_FULL : AUDIO_SOURCE_SEND_FAILED;
}

/**
 * op_store() - struct AudioServiceOps.store: keep a block with a device's bond.
 * @context: the program
 * @device: the device
 * @block: the block
 * @length: its length in octets
 */
static void op_store(APTR context, ULONG device, const UBYTE *block, ULONG length)
{
    struct Service *service = context;

    (void)HaraldSetDeviceData(service->session, device, AUDIO_SOURCE_SINK_SERVICE, block, length);
}

/**
 * op_choose() - struct AudioServiceOps.choose: keep the address of the sink the user chose, for the next start.
 * @context: the program, unused
 * @address: the address
 *
 * In ENVARC: for good and in ENV: for now, as settings are kept. Its
 * drawers are made when they are not there.
 */
static void op_choose(APTR context, const UBYTE *address)
{
    static const char *const drawers[] = {"ENVARC:Harald", "ENV:Harald"};
    static const char *const files[] = {"ENVARC:" CHOICE_FILE, "ENV:" CHOICE_FILE};

    (void)context;
    for (ULONG index = 0; index < sizeof(files) / sizeof(files[0]); index++)
    {
        BPTR lock = CreateDir((STRPTR)drawers[index]);
        BPTR file;

        if (lock != 0)
        {
            UnLock(lock);
        }
        file = Open((STRPTR)files[index], MODE_NEWFILE);
        if (file != 0)
        {
            (void)Write(file, (APTR)address, AUDIO_LINK_ADDRESS_SIZE);
            (void)Close(file);
        }
    }
}

static const struct AudioServiceOps serviceOps = {op_devices, op_device, op_load,  op_store, op_choose,
                                                  op_query,   op_open,   op_close, op_send};

/**
 * service_load() - Read the address of the sink the user chose, if one was chosen.
 * @audio: the portable service, which is told
 */
static void service_load(struct AudioService *audio)
{
    UBYTE address[AUDIO_LINK_ADDRESS_SIZE];
    BPTR file = Open((STRPTR)"ENV:" CHOICE_FILE, MODE_OLDFILE);

    if (file == 0)
    {
        return;
    }
    if (Read(file, address, sizeof(address)) == (LONG)sizeof(address))
    {
        audio_service_chosen(audio, address);
    }
    (void)Close(file);
}

/**
 * service_control() - A program asks about the sink or changes it: do it, and answer how things stand.
 * @service: the program
 * @control: the program's message; the answer is written into it
 */
static void service_control(struct Service *service, struct AudioLinkControl *control)
{
    struct AudioServiceState state;
    struct AudioServiceDevice sink;

    if (control->action == AUDIO_LINK_SET_VOLUME)
    {
        audio_service_set_volume(service->audio, control->volume);
    }
    else if (control->action == AUDIO_LINK_SET_SINK)
    {
        audio_service_set_sink(service->audio, control->sink);
    }
    audio_service_state(service->audio, &state);
    control->flags = 0;
    control->volume = state.volume;
    if (state.sink != AUDIO_SERVICE_NONE && op_device(service, state.sink, &sink))
    {
        memcpy(control->sink, sink.address, AUDIO_LINK_ADDRESS_SIZE);
        control->flags = (UBYTE)(AUDIO_LINK_HAS_SINK | (state.streaming ? AUDIO_LINK_STREAMING : 0) |
                                 (state.volumeKnown ? AUDIO_LINK_VOLUME_KNOWN : 0));
    }
}

/**
 * service_link() - Take one message of the driver's.
 * @service: the program
 * @message: the message
 */
static void service_link(struct Service *service, const struct AudioLinkMessage *message)
{
    switch (message->kind)
    {
    case AUDIO_LINK_START:
        audio_service_play(service->audio, message->rate);
        break;
    case AUDIO_LINK_SAMPLES:
        audio_service_samples(service->audio, message->rate, message->samples, message->frames);
        break;
    default:
        audio_service_pause(service->audio);
        break;
    }
}

/**
 * service_adapter() - An adapter changed: the service is told once it runs.
 * @service: the program
 * @adapter: the adapter
 */
static void service_adapter(struct Service *service, HaraldHandle adapter)
{
    struct HaraldAdapterInfo info;

    if (HaraldGetAdapterInfo(adapter, &info, sizeof(info)) == HARALD_OK && info.state == HARALD_ADAPTER_RUNNING)
    {
        audio_service_adapter_running(service->audio);
    }
}

/**
 * service_adapters() - Look at the adapters that are there when the program starts.
 * @service: the program, its session open
 *
 * One that runs already sends no event to say so.
 */
static void service_adapters(struct Service *service)
{
    HaraldHandle adapters[ADAPTERS_MAX];
    LONG count = HaraldGetAdapters(service->session, adapters, ADAPTERS_MAX);

    for (LONG index = 0; index < count && index < (LONG)ADAPTERS_MAX; index++)
    {
        service_adapter(service, adapters[index]);
    }
}

/**
 * service_answer() - A request ended: the query of a device's service records.
 * @service: the program
 * @event: the HARALD_EVENT_REQUEST_COMPLETE
 */
static void service_answer(struct Service *service, const struct HaraldEvent *event)
{
    if (service->query == QUERY_NONE || event->request != service->query)
    {
        return;
    }

    LONG length = event->error == HARALD_OK ? HaraldGetServices(service->session, event->request, NULL, 0) : 0;
    UBYTE *answer = length > 0 ? AllocVec((ULONG)length, MEMF_ANY) : NULL;

    service->query = QUERY_NONE;
    if (answer != NULL)
    {
        (void)HaraldGetServices(service->session, event->request, answer, (ULONG)length);
    }
    audio_service_answer(service->audio, service->queried, answer, answer != NULL ? (ULONG)length : 0);
    FreeVec(answer);
}

/**
 * service_channel_open() - A channel is open: one the service opened, or one a device opened on a listener.
 * @service: the program
 * @event: the HARALD_EVENT_CHANNEL_OPEN
 */
static void service_channel_open(struct Service *service, const struct HaraldEvent *event)
{
    if (event->listener == HARALD_HANDLE_NONE)
    {
        audio_service_channel_opened(service->audio, event->channel, event->value);
    }
    else
    {
        UWORD psm = event->listener == service->listenAudio ? AUDIO_SOURCE_PSM : REMOTE_PSM_CONTROL;

        audio_service_channel_incoming(service->audio, event->device, psm, event->channel, event->value);
    }
}

/**
 * service_channel() - Take an event of a channel; any other event is passed over.
 * @service: the program
 * @event: the event
 */
static void service_channel(struct Service *service, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_CHANNEL_OPEN:
        service_channel_open(service, event);
        break;
    case HARALD_EVENT_CHANNEL_CLOSED:
        audio_service_channel_closed(service->audio, event->channel);
        break;
    case HARALD_EVENT_CHANNEL_DATA:
        audio_service_channel_data(service->audio, event->channel, event->data, event->length);
        break;
    case HARALD_EVENT_CHANNEL_WRITABLE:
        audio_service_channel_writable(service->audio, event->channel);
        break;
    default:
        break;
    }
}

/**
 * service_take() - Take one event of the session's.
 * @service: the program
 * @event: the event
 */
static void service_take(struct Service *service, const struct HaraldEvent *event)
{
    switch (event->kind)
    {
    case HARALD_EVENT_SERVICE_PRESENT:
        audio_service_connected(service->audio, event->device);
        break;
    case HARALD_EVENT_DEVICE_CHANGED:
        audio_service_device_changed(service->audio, event->device);
        break;
    case HARALD_EVENT_ADAPTER_ADDED:
    case HARALD_EVENT_ADAPTER_CHANGED:
        service_adapter(service, event->adapter);
        break;
    case HARALD_EVENT_ADAPTER_REMOVED:
        audio_service_adapter_removed(service->audio);
        break;
    case HARALD_EVENT_REQUEST_COMPLETE:
        service_answer(service, event);
        break;
    case HARALD_EVENT_STACK_STOPPING:
        service->quit = TRUE;
        break;
    default:
        service_channel(service, event);
        break;
    }
}

/**
 * service_arm() - Ask the timer for the service's next timeout.
 * @service: the program
 */
static void service_arm(struct Service *service)
{
    ULONG wait = audio_service_wait(service->audio);

    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
        (void)SetSignal(0, 1UL << service->replies->mp_SigBit);
        service->timerArmed = FALSE;
    }
    if (wait != AUDIO_SERVICE_WAIT_FOREVER)
    {
        service->timer->tr_node.io_Command = TR_ADDREQUEST;
        service->timer->tr_time.tv_secs = wait / MILLISECONDS;
        service->timer->tr_time.tv_micro = (wait % MILLISECONDS) * MILLISECONDS;
        SendIO((struct IORequest *)service->timer);
        service->timerArmed = TRUE;
    }
}

/**
 * service_messages() - Take what waits on the two ports: the driver's messages first, they hold its sound.
 * @service: the program
 */
static void service_messages(struct Service *service)
{
    struct Message *message;

    while ((message = GetMsg(service->link)) != NULL)
    {
        if (((const struct AudioLinkMessage *)message)->kind == AUDIO_LINK_CONTROL)
        {
            service_control(service, (struct AudioLinkControl *)message);
        }
        else
        {
            service_link(service, (const struct AudioLinkMessage *)message);
        }
        ReplyMsg(message);
    }
    while ((message = GetMsg(service->port)) != NULL)
    {
        service_take(service, (const struct HaraldEvent *)message);
        ReplyMsg(message);
    }
}

/**
 * service_loop() - Serve until the stack stops or the user breaks.
 * @service: the program, its session open
 */
static void service_loop(struct Service *service)
{
    ULONG events = 1UL << service->port->mp_SigBit;
    ULONG link = 1UL << service->link->mp_SigBit;
    ULONG timer = 1UL << service->replies->mp_SigBit;

    while (!service->quit)
    {
        service_arm(service);

        ULONG signals = Wait(events | link | timer | SIGBREAKF_CTRL_C);

        if ((signals & timer) && service->timerArmed && CheckIO((struct IORequest *)service->timer) != NULL)
        {
            (void)WaitIO((struct IORequest *)service->timer);
            service->timerArmed = FALSE;
        }
        audio_service_time(service->audio, service_now());
        service_messages(service);
        service->quit = (BOOL)(service->quit || (signals & SIGBREAKF_CTRL_C));
    }
}

/**
 * service_publish() - Put the service records into the stack's service database.
 * @service: the program, its session open
 *
 * The audio source's, and the remote control's two. They go with the session.
 */
static void service_publish(struct Service *service)
{
    static ULONG (*const records[RECORDS])(UBYTE *buffer, ULONG capacity) = {audio_source_record, remote_record_target,
                                                                             remote_record_controller};
    UBYTE record[RECORD_ROOM];

    for (ULONG index = 0; index < RECORDS; index++)
    {
        ULONG length = records[index](record, sizeof(record));

        if (length != 0)
        {
            (void)HaraldPublishService(service->session, record, length);
        }
    }
}

/**
 * service_unlink() - Take the driver's port out of the system and reply what is on it.
 * @service: the program
 *
 * The driver finds the port under Forbid(): once it is removed nothing more comes.
 */
static void service_unlink(struct Service *service)
{
    struct Message *message;

    Forbid();
    RemPort(service->link);
    while ((message = GetMsg(service->link)) != NULL)
    {
        ReplyMsg(message);
    }
    Permit();
}

/**
 * service_serve() - Open the session, serve, and close it.
 * @service: the program, its ports and timer open
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started or the PSMs are another program's.
 */
static LONG service_serve(struct Service *service)
{
    const struct HaraldUUID uuid = HARALD_UUID16(AUDIO_SOURCE_SINK_SERVICE);
    const struct HaraldChannelSpec audio = {AUDIO_SOURCE_PSM, AUDIO_SOURCE_SECURITY, 0};
    const struct HaraldChannelSpec control = {REMOTE_PSM_CONTROL, REMOTE_SECURITY, 0};
    struct Message *message;
    LONG rc = RETURN_WARN;

    service->session = HaraldOpenSession(service->port);
    if (service->session == HARALD_HANDLE_NONE)
    {
        return RETURN_WARN;
    }

    LONG first = HaraldListen(service->session, &audio);
    LONG second = HaraldListen(service->session, &control);

    if (first > 0 && second > 0)
    {
        service->listenAudio = (HaraldHandle)first;
        service->listenControl = (HaraldHandle)second;
        audio_service_init(service->audio, &serviceOps, service, service_now());
        service_load(service->audio);
        service_publish(service);
        (void)HaraldWatchService(service->session, &uuid);
        service_adapters(service);
        AddPort(service->link);
        service_loop(service);
        service_unlink(service);
        service_arm(service);
        audio_service_stop(service->audio);
        rc = RETURN_OK;
    }
    HaraldCloseSession(service->session);
    while ((message = GetMsg(service->port)) != NULL)
    {
        ReplyMsg(message);
    }

    return rc;
}

/**
 * service_close() - Give back what service_open() took.
 * @service: the program
 */
static void service_close(struct Service *service)
{
    if (service->timerArmed)
    {
        AbortIO((struct IORequest *)service->timer);
        (void)WaitIO((struct IORequest *)service->timer);
    }
    if (TimerBase != NULL)
    {
        CloseDevice((struct IORequest *)service->timer);
    }
    DeleteIORequest((struct IORequest *)service->timer);
    DeleteMsgPort(service->replies);
    DeleteMsgPort(service->link);
    DeleteMsgPort(service->port);
    FreeVec(service->audio);
    CloseLibrary(HaraldBase);
}

/**
 * service_open() - Take what the program needs: the library, its ports, timer.device, the service's memory.
 * @service: the program, cleared
 *
 * The driver's port gets its name here and joins the system when the
 * session is open. A second copy of the program finds the name taken.
 *
 * Return: FALSE when something is missing; service_close() gives back what was taken.
 */
static BOOL service_open(struct Service *service)
{
    HaraldBase = OpenLibrary((STRPTR)HARALD_NAME, 0);
    service->port = CreateMsgPort();
    service->link = CreateMsgPort();
    service->replies = CreateMsgPort();
    service->audio = AllocVec(audio_service_size(), MEMF_ANY | MEMF_CLEAR);
    if (HaraldBase == NULL || service->port == NULL || service->link == NULL || service->replies == NULL ||
        service->audio == NULL || FindPort((STRPTR)AUDIO_LINK_PORT) != NULL)
    {
        return FALSE;
    }
    service->link->mp_Node.ln_Name = (char *)AUDIO_LINK_PORT;
    service->timer = (struct timerequest *)CreateIORequest(service->replies, sizeof(struct timerequest));
    if (service->timer == NULL ||
        OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, (struct IORequest *)service->timer, 0) != 0)
    {
        return FALSE;
    }
    TimerBase = service->timer->tr_node.io_Device;

    return TRUE;
}

/**
 * main() - Serve wireless speakers and headphones until the stack stops.
 *
 * Return: RETURN_OK, RETURN_WARN when the stack is not started, RETURN_FAIL.
 */
int main(void)
{
    static struct Service service;
    LONG rc = RETURN_FAIL;

    if (service_open(&service))
    {
        LONG priority = SetTaskPri(FindTask(NULL), SERVICE_PRIORITY);

        rc = service_serve(&service);
        (void)SetTaskPri(FindTask(NULL), priority);
    }
    service_close(&service);

    return rc;
}
