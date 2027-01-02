/* SPDX-License-Identifier: MPL-2.0 */
/*
 * pl011.c - the back end for the ARM PrimeCell UART (PL011), the UART the
 * Raspberry Pi 4 and the Compute Module 4 wire to their Bluetooth
 * controller. Written from ARM's Technical Reference Manual (DDI 0183).
 *
 * Octets are moved by the interrupt: sixteen fit the transmit FIFO, and
 * the transmit interrupt asks for more when it has drained to an eighth.
 * The interrupt is only asked for while the FIFO was filled to the brim,
 * as it marks the level falling through the mark, not the level itself.
 * The receive interrupt comes at half a FIFO, or when octets have sat in
 * it for the time of four characters. With flow control on, the UART itself
 * drops RTS at that same half, so a late interrupt loses nothing.
 */

#include <iomem.h>

#include "transport/btuart/uart.h"

/* Register offsets. */
enum Pl011Register : ULONG
{
    PL011_DR = 0x00,   /* data: an octet, and on reading its error flags */
    PL011_FR = 0x18,   /* flags */
    PL011_IBRD = 0x24, /* the speed divisor's integer part */
    PL011_FBRD = 0x28, /* and its fraction, in 64ths */
    PL011_LCRH = 0x2C, /* line control; writing it latches the divisor */
    PL011_CR = 0x30,   /* control */
    PL011_IFLS = 0x34, /* the FIFO levels the interrupts mark */
    PL011_IMSC = 0x38, /* interrupt mask: 1 lets one through */
    PL011_MIS = 0x40,  /* the interrupts asserted, after the mask */
    PL011_ICR = 0x44,  /* interrupt clear */
};

/* PL011_DR on reading: flags above the octet. */
enum Pl011Data : ULONG
{
    PL011_DR_OCTET = 0xFF,        /* the octet */
    PL011_DR_FRAMING = 1u << 8,   /* it had no stop bit */
    PL011_DR_PARITY = 1u << 9,    /* its parity was wrong */
    PL011_DR_BREAK = 1u << 10,    /* the line was held low */
    PL011_DR_OVERRUN = 1u << 11,  /* octets before it were lost: the FIFO was full */
};

#define PL011_DR_DAMAGED (PL011_DR_FRAMING | PL011_DR_PARITY | PL011_DR_BREAK)

/* PL011_FR. */
enum Pl011Flag : ULONG
{
    PL011_FR_BUSY = 1u << 3, /* an octet is on its way out */
    PL011_FR_RXFE = 1u << 4, /* the receive FIFO is empty */
    PL011_FR_TXFF = 1u << 5, /* the transmit FIFO is full */
    PL011_FR_TXFE = 1u << 7, /* the transmit FIFO is empty */
};

/* PL011_LCRH. */
enum Pl011Line : ULONG
{
    PL011_LCRH_PEN = 1u << 1,   /* parity on */
    PL011_LCRH_EPS = 1u << 2,   /* and even */
    PL011_LCRH_FEN = 1u << 4,   /* FIFOs on */
    PL011_LCRH_WLEN8 = 3u << 5, /* eight data bits */
};

/* PL011_CR. */
enum Pl011Control : ULONG
{
    PL011_CR_UARTEN = 1u << 0, /* the UART runs */
    PL011_CR_TXE = 1u << 8,    /* it sends */
    PL011_CR_RXE = 1u << 9,    /* it receives */
    PL011_CR_RTS = 1u << 11,   /* RTS asserted, while the UART does not drive it itself */
    PL011_CR_RTSEN = 1u << 14, /* the UART drives RTS from the receive FIFO's level */
    PL011_CR_CTSEN = 1u << 15, /* the UART sends only while CTS is asserted */
};

/* PL011_IFLS: the levels, an eighth of a FIFO to seven eighths. */
enum Pl011Level : ULONG
{
    PL011_IFLS_TX_EIGHTH = 0u << 0, /* transmit: at most an eighth is left */
    PL011_IFLS_RX_HALF = 2u << 3,   /* receive: at least half is filled */
};

