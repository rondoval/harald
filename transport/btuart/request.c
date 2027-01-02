/* SPDX-License-Identifier: MPL-2.0 */
/*
 * request.c - btuart.device's commands (btuart.h): what BeginIO() and
 * AbortIO() do with a request.
 *
 * Reads and writes are whole packets. A read without a packet and a write
 * without room wait in the unit's lists, and the interrupt replies to them
 * (stream.c). Commands that touch what the interrupt shares run with
 * interrupts disabled; the slow ones, a change of the line or of the power,
 * run and wait on the caller's task (unit.c).
 */

#include <devices/newstyle.h>
#include <exec/errors.h>
#include <proto/exec.h>

#include <memory.h>

#include "transport/btuart/btuart.h"

#define REQUEST_COMMAND_HEADER 3u /* a command's opcode and length octet */
#define REQUEST_COMMAND_MAX (1u + REQUEST_COMMAND_HEADER + 255u) /* the longest command with its type octet */

/* The commands the unit takes, as NSCMD_DEVICEQUERY lists them. */
static const UWORD requestCommands[] = {
    CMD_READ,          CMD_WRITE,            CMD_FLUSH,          NSCMD_DEVICEQUERY, HCIT_CMD_QUERY,
    HCIT_CMD_SET_BAUD, HCIT_CMD_POWER_CYCLE, HCIT_CMD_GET_STATS, 0,
};

/**
 * request_keep() - Keep a request until the interrupt can serve it.
 * @unit: the unit
 * @request: the request
 * @list: the list it waits in
 *
 * Interrupts are disabled by the caller.
 */
static void request_keep(struct BtuartUnit *unit, struct IOStdReq *request, struct MinList *list)
{
    struct ExecBase *SysBase = unit->base->sysBase;

    request->io_Flags &= (UBYTE)~IOF_QUICK;
    request->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    AddTail((struct List *)list, &request->io_Message.mn_Node);
}

/**
 * request_read() - CMD_READ: one whole packet.
 * @unit: the unit
 * @request: the request
 *
 * Return: TRUE when the request is done; FALSE when it waits for a packet.
 */
static BOOL request_read(struct BtuartUnit *unit, struct IOStdReq *request)
{
    ULONG length = ring_next(&unit->received);

    if (length == 0)
    {
        request_keep(unit, request, &unit->reads);
        return FALSE;
    }
    if (length > request->io_Length)
    {
        (void)ring_take(&unit->received, NULL);
        unit->stats.droppedReadTooSmall++;
        request->io_Error = HCITERR_BAD_PACKET;
    }
    else
    {
        request->io_Actual = ring_take(&unit->received, request->io_Data);
    }

    return TRUE;
}

/**
 * request_write_fits() - Whether a write's packet is one the line carries.
 * @request: the request
 *
 * Return: FALSE for a packet without a type the host sends, without a whole header, or longer than any packet may be.
 */
static BOOL request_write_fits(const struct IOStdReq *request)
{
    const UBYTE *packet = request->io_Data;

    if (packet == NULL || request->io_Length <= REQUEST_COMMAND_HEADER || request->io_Length > H4_PACKET_MAX)
    {
        return FALSE;
    }

    return (BOOL)(packet[0] == HCIT_PACKET_COMMAND || packet[0] == HCIT_PACKET_ACL ||
                  packet[0] == HCIT_PACKET_SYNCHRONOUS);
}

/**
 * request_write() - CMD_WRITE: one whole packet.
 * @unit: the unit
 * @request: the request
 *
 * Return: TRUE when the request is done; FALSE when it waits for room in the ring.
 */
static BOOL request_write(struct BtuartUnit *unit, struct IOStdReq *request)
{
    if (!request_write_fits(request))
    {
        request->io_Error = HCITERR_BAD_PACKET;
        return TRUE;
    }
    request_keep(unit, request, &unit->writes);
    stream_accept(unit);
    stream_pump(unit);

    return FALSE;
}

