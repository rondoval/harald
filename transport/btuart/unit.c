/* SPDX-License-Identifier: MPL-2.0 */
/*
 * unit.c - btuart.device's unit: opening and closing it, and the changes
 * of the controller's power and of the line (btuart.h).
 *
 * All of it runs on the caller's task and may wait there. What the
 * interrupt shares (stream.c) is touched with interrupts disabled.
 */

#include <exec/errors.h>
#include <exec/memory.h>
#include <proto/exec.h>

#include <debug.h>
#include <drv_timer.h>
#include <minlist.h>

#include "transport/btuart/btuart.h"

#define UNIT_BAUD_START 115200u  /* the line speed a controller starts at after power-up */
#define UNIT_POWER_OFF_WAIT 100u /* milliseconds the controller is kept off */
#define UNIT_POWER_ON_WAIT 120u  /* milliseconds it needs before its first command */
#define UNIT_DRAIN_WAIT 2000u    /* milliseconds packets may take to leave before the line changes */

/**
 * unit_power_up() - Switch the controller off and on, the line at its power-up settings.
 * @unit: the unit
 *
 * While the controller starts, the line is held: RTS de-asserted and flow
 * control off, as this chip family wants. Packets not sent or not read yet
 * are dropped; writes that wait are replied as taken.
 *
 * Return: FALSE, nothing changed, when there is no timer for the waits.
 */
static BOOL unit_power_up(struct BtuartUnit *unit)
{
    struct ExecBase *SysBase = unit->base->sysBase;
    const struct Board *board = &unit->base->board;
    struct drv_timer timer;

    if (!drv_timer_open(&timer, SysBase))
    {
        return FALSE;
    }
    Disable();
    unit->uart.ops->hold(&unit->uart, TRUE);
    stream_restart(unit, UNIT_BAUD_START, UART_LINE_FLOW_CONTROL);
    ring_clear(&unit->outgoing);
    ring_clear(&unit->received);
    stream_end_all(unit, &unit->writes, 0);
    Enable();

    board_power(SysBase, board, FALSE);
    drv_timer_sleep_ms(&timer, UNIT_POWER_OFF_WAIT);
    board_power(SysBase, board, TRUE);
    drv_timer_sleep_ms(&timer, UNIT_POWER_ON_WAIT);
    drv_timer_close(&timer);

    Disable();
    stream_restart(unit, UNIT_BAUD_START, UART_LINE_FLOW_CONTROL);
    unit->uart.ops->hold(&unit->uart, FALSE);
    unit->fresh = TRUE;
    Enable();

    return TRUE;
}

/**
 * unit_drained() - Whether every packet taken has left the line.
 * @unit: the unit
 *
 * Return: TRUE when nothing waits to be sent and the UART is idle.
 */
static BOOL unit_drained(struct BtuartUnit *unit)
{
    struct ExecBase *SysBase = unit->base->sysBase;

    Disable();
    BOOL drained = (BOOL)(!unit->busy && ring_next(&unit->outgoing) == 0 && unit->uart.ops->idle(&unit->uart));
    Enable();

    return drained;
}

/**
 * unit_set_line() - Change the line's settings.
 * @unit: the unit
 * @baud: bits per second
 * @flags: enum UartLineFlag
 *
 * Packets taken before are let out first, for a bounded time. Octets that
 * have arrived without making a whole packet are dropped.
 */
void unit_set_line(struct BtuartUnit *unit, ULONG baud, UWORD flags)
{
    struct ExecBase *SysBase = unit->base->sysBase;
    struct drv_timer timer;

    if (drv_timer_open(&timer, SysBase))
    {
        for (ULONG waited = 0; waited < UNIT_DRAIN_WAIT && !unit_drained(unit); waited++)
        {
            drv_timer_sleep_ms(&timer, 1);
        }
        drv_timer_close(&timer);
    }
    Disable();
    stream_restart(unit, baud, flags);
    stream_pump(unit);
    Enable();
}

/**
 * unit_power_cycle() - Switch the controller off and on again.
 * @unit: the unit
 *
 * A controller that was switched on and has been sent nothing since is as
 * a power cycle leaves it: only the line is set again.
 *
 * Return: FALSE, nothing changed, when there is no timer for the waits.
 */
BOOL unit_power_cycle(struct BtuartUnit *unit)
{
    struct ExecBase *SysBase = unit->base->sysBase;

    if (!unit->fresh)
    {
        return unit_power_up(unit);
    }
    Disable();
    stream_restart(unit, UNIT_BAUD_START, UART_LINE_FLOW_CONTROL);
    Enable();

    return TRUE;
}