/* The interrupts, in PL011_IMSC, PL011_MIS and PL011_ICR. */
enum Pl011Interrupt : ULONG
{
    PL011_INT_RX = 1u << 4,       /* the receive FIFO reached its level */
    PL011_INT_TX = 1u << 5,       /* the transmit FIFO fell to its level */
    PL011_INT_TIMEOUT = 1u << 6,  /* received octets have waited */
    PL011_INT_OVERRUN = 1u << 10, /* an octet arrived with the receive FIFO full */
    PL011_INT_ALL = 0x7FF,        /* every interrupt the UART has */
};

#define PL011_INT_RECEIVE (PL011_INT_RX | PL011_INT_TIMEOUT | PL011_INT_OVERRUN)
#define PL011_DIVISOR_FRACTION_BITS 6u  /* the divisor has six bits of fraction */
#define PL011_DIVISOR_FRACTION_MASK 0x3Fu /* those bits */
#define PL011_BUSY_POLLS 2000u          /* how often the last octet is looked for before the UART is stopped anyway */

/**
 * pl011_register() - Where one of the UART's registers is.
 * @uart: the UART
 * @offset: an enum Pl011Register
 *
 * Return: its address.
 */
static inline APTR pl011_register(const struct Uart *uart, ULONG offset)
{
    return (UBYTE *)uart->registers + offset;
}

/**
 * pl011_control() - The control register's value for the UART's state.
 * @uart: the UART
 *
 * Return: the UART running both ways; RTS de-asserted and no flow control
 * while held, else RTS asserted and flow control as the line's flags say.
 */
static ULONG pl011_control(const struct Uart *uart)
{
    ULONG control = PL011_CR_UARTEN | PL011_CR_TXE | PL011_CR_RXE;

    if (!uart->held)
    {
        control |= PL011_CR_RTS;
        if (uart->flags & UART_LINE_FLOW_CONTROL)
        {
            control |= PL011_CR_RTSEN | PL011_CR_CTSEN;
        }
    }

    return control;
}

/**
 * pl011_fill() - Move octets of the buffer being sent into the transmit FIFO.
 * @uart: the UART
 *
 * Return: TRUE when the FIFO is full and octets are left.
 */
static BOOL pl011_fill(struct Uart *uart)
{
    while (uart->left != 0)
    {
        if (mmio_read32(pl011_register(uart, PL011_FR)) & PL011_FR_TXFF)
        {
            return TRUE;
        }
        mmio_write32(*uart->sending, pl011_register(uart, PL011_DR));
        uart->sending++;
        uart->left--;
    }

    return FALSE;
}

/**
 * pl011_stop() - Stop the UART.
 * @uart: the UART
 *
 * An octet on its way out is waited for, a bounded time.
 */
static void pl011_stop(struct Uart *uart)
{
    mmio_write32(0, pl011_register(uart, PL011_IMSC));
    for (ULONG poll = 0; poll < PL011_BUSY_POLLS; poll++)
    {
        if (!(mmio_read32(pl011_register(uart, PL011_FR)) & PL011_FR_BUSY))
        {
            break;
        }
    }
    mmio_write32(0, pl011_register(uart, PL011_CR));
    mmio_write32(0, pl011_register(uart, PL011_LCRH));
    mmio_write32(PL011_INT_ALL, pl011_register(uart, PL011_ICR));
    uart->left = 0;
}

/**
 * pl011_line() - Set the speed and format and start the UART.
 * @uart: the UART
 * @baud: bits per second
 * @flags: enum UartLineFlag
 *
 * The divisor is the clock over sixteen times the speed, with six bits of
 * fraction, rounded to the nearest.
 */
static void pl011_line(struct Uart *uart, ULONG baud, UWORD flags)
{
    ULONG divisor = (uart->clock * 8u / baud + 1u) / 2u;
    ULONG format = PL011_LCRH_WLEN8 | PL011_LCRH_FEN;

    if (flags & UART_LINE_EVEN_PARITY)
    {
        format |= PL011_LCRH_PEN | PL011_LCRH_EPS;
    }
    pl011_stop(uart);
    uart->flags = flags;
    mmio_write32(divisor >> PL011_DIVISOR_FRACTION_BITS, pl011_register(uart, PL011_IBRD));
    mmio_write32(divisor & PL011_DIVISOR_FRACTION_MASK, pl011_register(uart, PL011_FBRD));
    mmio_write32(format, pl011_register(uart, PL011_LCRH));
    mmio_write32(PL011_IFLS_TX_EIGHTH | PL011_IFLS_RX_HALF, pl011_register(uart, PL011_IFLS));
    mmio_write32(PL011_INT_RECEIVE, pl011_register(uart, PL011_IMSC));
    mmio_write32(pl011_control(uart), pl011_register(uart, PL011_CR));
}