/**
 * request_answer() - Copy a structure into a request's buffer, as much as fits.
 * @request: the request
 * @data: the structure
 * @size: its size
 */
static void request_answer(struct IOStdReq *request, CONST_APTR data, ULONG size)
{
    ULONG length = request->io_Length < size ? request->io_Length : size;

    if (request->io_Data == NULL)
    {
        request->io_Error = IOERR_BADADDRESS;
        return;
    }
    memcpy(request->io_Data, data, length);
    request->io_Actual = length;
}

/**
 * request_query() - HCIT_CMD_QUERY: who the controller is and what the unit takes.
 * @unit: the unit
 * @request: the request
 */
static void request_query(struct BtuartUnit *unit, struct IOStdReq *request)
{
    const struct Board *board = &unit->base->board;
    struct HciTransportQuery query = {0};

    query.version = HCIT_VERSION;
    query.bus = HCIT_BUS_UART;
    query.capabilities = HCIT_CAP_SYNCHRONOUS | HCIT_CAP_BAUD;
    if (board->power != BOARD_POWER_NONE)
    {
        query.capabilities |= HCIT_CAP_POWER_CYCLE;
    }
    query.maxPacket[HCIT_PACKET_COMMAND - 1] = REQUEST_COMMAND_MAX;
    query.maxPacket[HCIT_PACKET_ACL - 1] = H4_PACKET_MAX;
    query.maxPacket[HCIT_PACKET_SYNCHRONOUS - 1] = H4_SYNCHRONOUS_MAX;
    query.maxPacket[HCIT_PACKET_EVENT - 1] = H4_EVENT_MAX;
    hcit_copy_name(query.chipName, board->chip);
    memcpy(query.address, board->address, sizeof(query.address));
    query.addressValid = board->addressValid ? 1 : 0;
    query.maxBaud = board->maxBaud;
    request_answer(request, &query, sizeof(query));
}

/**
 * request_device_query() - NSCMD_DEVICEQUERY: the commands the unit takes.
 * @request: the request
 */
static void request_device_query(struct IOStdReq *request)
{
    struct NSDeviceQueryResult result = {0};

    result.nsdqr_SizeAvailable = sizeof(result);
    result.nsdqr_DeviceType = NSDEVTYPE_UNKNOWN;
    result.nsdqr_SupportedCommands = (UWORD *)requestCommands;
    request_answer(request, &result, sizeof(result));
}

/**
 * request_set_baud() - HCIT_CMD_SET_BAUD: the line's settings from now on.
 * @unit: the unit
 * @request: the request, with a struct HciTransportBaud
 */
static void request_set_baud(struct BtuartUnit *unit, struct IOStdReq *request)
{
    const struct HciTransportBaud *baud = request->io_Data;
    UWORD flags = 0;

    if (baud == NULL || request->io_Length < sizeof(*baud) || baud->baud == 0 ||
        baud->baud > unit->base->board.maxBaud)
    {
        request->io_Error = IOERR_BADLENGTH;
        return;
    }
    if (baud->flags & HCIT_BAUD_FLOW_CONTROL)
    {
        flags |= UART_LINE_FLOW_CONTROL;
    }
    if (baud->flags & HCIT_BAUD_EVEN_PARITY)
    {
        flags |= UART_LINE_EVEN_PARITY;
    }
    unit_set_line(unit, baud->baud, flags);
}

/**
 * request_power_cycle() - HCIT_CMD_POWER_CYCLE: the controller off and on again.
 * @unit: the unit
 * @request: the request
 */
static void request_power_cycle(struct BtuartUnit *unit, struct IOStdReq *request)
{
    if (unit->base->board.power == BOARD_POWER_NONE)
    {
        request->io_Error = IOERR_NOCMD;
        return;
    }
    if (!unit_power_cycle(unit))
    {
        request->io_Error = IOERR_OPENFAIL;
    }
}

/**
 * request_queued() - Run a command that shares state with the interrupt.
 * @unit: the unit
 * @request: the request
 *
 * Return: TRUE when the request is done; FALSE when the unit keeps it.
 */
