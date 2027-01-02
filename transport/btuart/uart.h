/* SPDX-License-Identifier: MPL-2.0 */
/*
 * uart.h - what the device needs of a UART: the boundary between the unit
 * (unit.c) and the back end for one kind of UART (pl011.c, ns16550.c).
 *
 * Sending is "take this buffer and say when it is out", not "fill the
 * FIFO": a back end may move the octets itself from its interrupt, or hand
 * the buffer to a DMA channel. Receiving is the back end's interrupt
 * service, which drains what has arrived into the caller's buffer.
 *
 * Every call is made with interrupts disabled or from the interrupt.
 */

#ifndef BTUART_UART_H
#define BTUART_UART_H

#include <exec/types.h>

#include <iomem.h>

struct Uart;

/* What the interrupt's service found. */
enum UartEvent : ULONG
{
    UART_EVENT_MINE = 1u << 0,       /* the UART had asked for the interrupt */
    UART_EVENT_SENT = 1u << 1,       /* the buffer given to send() is out */
    UART_EVENT_OVERRUN = 1u << 2,    /* octets were lost before they were read */
    UART_EVENT_LINE_ERROR = 1u << 3, /* an octet arrived damaged and was dropped */
};

/* How the line is set. */
enum UartLineFlag : UWORD
{
    UART_LINE_FLOW_CONTROL = 1u << 0, /* hardware flow control (RTS/CTS) */
    UART_LINE_EVEN_PARITY = 1u << 1,  /* even parity instead of none */
};

/* One kind of UART. */
struct UartOps
{
    const char *compatible; /* the device-tree "compatible" string it drives */

    /* Set the speed and format, with empty FIFOs, and start the UART. While
     * held (hold()) the far end is kept from sending. */
    void (*line)(struct Uart *uart, ULONG baud, UWORD flags);

    /* Held: flow control off and RTS de-asserted, so the far end cannot
     * send. Released: RTS asserted, and flow control as line() was told. */
    void (*hold)(struct Uart *uart, BOOL held);

    /* Send a buffer, which stays valid until it is out. TRUE: it is out
     * already; FALSE: UART_EVENT_SENT follows. One buffer at a time. */
    BOOL (*send)(struct Uart *uart, const UBYTE *data, ULONG length);

    /* The interrupt's service: acknowledge, drain received octets into
     * @received (*@count of them, at most @room), move a buffer being sent
     * on. Returns enum UartEvent flags; without UART_EVENT_MINE the
     * interrupt was somebody else's. */
    ULONG (*service)(struct Uart *uart, UBYTE *received, ULONG room, ULONG *count);

    /* Whether everything given to send() has left the line. Reading the
     * UART's state may change it (a 16550's line errors): not const. */
    BOOL (*idle)(struct Uart *uart);

    /* Stop the UART: no interrupts, nothing sent or received. */
    void (*stop)(struct Uart *uart);
};

/* A UART. The back end's own. */
struct Uart
{
    const struct UartOps *ops;       /* its kind */
    APTR                  registers; /* where its registers are */
    ULONG                 clock;     /* the clock its speed is divided from, in Hz */
    const UBYTE          *sending;   /* what is left of the buffer being sent */
    ULONG                 left;      /* how many octets that is */
    ULONG                 status;    /* line errors read but not yet given to an octet (16550) */
    UWORD                 flags;     /* enum UartLineFlag, as line() was told */
    BOOL                  held;      /* the far end is kept from sending */
};

extern const struct UartOps uartPl011;   /* Raspberry Pi 4, CM4 */
extern const struct UartOps uartNs16550; /* Raspberry Pi 5, CM5 */

/**
 * uart_read() - Read one of a UART's registers; for the back ends.
 * @uart: the UART
 * @offset: the register, as octets from the first one
 *
 * Return: its value.
 */
static inline ULONG uart_read(const struct Uart *uart, ULONG offset)
{
    return mmio_read32((const UBYTE *)uart->registers + offset);
}

/**
 * uart_write() - Write one of a UART's registers; for the back ends.
 * @uart: the UART
 * @offset: the register, as octets from the first one
 * @value: what to write
 */
static inline void uart_write(const struct Uart *uart, ULONG offset, ULONG value)
{
    mmio_write32(value, (UBYTE *)uart->registers + offset);
}

#endif /* BTUART_UART_H */
