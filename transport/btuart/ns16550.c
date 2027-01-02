/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ns16550.c - the back end for a 16550-compatible UART, the one the
 * Raspberry Pi 5 and the Compute Module 5 (BCM2712) wire to their
 * Bluetooth controller ("brcm,bcm7271-uart"). Written from the 16550's
 * published register description.
 *
 * The SoC's UART has the 16550's registers, each in a little-endian
 * 32-bit word of its own (the device tree's reg-shift 2, reg-io-width 4),
 * and FIFOs of 32 octets. Its clock is the device tree's
 * "clock-frequency": 96 MHz on the boards measured, which divides to
 * 3 000 000 baud exactly.
 *
 * Octets are moved by the interrupt. The transmit interrupt comes when the
 * transmit FIFO is empty, so a whole FIFO is written each time. The
 * receive interrupt comes at the FIFO's trigger level, or when octets have
 * waited there for the time of four characters; that time-out can come
 * with nothing left to read, and one read of the receive register ends it.
 * With flow control on, the UART itself drops RTS as its receive FIFO
 * fills (auto flow control, MCR.AFE with MCR.RTS).
 *
 * Reading the line status register clears its error bits. Whatever is
 * read is kept in struct Uart's status until the octet it belongs to, the
 * one at the head of the receive FIFO, is taken.
 *
 * After the divisor is changed the interrupt enable register is written
 * again: on the BCM2712 it was found cleared after a change of speed.
 */

#include <iomem.h>

#include "transport/btuart/uart.h"

#define NS16550_STRIDE 4u           /* octets from one register to the next */
#define NS16550_FIFO 32u            /* octets the transmit FIFO holds */
#define NS16550_DIVISOR_LOW 0xFFu   /* the divisor's octet in DLL */
#define NS16550_DIVISOR_SHIFT 8u    /* and the bits below the one in DLM */
#define NS16550_EMPTY_POLLS 2000u   /* how often the last octet is looked for before the UART is stopped anyway */
#define NS16550_SERVICE_ROUNDS 8u   /* interrupt causes handled in one service, at most */
#define NS16550_SAMPLES 16u         /* the clock is divided by sixteen times the speed */

/* Register numbers; the offset is the number times NS16550_STRIDE. */
enum Ns16550Register : ULONG
{
    NS16550_RBR = 0, /* receive buffer (read); THR, transmit (write); DLL with LCR_DLAB */
    NS16550_IER = 1, /* interrupt enable; DLM with LCR_DLAB */
    NS16550_IIR = 2, /* interrupt identification (read); FCR, FIFO control (write) */
    NS16550_LCR = 3, /* line control */
    NS16550_MCR = 4, /* modem control */
    NS16550_LSR = 5, /* line status */
    NS16550_MSR = 6, /* modem status */
};

#define NS16550_THR NS16550_RBR
#define NS16550_DLL NS16550_RBR
#define NS16550_DLM NS16550_IER
#define NS16550_FCR NS16550_IIR

/* NS16550_IER. */
enum Ns16550Enable : ULONG
{
    NS16550_IER_RECEIVE = 1u << 0, /* octets received, or waiting */
    NS16550_IER_EMPTY = 1u << 1,   /* the transmit FIFO is empty */
    NS16550_IER_STATUS = 1u << 2,  /* a line error */
};

/* NS16550_IIR: bit 0 clear means an interrupt is pending; bits 1 to 3 say which. */
enum Ns16550Cause : ULONG
{
    NS16550_IIR_NONE = 1u << 0,      /* nothing pending */
    NS16550_IIR_CAUSE = 0x0Eu,       /* the cause's bits */
    NS16550_IIR_MODEM = 0x00u,       /* a modem line changed */
    NS16550_IIR_EMPTY = 0x02u,       /* the transmit FIFO is empty */
    NS16550_IIR_RECEIVE = 0x04u,     /* the receive FIFO reached its trigger level */
    NS16550_IIR_STATUS = 0x06u,      /* a line error */
    NS16550_IIR_TIMEOUT = 0x0Cu,     /* received octets have waited */
};

/* NS16550_FCR. */
enum Ns16550Fifo : ULONG
{
    NS16550_FCR_ENABLE = 1u << 0,        /* FIFOs on */
    NS16550_FCR_CLEAR_RECEIVE = 1u << 1, /* empty the receive FIFO */
    NS16550_FCR_CLEAR_SEND = 1u << 2,    /* empty the transmit FIFO */
    NS16550_FCR_TRIGGER_HALF = 2u << 6,  /* the receive interrupt's level: the third of four */
};

/* NS16550_LCR. */
enum Ns16550Line : ULONG
{
    NS16550_LCR_WORD8 = 3u << 0,  /* eight data bits */
    NS16550_LCR_PARITY = 1u << 3, /* parity on */
    NS16550_LCR_EVEN = 1u << 4,   /* and even */
    NS16550_LCR_DLAB = 1u << 7,   /* registers 0 and 1 are the divisor */
};

/* NS16550_MCR. */
enum Ns16550Modem : ULONG
{
    NS16550_MCR_DTR = 1u << 0, /* DTR asserted */
    NS16550_MCR_RTS = 1u << 1, /* RTS asserted */
    NS16550_MCR_AFE = 1u << 5, /* auto flow control: RTS from the receive FIFO, sending only on CTS */
};

/* NS16550_LSR. */
enum Ns16550Status : ULONG
{
    NS16550_LSR_READY = 1u << 0,   /* an octet waits in the receive FIFO */
    NS16550_LSR_OVERRUN = 1u << 1, /* octets were lost: the receive FIFO was full */
    NS16550_LSR_PARITY = 1u << 2,  /* the octet at the head had a wrong parity */
    NS16550_LSR_FRAMING = 1u << 3, /* it had no stop bit */
    NS16550_LSR_BREAK = 1u << 4,   /* the line was held low */
    NS16550_LSR_EMPTY = 1u << 5,   /* the transmit FIFO is empty */
    NS16550_LSR_IDLE = 1u << 6,    /* and the last octet has left the line */
};

#define NS16550_LSR_DAMAGED (NS16550_LSR_PARITY | NS16550_LSR_FRAMING | NS16550_LSR_BREAK)
#define NS16550_LSR_ERRORS (NS16550_LSR_OVERRUN | NS16550_LSR_DAMAGED)

/**
 * ns16550_register() - Where one of the UART's registers is.
 * @uart: the UART
 * @number: an enum Ns16550Register
 *
 * Return: its address.
 */
static inline APTR ns16550_register(const struct Uart *uart, ULONG number)
{
    return (UBYTE *)uart->registers + number * NS16550_STRIDE;
}

/**
 * ns16550_read() - Read one of the UART's registers.
 * @uart: the UART
 * @number: an enum Ns16550Register
 *
 * Return: its value.
 */
static inline ULONG ns16550_read(const struct Uart *uart, ULONG number)
{
    return mmio_read32(ns16550_register(uart, number));
}

/**
 * ns16550_write() - Write one of the UART's registers.
 * @uart: the UART
 * @number: an enum Ns16550Register
 * @value: what to write
 */
static inline void ns16550_write(const struct Uart *uart, ULONG number, ULONG value)
{
    mmio_write32(value, ns16550_register(uart, number));
}

/**
 * ns16550_status() - Read the line status, keeping its errors.
 * @uart: the UART
 *
 * Return: the line status register, with the errors read before and not yet given to an octet.
 */
static ULONG ns16550_status(struct Uart *uart)
{
    ULONG status = ns16550_read(uart, NS16550_LSR);

    uart->status |= status & NS16550_LSR_ERRORS;

    return status | uart->status;
}

/**
 * ns16550_modem() - The modem control register's value for the UART's state.
 * @uart: the UART
 *
 * Return: RTS de-asserted and no flow control while held, else RTS
 * asserted and flow control as the line's flags say.
 */
static ULONG ns16550_modem(const struct Uart *uart)
{
    ULONG modem = NS16550_MCR_DTR;

    if (!uart->held)
    {
        modem |= NS16550_MCR_RTS;
        if (uart->flags & UART_LINE_FLOW_CONTROL)
        {
            modem |= NS16550_MCR_AFE;
        }
    }

    return modem;
}

/**
 * ns16550_fill() - Move octets of the buffer being sent into the transmit FIFO.
 * @uart: the UART
 *
 * The FIFO's level cannot be read: octets go in only when it is empty, a
 * FIFO's worth at a time.
 *
 * Return: TRUE when octets are left.
 */
static BOOL ns16550_fill(struct Uart *uart)
{
    if (uart->left != 0 && (ns16550_status(uart) & NS16550_LSR_EMPTY))
    {
        for (ULONG written = 0; written < NS16550_FIFO && uart->left != 0; written++)
        {
            ns16550_write(uart, NS16550_THR, *uart->sending);
            uart->sending++;
            uart->left--;
        }
    }

    return (BOOL)(uart->left != 0);
}

/**
 * ns16550_stop() - Stop the UART.
 * @uart: the UART
 *
 * An octet on its way out is waited for, a bounded time. RTS is de-asserted.
 */
static void ns16550_stop(struct Uart *uart)
{
    ns16550_write(uart, NS16550_IER, 0);
    for (ULONG poll = 0; poll < NS16550_EMPTY_POLLS; poll++)
    {
        if (ns16550_status(uart) & NS16550_LSR_IDLE)
        {
            break;
        }
    }
    ns16550_write(uart, NS16550_MCR, 0);
    ns16550_write(uart, NS16550_FCR, NS16550_FCR_ENABLE | NS16550_FCR_CLEAR_RECEIVE | NS16550_FCR_CLEAR_SEND);
    uart->left = 0;
    uart->status = 0;
}

/**
 * ns16550_line() - Set the speed and format and start the UART.
 * @uart: the UART
 * @baud: bits per second
 * @flags: enum UartLineFlag
 *
 * The divisor is the clock over sixteen times the speed, rounded to the nearest.
 */
static void ns16550_line(struct Uart *uart, ULONG baud, UWORD flags)
{
    ULONG divisor = (uart->clock / (NS16550_SAMPLES / 2u) / baud + 1u) / 2u;
    ULONG format = NS16550_LCR_WORD8;

    if (flags & UART_LINE_EVEN_PARITY)
    {
        format |= NS16550_LCR_PARITY | NS16550_LCR_EVEN;
    }
    ns16550_stop(uart);
    uart->flags = flags;
    ns16550_write(uart, NS16550_LCR, NS16550_LCR_DLAB);
    ns16550_write(uart, NS16550_DLL, divisor & NS16550_DIVISOR_LOW);
    ns16550_write(uart, NS16550_DLM, (divisor >> NS16550_DIVISOR_SHIFT) & NS16550_DIVISOR_LOW);
    ns16550_write(uart, NS16550_LCR, format);
    ns16550_write(uart, NS16550_FCR, NS16550_FCR_ENABLE | NS16550_FCR_CLEAR_RECEIVE | NS16550_FCR_CLEAR_SEND |
                                         NS16550_FCR_TRIGGER_HALF);
    ns16550_write(uart, NS16550_MCR, ns16550_modem(uart));
    ns16550_write(uart, NS16550_IER, NS16550_IER_RECEIVE | NS16550_IER_STATUS);
}

/**
 * ns16550_hold() - Keep the far end from sending, or let it.
 * @uart: the UART
 * @held: TRUE to keep it from sending
 *
 * Held, RTS is really de-asserted: neither MCR.RTS nor MCR.AFE is set.
 */
static void ns16550_hold(struct Uart *uart, BOOL held)
{
    uart->held = held;
    ns16550_write(uart, NS16550_MCR, ns16550_modem(uart));
}

/**
 * ns16550_send() - Send a buffer.
 * @uart: the UART, with nothing being sent
 * @data: the buffer; it stays valid until it is out
 * @length: its length
 *
 * Return: TRUE when all of it went into the FIFO; else the transmit
 * interrupt carries on and UART_EVENT_SENT follows.
 */
static BOOL ns16550_send(struct Uart *uart, const UBYTE *data, ULONG length)
{
    uart->sending = data;
    uart->left = length;
    if (!ns16550_fill(uart))
    {
        return TRUE;
    }
    ns16550_write(uart, NS16550_IER, ns16550_read(uart, NS16550_IER) | NS16550_IER_EMPTY);

    return FALSE;
}

/**
 * ns16550_take() - Take the octet at the head of the receive FIFO.
 * @uart: the UART, with an octet waiting
 * @octet: where it goes
 *
 * Return: UART_EVENT_OVERRUN and UART_EVENT_LINE_ERROR as its status says;
 * with UART_EVENT_LINE_ERROR the octet is damaged and is not to be kept.
 */
static ULONG ns16550_take(struct Uart *uart, UBYTE *octet)
{
    ULONG status = uart->status;
    ULONG events = 0;

    uart->status = 0;
    *octet = (UBYTE)ns16550_read(uart, NS16550_RBR);
    if (status & NS16550_LSR_OVERRUN)
    {
        events |= UART_EVENT_OVERRUN;
    }
    if (status & NS16550_LSR_DAMAGED)
    {
        events |= UART_EVENT_LINE_ERROR;
    }

    return events;
}

/**
 * ns16550_drain() - Move what has arrived out of the receive FIFO.
 * @uart: the UART
 * @received: where the octets go
 * @room: how many fit there
 * @count: added to for each octet stored
 *
 * A damaged octet is dropped.
 *
 * Return: UART_EVENT_OVERRUN and UART_EVENT_LINE_ERROR as they were seen.
 */
static ULONG ns16550_drain(struct Uart *uart, UBYTE *received, ULONG room, ULONG *count)
{
    ULONG events = 0;

    while (*count < room && (ns16550_status(uart) & NS16550_LSR_READY))
    {
        UBYTE octet;
        ULONG seen = ns16550_take(uart, &octet);

        events |= seen;
        if (!(seen & UART_EVENT_LINE_ERROR))
        {
            received[(*count)++] = octet;
        }
    }

    return events;
}

/**
 * ns16550_cause() - Handle one interrupt cause.
 * @uart: the UART
 * @cause: the cause, as NS16550_IIR_CAUSE of the IIR
 * @received: where received octets go
 * @room: how many fit there
 * @count: added to for each octet stored
 *
 * Return: enum UartEvent flags, without UART_EVENT_MINE.
 */
static ULONG ns16550_cause(struct Uart *uart, ULONG cause, UBYTE *received, ULONG room, ULONG *count)
{
    if (cause == NS16550_IIR_EMPTY)
    {
        if (ns16550_fill(uart))
        {
            return 0;
        }
        ns16550_write(uart, NS16550_IER, ns16550_read(uart, NS16550_IER) & ~(ULONG)NS16550_IER_EMPTY);
        return UART_EVENT_SENT;
    }
    if (cause == NS16550_IIR_MODEM)
    {
        (void)ns16550_read(uart, NS16550_MSR);
        return 0;
    }
    if (cause == NS16550_IIR_TIMEOUT && !(ns16550_status(uart) & NS16550_LSR_READY))
    {
        /* Only reading the receive register ends a time-out with nothing to read. Done for no other cause: an
         * octet that arrived just before the read would be lost */
        (void)ns16550_read(uart, NS16550_RBR);
        return 0;
    }

    return ns16550_drain(uart, received, room, count);
}

/**
 * ns16550_service() - The interrupt's service.
 * @uart: the UART
 * @received: where received octets go
 * @room: how many fit there
 * @count: set to how many were stored
 *
 * The causes are handled until none is pending, a bounded number of
 * times. Reading the IIR takes the "transmit FIFO is empty" cause back, so
 * it is read only when what it says is handled. Octets left in the FIFO
 * for want of room keep the interrupt asserted.
 *
 * Return: enum UartEvent flags; 0 when the UART had not asked.
 */
static ULONG ns16550_service(struct Uart *uart, UBYTE *received, ULONG room, ULONG *count)
{
    ULONG events = 0;

    *count = 0;
    for (ULONG round = 0; round < NS16550_SERVICE_ROUNDS && *count < room; round++)
    {
        ULONG identity = ns16550_read(uart, NS16550_IIR);

        if (identity & NS16550_IIR_NONE)
        {
            break;
        }
        events |= UART_EVENT_MINE | ns16550_cause(uart, identity & NS16550_IIR_CAUSE, received, room, count);
    }

    return events;
}

/**
 * ns16550_idle() - Whether everything given to send() has left the line.
 * @uart: the UART
 *
 * Return: TRUE when no buffer is being sent and the last octet has left the line.
 */
static BOOL ns16550_idle(struct Uart *uart)
{
    return (BOOL)(uart->left == 0 && (ns16550_status(uart) & NS16550_LSR_IDLE));
}

const struct UartOps uartNs16550 = {
    "brcm,bcm7271-uart", ns16550_line, ns16550_hold, ns16550_send, ns16550_service, ns16550_idle, ns16550_stop,
};
