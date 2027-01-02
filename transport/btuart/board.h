/* SPDX-License-Identifier: MPL-2.0 */
/*
 * board.h - what the board says about its Bluetooth controller: which UART
 * it is on, how fast the line may run, the address the platform has for
 * it, and how its power is switched. Everything is read from the device
 * tree the firmware hands over; nothing is configured. mailbox.resource is
 * opened only where the tree points to the firmware (the Pi 4 and CM4).
 */

#ifndef BTUART_BOARD_H
#define BTUART_BOARD_H

#include <exec/types.h>

#include <devices/hcitransport.h>
#include <devtree.h>
#include <timing.h>

#include "transport/btuart/h4.h"
#include "transport/btuart/uart.h"

struct ExecBase;

/* How the controller's power line is driven. */
enum BoardPower : UBYTE
{
    BOARD_POWER_NONE,    /* the board has no power line we can drive */
    BOARD_POWER_MAILBOX, /* a line of the firmware's GPIO expander, through mailbox.resource */
    BOARD_POWER_GPIO,    /* a line of the BCM2712's GPIO block, driven directly */
};

#define BOARD_PINS_MAX 8u /* the UART's signals a board may name: four are used */

/* One of the UART's signals, as the device tree gives it. */
struct BoardPin
{
    UBYTE number;   /* the pin */
    UBYTE function; /* what the pin is switched to, as the pin controller's kind counts it */
    UBYTE pull;     /* its pull resistor, as the pin controller's kind counts it */
};

struct BoardPinController; /* a kind of pin controller; board.c knows them */

/* The board. */
struct Board
{
    struct ExecBase      *sysBase;                    /* exec.library */
    const struct UartOps *uartOps;                    /* the kind of UART the controller is on */
    APTR                  uartRegisters;              /* where the 68k side reaches its registers */
    ULONG                 uartClock;                  /* the clock its speed is divided from, in Hz */
    struct dt_interrupt   interrupt;                  /* its interrupt, as the device tree names it */
    ULONG                 maxBaud;                    /* the fastest line speed the board takes */
    struct clock          clock;                      /* what the waits of the pins' setup are timed with */
    APTR                  gpioRegisters;              /* the pin controller, for the UART's pins */
    const struct BoardPinController *pinController;   /* its kind */
    struct BoardPin       pins[BOARD_PINS_MAX];       /* the UART's signals */
    ULONG                 pinCount;                   /* how many the device tree named */
    APTR                  mailboxBase;                /* mailbox.resource; NULL where the tree needs none */
    APTR                  powerRegisters;             /* the GPIO block of the power line (BOARD_POWER_GPIO) */
    const struct H4Extra *extras;                     /* the chip's own packet types */
    ULONG                 extraCount;                 /* how many */
    ULONG                 powerLine;                  /* the power line's number, as its driver counts */
    UBYTE                 power;                      /* enum BoardPower */
    BOOL                  powerActiveLow;             /* the line is low while the controller is on */
    BOOL                  addressValid;               /* address holds the platform's address */
    UBYTE                 address[HCIT_ADDRESS_SIZE]; /* least significant octet first */
    char                  chip[HCIT_NAME_SIZE];       /* the chip, as the device tree names it */
};

BOOL board_find(struct ExecBase *SysBase, struct Board *board);
BOOL board_take_pin(APTR DeviceTreeBase, APTR controller, struct BoardPin pin, struct Board *board);
BOOL board_pins(const struct Board *board);
void board_power(const struct Board *board, BOOL on);

#endif /* BTUART_BOARD_H */