/**
 * unit_add_server() - Install the interrupt server on the UART's interrupt.
 * @unit: the unit
 *
 * Return: FALSE when the interrupt cannot be had.
 */
static BOOL unit_add_server(struct BtuartUnit *unit)
{
    struct BtuartBase *base = unit->base;
    struct ExecBase *SysBase = base->sysBase;

    unit->interrupt.is_Node.ln_Type = NT_INTERRUPT;
    unit->interrupt.is_Node.ln_Name = (char *)base->device.dd_Library.lib_Node.ln_Name;
    unit->interrupt.is_Data = unit;
    unit->interrupt.is_Code = (APTR)btuart_interrupt;
    LONG error = int_line_resolve(&base->interrupts, OpenResource((CONST_STRPTR) "devicetree.resource"),
                                  &base->board.interrupt, &unit->interruptLine);
    if (error == INTERR_OK)
    {
        error = int_line_add_server(&base->interrupts, &unit->interruptLine, &unit->interrupt);
    }
    if (error != INTERR_OK)
    {
        Kprintf("[btuart] the UART's interrupt cannot be had: error %ld\n", error);
    }

    return (BOOL)(error == INTERR_OK);
}

/**
 * unit_open() - Start the unit: the UART, its interrupt and the controller.
 * @unit: the unit, closed
 *
 * The UART stays stopped until its interrupt server is there.
 *
 * Return: FALSE without the UART's pins, memory, the interrupt or a timer.
 */
BOOL unit_open(struct BtuartUnit *unit)
{
    struct BtuartBase *base = unit->base;
    const struct Board *board = &base->board;
    struct ExecBase *SysBase = base->sysBase;

    if (!board_set_pins(SysBase, board))
    {
        Kprintf("[btuart] the pin controller's registers are not as expected\n");
        return FALSE;
    }
    unit->storage = AllocMem(BTUART_STORAGE_SIZE, MEMF_PUBLIC);
    if (unit->storage == NULL)
    {
        return FALSE;
    }
    ring_init(&unit->received, unit->storage, BTUART_RECEIVED_SIZE);
    ring_init(&unit->outgoing, unit->storage + BTUART_RECEIVED_SIZE, BTUART_OUTGOING_SIZE);
    _NewMinList(&unit->reads);
    _NewMinList(&unit->writes);
    h4_init(&unit->framer, board->extras, board->extraCount, stream_packet, unit);
    unit->stats = (struct HciTransportStats){0};
    unit->gone = FALSE;
    unit->busy = FALSE;
    unit->uart = (struct Uart){
        .ops = board->uartOps,
        .registers = board->uartRegisters,
        .clock = board->uartClock,
        .held = TRUE,
    };

    Disable();
    unit->uart.ops->stop(&unit->uart);
    Enable();
    if (!unit_add_server(unit))
    {
        FreeMem(unit->storage, BTUART_STORAGE_SIZE);
        unit->storage = NULL;
        return FALSE;
    }
    unit->open = TRUE;
    if (!unit_power_up(unit))
    {
        unit_close(unit);
        return FALSE;
    }

    return TRUE;
}

/**
 * unit_close() - Stop the unit and switch the controller off.
 * @unit: the unit, open
 *
 * Requests still waiting are returned as aborted. A controller that was
 * given up is listed again, a bounded number of times, so that the stack
 * opens it afresh.
 */
void unit_close(struct BtuartUnit *unit)
{
    struct BtuartBase *base = unit->base;
    struct ExecBase *SysBase = base->sysBase;

    Disable();
    unit->uart.ops->stop(&unit->uart);
    stream_end_all(unit, &unit->reads, IOERR_ABORTED);
    stream_end_all(unit, &unit->writes, IOERR_ABORTED);
    Enable();
    int_line_rem_server(&base->interrupts, &unit->interruptLine, &unit->interrupt);
    board_power(SysBase, &base->board, FALSE);
    FreeMem(unit->storage, BTUART_STORAGE_SIZE);
    unit->storage = NULL;
    unit->open = FALSE;
    if (unit->gone && unit->relists < BTUART_RELISTS_MAX)
    {
        unit->relists++;
        (void)hcit_registry_add(SysBase, base->device.dd_Library.lib_Node.ln_Name, BTUART_UNIT);
    }
}
