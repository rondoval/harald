/* SPDX-License-Identifier: MPL-2.0 */
/*
 * stream.c - btuart.device's packet stream: what the interrupt does, and
 * the state it shares with the requests (btuart.h).
 *
 * Receive: the interrupt drains the UART into the framer. A whole packet
 * goes straight into a waiting read, or into the ring until a read comes.
 *
 * Send: the UART is given one packet at a time from the ring of packets to
 * send. Each packet that leaves the ring makes room, and writes that wait
 * for room are replied as their packets fit.
 *
 * Everything here but the interrupt server itself is called with interrupts
 * disabled, or from the interrupt.
 */

#include <exec/errors.h>
#include <proto/exec.h>

#include <intserver.h>
#include <memory.h>

#include "transport/btuart/btuart.h"

/**
 * stream_reply() - End a request the unit had kept.
 * @unit: the unit
 * @request: the request, off its list
 * @error: its io_Error
 */
void stream_reply(struct BtuartUnit *unit, struct IOStdReq *request, BYTE error)
{
    struct ExecBase *SysBase = unit->base->sysBase;

    request->io_Error = error;
    ReplyMsg(&request->io_Message);
}

/**
 * stream_end_all() - End every request of a list.
 * @unit: the unit
 * @list: the list
 * @error: their io_Error
 */
void stream_end_all(struct BtuartUnit *unit, struct MinList *list, BYTE error)
{
    struct ExecBase *SysBase = unit->base->sysBase;
    struct IOStdReq *request;

    while ((request = (struct IOStdReq *)RemHead((struct List *)list)) != NULL)
    {
        stream_reply(unit, request, error);
    }
}

/**
 * stream_count() - Count a packet by its type.
 * @counters: the counters, one a packet type
 * @type: the packet's type octet
 */
static void stream_count(ULONG *counters, UBYTE type)
{
    if (type >= 1 && type <= HCIT_PACKET_TYPES)
    {
        counters[type - 1u]++;
    }
}

/**
 * stream_packet() - The framer's sink: a whole packet arrived.
 * @context: the unit
 * @packet: the packet, type octet first
 * @length: its length
 *
 * The oldest waiting read takes it; one whose buffer is too small fails,
 * and the packet is dropped with it. Without a read it waits in the ring,
 * or is dropped when the ring is full.
 */
void stream_packet(APTR context, const UBYTE *packet, ULONG length)
{
    struct BtuartUnit *unit = context;
    struct ExecBase *SysBase = unit->base->sysBase;
    struct IOStdReq *request = (struct IOStdReq *)RemHead((struct List *)&unit->reads);

    stream_count(unit->stats.received, packet[0]);
    if (request == NULL)
    {
        if (!ring_put(&unit->received, packet, length))
        {
            unit->stats.droppedRingFull++;
        }
    }
    else if (length > request->io_Length)
    {
        unit->stats.droppedReadTooSmall++;
        stream_reply(unit, request, HCITERR_BAD_PACKET);
    }
    else
    {
        memcpy(request->io_Data, packet, length);
        request->io_Actual = length;
        stream_reply(unit, request, 0);
    }
}

/**
 * stream_accept() - Move the packets of waiting writes into the ring, while they fit.
 * @unit: the unit
 *
 * A write is replied once its packet is in the ring.
 */
void stream_accept(struct BtuartUnit *unit)
{
    struct ExecBase *SysBase = unit->base->sysBase;
    struct IOStdReq *request;

    while ((request = (struct IOStdReq *)unit->writes.mlh_Head)->io_Message.mn_Node.ln_Succ != NULL)
    {
        if (!ring_put(&unit->outgoing, request->io_Data, request->io_Length))
        {
            return;
        }
        Remove(&request->io_Message.mn_Node);
        stream_count(unit->stats.sent, ((const UBYTE *)request->io_Data)[0]);
        request->io_Actual = request->io_Length;
        stream_reply(unit, request, 0);
    }
}

/**
 * stream_pump() - Give the UART the next packet, as long as it takes them.
 * @unit: the unit
 *
 * Each packet taken out of the ring makes room for waiting writes.
 */
void stream_pump(struct BtuartUnit *unit)
{
    while (!unit->busy && ring_next(&unit->outgoing) != 0)
    {
        ULONG length = ring_take(&unit->outgoing, unit->sending);

        unit->fresh = FALSE;
        unit->busy = (BOOL)!unit->uart.ops->send(&unit->uart, unit->sending, length);
        stream_accept(unit);
    }
}

/**
 * stream_restart() - Start the line again at a speed, with nothing buffered.
 * @unit: the unit
 * @baud: bits per second
 * @flags: enum UartLineFlag
 *
 * Octets that had arrived without making a whole packet are dropped, and
 * the framer starts at a packet boundary. A line whose stream was lost
 * stays stopped. Interrupts are disabled by the caller.
 */
void stream_restart(struct BtuartUnit *unit, ULONG baud, UWORD flags)
{
    if (unit->gone)
    {
        return;
    }
    unit->uart.ops->line(&unit->uart, baud, flags);
    unit->busy = FALSE;
    h4_reset(&unit->framer);
}

/**
 * stream_give_up() - The stream is lost: the controller is gone until the unit is opened again.
 * @unit: the unit
 *
 * Every waiting request fails, packets not sent yet are dropped, and the
 * UART is stopped.
 */
static void stream_give_up(struct BtuartUnit *unit)
{
    unit->gone = TRUE;
    unit->uart.ops->stop(&unit->uart);
    unit->busy = FALSE;
    ring_clear(&unit->outgoing);
    stream_end_all(unit, &unit->reads, HCITERR_GONE);
    stream_end_all(unit, &unit->writes, HCITERR_GONE);
}

/**
 * stream_serviced() - Act on what the UART's service found.
 * @unit: the unit
 * @events: enum UartEvent flags
 * @count: octets it put in the unit's chunk
 */
static void stream_serviced(struct BtuartUnit *unit, ULONG events, ULONG count)
{
    if (events & UART_EVENT_OVERRUN)
    {
        unit->stats.overruns++;
    }
    if (events & UART_EVENT_LINE_ERROR)
    {
        unit->stats.busErrors++;
    }
    h4_feed(&unit->framer, unit->chunk, count);
    unit->stats.framingErrors = h4_errors(&unit->framer);
    if (h4_lost(&unit->framer))
    {
        stream_give_up(unit);
        return;
    }
    if (events & UART_EVENT_SENT)
    {
        unit->busy = FALSE;
        stream_pump(unit);
    }
}

/**
 * btuart_interrupt() - The UART's interrupt server.
 * @SysBase: exec.library, in a6 as the interrupt library calls a server
 * @unit: the unit, the server's is_Data
 *
 * Return: 1 when the UART had asked (Z clear ends the chain walk), 0 when
 * the interrupt was somebody else's.
 */
EMU68_INTSERVER(btuart_interrupt)
ULONG btuart_interrupt(struct ExecBase *SysBase asm("a6"), struct BtuartUnit *unit asm("a1"))
{
    ULONG count = 0;
    ULONG events = unit->uart.ops->service(&unit->uart, unit->chunk, sizeof(unit->chunk), &count);

    (void)SysBase;
    if (!(events & UART_EVENT_MINE))
    {
        return 0;
    }
    stream_serviced(unit, events, count);

    return 1;
}
