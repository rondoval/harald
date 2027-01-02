/* SPDX-License-Identifier: MPL-2.0 */
/*
 * board.h - what the board says about its wireless controller: which UART
 * it is on, how fast the line may run, the address the platform has for
 * it, and how its power is switched. Everything is read from the device
 * tree the firmware hands over; nothing is configured. Where the tree points
 * to the firmware (the Pi 4 and CM4), mailbox.resource asks it.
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

#define BOARD_PINS_MAX 8u /* the pins a board may name: the UART's four, and the power line on a Pi 5 */

/* One pin, as the device tree gives it. */
struct BoardPin
{
    UBYTE number;   /* the pin */
    UBYTE function; /* what the pin is switched to, as the pin controller's kind counts it */
    UBYTE pull;     /* its pull resistor, as the pin controller's kind counts it */
};

struct BoardPinController;

/* The board. */
struct Board
{
    const struct UartOps *uartOps;                    /* the kind of UART the controller is on */
    APTR                  uartRegisters;              /* where the 68k side reaches its registers */
    ULONG                 uartClock;                  /* the clock its speed is divided from, in Hz */
    struct dt_interrupt   interrupt;                  /* its interrupt, as the device tree names it */
    ULONG                 maxBaud;                    /* the fastest line speed the board takes */
    struct clock          clock;                      /* what the waits of the pins' setup are timed with */
    APTR                  pinRegisters;               /* the pin controller, for the UART's pins */
    const struct BoardPinController *pinController;   /* its kind */
    struct BoardPin       pins[BOARD_PINS_MAX];       /* the UART's pins */
    ULONG                 pinCount;                   /* how many the device tree named */
    APTR                  mailboxBase;                /* mailbox.resource; NULL without it */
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

/* One kind of pin controller. */
struct BoardPinController
{
    const char *compatible; /* the device-tree "compatible" string it has */

    /* Take the pins of a pin group with board_take_pin(). FALSE: a driver may not take one of them. */
    BOOL (*group)(APTR DeviceTreeBase, APTR group, struct Board *board);

    /* Switch the board's pins, with interrupts disabled. FALSE, nothing
     * switched: its registers are not as the device knows them. */
    BOOL (*set)(const struct Board *board);
};

extern const struct BoardPinController pinsBcm2711;   /* Raspberry Pi 4, CM4 */
extern const struct BoardPinController pinsBcm2835;   /* Raspberry Pi 3 and older */
extern const struct BoardPinController pinsBcm2712C0; /* Raspberry Pi 5, CM5 */
extern const struct BoardPinController pinsBcm2712D0; /* the same, in a tree that names the chip's stepping D0 */

BOOL board_find(struct ExecBase *SysBase, struct Board *board);
BOOL board_take_pin(APTR DeviceTreeBase, APTR controller, struct BoardPin pin, struct Board *board);
BOOL board_set_pins(struct ExecBase *SysBase, const struct Board *board);
void board_power(struct ExecBase *SysBase, const struct Board *board, BOOL on);

#endif /* BTUART_BOARD_H */