/**
 * pl011_hold() - Keep the far end from sending, or let it.
 * @uart: the UART
 * @held: TRUE to keep it from sending
 */
static void pl011_hold(struct Uart *uart, BOOL held)
{
    uart->held = held;
    mmio_write32(pl011_control(uart), pl011_register(uart, PL011_CR));
}

/**
 * pl011_send() - Send a buffer.
 * @uart: the UART, with nothing being sent
 * @data: the buffer; it stays valid until it is out
 * @length: its length
 *
 * Return: TRUE when all of it went into the FIFO; else the transmit
 * interrupt carries on and UART_EVENT_SENT follows.
 */
static BOOL pl011_send(struct Uart *uart, const UBYTE *data, ULONG length)
{
    uart->sending = data;
    uart->left = length;
    if (!pl011_fill(uart))
    {
        return TRUE;
    }
    mmio_set32(pl011_register(uart, PL011_IMSC), PL011_INT_TX);

    return FALSE;
}

/**
 * pl011_drain() - Move what has arrived out of the receive FIFO.
 * @uart: the UART
 * @received: where the octets go
 * @room: how many fit there
 * @count: set to how many were stored
 *
 * A damaged octet is dropped.
 *
 * Return: UART_EVENT_OVERRUN and UART_EVENT_LINE_ERROR as they were seen.
 */
static ULONG pl011_drain(struct Uart *uart, UBYTE *received, ULONG room, ULONG *count)
{
    ULONG events = 0;
    ULONG stored = 0;

    while (stored < room && !(mmio_read32(pl011_register(uart, PL011_FR)) & PL011_FR_RXFE))
    {
        ULONG data = mmio_read32(pl011_register(uart, PL011_DR));

        if (data & PL011_DR_OVERRUN)
        {
            events |= UART_EVENT_OVERRUN;
        }
        if (data & PL011_DR_DAMAGED)
        {
            events |= UART_EVENT_LINE_ERROR;
        }
        else
        {
            received[stored++] = (UBYTE)(data & PL011_DR_OCTET);
        }
    }
    *count = stored;

    return events;
}

/**
 * pl011_service() - The interrupt's service.
 * @uart: the UART
 * @received: where received octets go
 * @room: how many fit there
 * @count: set to how many were stored
 *
 * Octets left in the FIFO for want of room keep the interrupt asserted.
 *
 * Return: enum UartEvent flags; 0 when the UART had not asked.
 */
static ULONG pl011_service(struct Uart *uart, UBYTE *received, ULONG room, ULONG *count)
{
    ULONG asserted = mmio_read32(pl011_register(uart, PL011_MIS));
    ULONG events = UART_EVENT_MINE;

    *count = 0;
    if (asserted == 0)
    {
        return 0;
    }
    if (asserted & PL011_INT_RECEIVE)
    {
        mmio_write32(asserted & (PL011_INT_TIMEOUT | PL011_INT_OVERRUN), pl011_register(uart, PL011_ICR));
        events |= pl011_drain(uart, received, room, count);
    }
    if ((asserted & PL011_INT_TX) && !pl011_fill(uart))
    {
        mmio_clear32(pl011_register(uart, PL011_IMSC), PL011_INT_TX);
        events |= UART_EVENT_SENT;
    }

    return events;
}

/**
 * pl011_idle() - Whether everything given to send() has left the line.
 * @uart: the UART
 *
 * Return: TRUE when no buffer is being sent, the FIFO is empty and no octet is on its way out.
 */
static BOOL pl011_idle(struct Uart *uart)
{
    ULONG flags = mmio_read32(pl011_register(uart, PL011_FR));

    return (BOOL)(uart->left == 0 && (flags & PL011_FR_TXFE) && !(flags & PL011_FR_BUSY));
}

const struct UartOps uartPl011 = {
    "arm,pl011", pl011_line, pl011_hold, pl011_send, pl011_service, pl011_idle, pl011_stop,
};