static BOOL request_queued(struct BtuartUnit *unit, struct IOStdReq *request)
{
    struct ExecBase *SysBase = unit->base->sysBase;
    BOOL done = TRUE;

    Disable();
    if (unit->gone)
    {
        request->io_Error = HCITERR_GONE;
    }
    else if (request->io_Command == CMD_READ)
    {
        done = request_read(unit, request);
    }
    else if (request->io_Command == CMD_WRITE)
    {
        done = request_write(unit, request);
    }
    else if (request->io_Command == CMD_FLUSH)
    {
        ring_clear(&unit->received);
        h4_reset(&unit->framer);
    }
    else
    {
        request_answer(request, &unit->stats, sizeof(unit->stats));
    }
    Enable();

    return done;
}

/**
 * request_line() - Run a command that changes the line or the power.
 * @unit: the unit
 * @request: the request
 *
 * The command waits, and the stream may be lost meanwhile: it fails then too.
 */
static void request_line(struct BtuartUnit *unit, struct IOStdReq *request)
{
    if (!unit->gone && request->io_Command == HCIT_CMD_SET_BAUD)
    {
        request_set_baud(unit, request);
    }
    else if (!unit->gone)
    {
        request_power_cycle(unit, request);
    }
    if (unit->gone)
    {
        request->io_Error = HCITERR_GONE;
    }
}

/**
 * request_direct() - Run a command that needs nothing of the interrupt's state.
 * @unit: the unit
 * @request: the request
 *
 * These run on the caller's task, and the slow ones wait there. The line
 * and the power of a controller that was given up are left alone.
 */
static void request_direct(struct BtuartUnit *unit, struct IOStdReq *request)
{
    switch (request->io_Command)
    {
    case HCIT_CMD_QUERY:
        request_query(unit, request);
        break;
    case NSCMD_DEVICEQUERY:
        request_device_query(request);
        break;
    case HCIT_CMD_SET_BAUD:
    case HCIT_CMD_POWER_CYCLE:
        request_line(unit, request);
        break;
    default:
        request->io_Error = IOERR_NOCMD;
        break;
    }
}

/**
 * request_begin() - Run one request.
 * @unit: the unit
 * @request: the request
 *
 * A request the unit does not keep is replied here, unless it was quick.
 */
void request_begin(struct BtuartUnit *unit, struct IOStdReq *request)
{
    struct ExecBase *SysBase = unit->base->sysBase;
    BOOL done = TRUE;

    request->io_Error = 0;
    request->io_Actual = 0;
    switch (request->io_Command)
    {
    case CMD_READ:
    case CMD_WRITE:
    case CMD_FLUSH:
    case HCIT_CMD_GET_STATS:
        done = request_queued(unit, request);
        break;
    default:
        request_direct(unit, request);
        break;
    }
    if (done && !(request->io_Flags & IOF_QUICK))
    {
        ReplyMsg(&request->io_Message);
    }
}

/**
 * request_abort() - Return a request that waits, as aborted.
 * @unit: the unit
 * @request: the request
 *
 * A request that does not wait any more is left alone: its reply is on its way.
 */
void request_abort(struct BtuartUnit *unit, struct IOStdReq *request)
{
    struct ExecBase *SysBase = unit->base->sysBase;
    struct MinList *lists[] = {&unit->reads, &unit->writes};
    BOOL found = FALSE;

    Disable();
    for (ULONG index = 0; index < sizeof(lists) / sizeof(lists[0]); index++)
    {
        for (struct MinNode *node = lists[index]->mlh_Head; node->mln_Succ != NULL; node = node->mln_Succ)
        {
            found = (BOOL)(found || node == (struct MinNode *)request);
        }
    }
    if (found)
    {
        Remove(&request->io_Message.mn_Node);
    }
    Enable();
    if (found)
    {
        stream_reply(unit, request, IOERR_ABORTED);
    }
}
