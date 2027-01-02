/* SPDX-License-Identifier: MPL-2.0 */
/*
 * btuart.h - btuart.device's map: the HCI transport (devices/hcitransport.h)
 * for a wireless controller on one of the board's UARTs.
 *
 *   device.c   the resident structure and the device's vectors
 *   unit.c     the one unit: opening and closing it, power and line changes
 *   stream.c   the packet stream: the interrupt, and what it shares with requests
 *   request.c  the commands: what BeginIO() and AbortIO() do with a request
 *   board.c    what the device tree says about the controller
 *   bcm2835.c  the kinds of pin controller (board.h): the Pi 4's and older ones,
 *   bcm2712.c  and the one of the Pi 5 and CM5, with their power line
 *   pl011.c    the kinds of UART (uart.h): the PL011 of the Pi 4 and CM4,
 *   ns16550.c  and the 16550 of the Pi 5 and CM5
 *   h4.c       the line's framing; ring.c  the rings of whole packets
 *
 * The device has no task. The interrupt moves octets between the UART and
 * the two rings, frames what arrives, and replies to reads; a request's own
 * work runs on the caller's task, with interrupts disabled around whatever
 * the interrupt shares.
 */

#ifndef BTUART_BTUART_H
#define BTUART_BTUART_H

#include <dos/dos.h>
#include <exec/devices.h>
#include <exec/interrupts.h>
#include <exec/io.h>
#include <exec/lists.h>

#include <devices/hcitransport.h>
#include <intline.h>

#include "transport/btuart/board.h"
#include "transport/btuart/h4.h"
#include "transport/btuart/ring.h"
#include "transport/btuart/uart.h"

#define BTUART_UNIT 0u                /* the one unit: the board's controller */
#define BTUART_RECEIVED_SIZE 16384u   /* the ring of received packets, in octets */
#define BTUART_OUTGOING_SIZE 8192u    /* the ring of packets to send */
#define BTUART_STORAGE_SIZE (BTUART_RECEIVED_SIZE + BTUART_OUTGOING_SIZE)
#define BTUART_CHUNK 64u              /* octets taken from the UART in one service */
#define BTUART_RELISTS_MAX 3u         /* times a controller given up is listed again */

struct BtuartBase;

/* The unit. */
struct BtuartUnit
{
    struct BtuartBase        *base;                   /* the device */
    struct Uart               uart;                   /* the UART the controller is on */
    struct H4Framer           framer;                 /* frames what arrives */
    struct PacketRing         received;               /* whole packets no read has taken yet */
    struct PacketRing         outgoing;               /* whole packets the UART has not been given yet */
    struct MinList            reads;                  /* CMD_READ requests that wait for a packet */
    struct MinList            writes;                 /* CMD_WRITE requests that wait for room in outgoing */
    struct Interrupt          interrupt;              /* the UART's interrupt server */
    struct int_line           interruptLine;          /* the interrupt it is on */
    struct HciTransportStats  stats;                  /* the counters of HCIT_CMD_GET_STATS */
    UBYTE                    *storage;                /* both rings' storage, one allocation */
    ULONG                     relists;                /* times the controller was listed again after being given up */
    BOOL                      open;                   /* a stack has the unit */
    BOOL                      busy;                   /* the UART has a buffer it has not sent yet */
    BOOL                      gone;                   /* the stream was lost: every request fails */
    BOOL                      fresh;                  /* the controller was switched on and nothing was sent to it since */
    UBYTE                     sending[H4_PACKET_MAX]; /* the packet the UART is sending */
    UBYTE                     chunk[BTUART_CHUNK];    /* what one service took from the UART */
};

/* The device base. */
struct BtuartBase
{
    struct Device      device;      /* the Exec device */
    struct ExecBase   *sysBase;     /* exec.library */
    struct int_service interrupts;  /* intline.h: interrupt.library, or gic400.library where there is none */
    BPTR               segList;     /* the module's segments */
    struct Board       board;       /* the controller, as the device tree describes it */
    struct BtuartUnit  unit;        /* the one unit */
};

/* unit.c: on the caller's task; these may wait */
BOOL unit_open(struct BtuartUnit *unit);
void unit_close(struct BtuartUnit *unit);
void unit_set_line(struct BtuartUnit *unit, ULONG baud, UWORD flags);
BOOL unit_power_cycle(struct BtuartUnit *unit);

/* stream.c: with interrupts disabled, or from the interrupt */
ULONG btuart_interrupt(struct ExecBase *SysBase asm("a6"), struct BtuartUnit *unit asm("a1"));
void stream_packet(APTR context, const UBYTE *packet, ULONG length);
void stream_accept(struct BtuartUnit *unit);
void stream_pump(struct BtuartUnit *unit);
void stream_restart(struct BtuartUnit *unit, ULONG baud, UWORD flags);
void stream_reply(struct BtuartUnit *unit, struct IOStdReq *request, BYTE error);
void stream_end_all(struct BtuartUnit *unit, struct MinList *list, BYTE error);

/* request.c */
void request_begin(struct BtuartUnit *unit, struct IOStdReq *request);
void request_abort(struct BtuartUnit *unit, struct IOStdReq *request);

#endif /* BTUART_BTUART_H */
