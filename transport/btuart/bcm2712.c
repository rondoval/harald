/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bcm2712.c - the pin controller and the GPIO block of the BCM2712, the
 * chip of the Raspberry Pi 5, CM5 and Pi 500 (bcm2712.h).
 *
 * Pins. A pin group of the device tree, or each of its subnodes, has
 * "pins" ("gpio24", ...), "function" ("uart0", "gpio") and at most one of
 * "bias-disable", "bias-pull-up" and "bias-pull-down". The Pi's firmware
 * leaves the UART's pins as inputs pulled down, so they have to be switched.
 *
 * The chip comes in two versions, the steppings C0 (the first Raspberry
 * Pi 5 boards) and D0, whose pin controllers have the same fields in other
 * places. The tree is no help: it names C0 on D0 boards too. The chip is
 * told by the pins of its WiFi, GPIO 30 and up, which the firmware switches
 * to the SD bus: only the right layout has that function there.
 *
 * The layouts are those of the "pinctrl" tool Raspberry Pi publishes
 * (github.com/raspberrypi/utils, pinctrl/gpiochip_bcm2712.c). D0 was
 * confirmed on a CM5 Lite; C0 has not been tried on a board.
 *
 * Power. The Bluetooth chip's power line is a line of the GPIO block: banks
 * of 32 lines with a data and a direction register each. The firmware
 * leaves it an input.
 */

#include <exec/execbase.h>
#include <proto/exec.h>

#include <debug.h>
#include <devtree.h>
#include <iomem.h>
#include <strutil.h>

#include "transport/btuart/bcm2712.h"

#define PIN_PREFIX "gpio"           /* a pin's name: this and its number */
#define PIN_FIRST 24u               /* the first pin the layouts cover */
#define PIN_LAST 31u                /* and the last */
#define PIN_SD_CLOCK 30u            /* the clock of the WiFi's SD bus: its function tells the stepping */
#define PIN_UARTS 4u                /* uart0's pins: GPIO 24 (RTS), 25 (CTS), 26 (TXD), 27 (RXD) */
#define FUNCTION_BITS 4u            /* a pin's function field */
#define FUNCTION_MASK 0xFu          /* its mask */
#define PULL_BITS 2u                /* a pin's pull field */
#define PULL_MASK 0x3u              /* its mask */
#define GPIO_BANK_LINES 32u         /* lines in a bank of the GPIO block */
#define GPIO_BANK_STRIDE 0x20u      /* octets from one bank's registers to the next */
#define GPIO_DATA 0x04u             /* in a bank: the lines' levels */
#define GPIO_DIRECTION 0x08u        /* in a bank: the lines' directions, 1 for an input */

/* What a pin is switched to. */
enum Bcm2712Function : UBYTE
{
    BCM2712_FUNCTION_GPIO,    /* a plain GPIO */
    BCM2712_FUNCTION_UART0,   /* the signal uart0 has on the pin */
    BCM2712_FUNCTION_UNKNOWN, /* a function the layouts do not have for the pin */
};

/* A pin's pull resistor, as the pin controller's registers count it. */
enum Bcm2712Pull : UBYTE
{
    BCM2712_PULL_NONE = 0,    /* none */
    BCM2712_PULL_DOWN = 1,    /* to ground */
    BCM2712_PULL_UP = 2,      /* to the supply */
    BCM2712_PULL_KEEP = 0xFF, /* the tree names none: left as it is */
};

/* Where a stepping has the fields of GPIO 24 to 31. */
struct Bcm2712Layout
{
    ULONG functionRegister; /* the register with their functions, GPIO 24's in the lowest bits */
    ULONG pullRegister;     /* the register with their pull resistors */
    UBYTE pullShift;        /* where GPIO 24's pull field starts in it */
    UBYTE sdClock;          /* the function that makes GPIO 30 the SD bus's clock */
    UBYTE uart0[PIN_UARTS]; /* the function that gives each of GPIO 24 to 27 its uart0 signal */
};

static const struct Bcm2712Layout layouts[] = {
    {0x0C, 0x24, 2, 4, {3, 4, 4, 4}},  /* C0 */
    {0x08, 0x14, 12, 1, {4, 4, 4, 4}}, /* D0 */
};

/**
 * bcm2712_layout() - Tell which stepping the chip is.
 * @registers: the pin controller
 *
 * Return: its layout; NULL when not exactly one layout has the SD bus on GPIO 30.
 */
static const struct Bcm2712Layout *bcm2712_layout(const UBYTE *registers)
{
    const struct Bcm2712Layout *found = NULL;
    ULONG matches = 0;

    for (ULONG index = 0; index < sizeof(layouts) / sizeof(layouts[0]); index++)
    {
        ULONG functions = mmio_read32(registers + layouts[index].functionRegister);

        if (((functions >> ((PIN_SD_CLOCK - PIN_FIRST) * FUNCTION_BITS)) & FUNCTION_MASK) == layouts[index].sdClock)
        {
            found = &layouts[index];
            matches++;
        }
    }

    return matches == 1 ? found : NULL;
}

/**
 * bcm2712_pin_number() - Read a pin's number from its name.
 * @name: "gpio" and the number
 *
 * Return: the number; 0 for a pin the layouts do not cover.
 */
static ULONG bcm2712_pin_number(const char *name)
{
    if (strncmp(name, PIN_PREFIX, sizeof(PIN_PREFIX) - 1u) != 0)
    {
        return 0;
    }

    ULONG number = (ULONG)atoi(name + sizeof(PIN_PREFIX) - 1u);

    return number >= PIN_FIRST && number <= PIN_LAST ? number : 0;
}

/**
 * bcm2712_function() - Read what a pin is switched to.
 * @pin: the pin
 * @name: the function, as the tree names it
 *
 * Return: an enum Bcm2712Function.
 */
static UBYTE bcm2712_function(ULONG pin, const char *name)
{
    if (strcmp(name, "gpio") == 0)
    {
        return BCM2712_FUNCTION_GPIO;
    }

    return strcmp(name, "uart0") == 0 && pin < PIN_FIRST + PIN_UARTS ? BCM2712_FUNCTION_UART0
                                                                     : BCM2712_FUNCTION_UNKNOWN;
}

/**
 * bcm2712_pull() - Read the pull resistor a node asks for.
 * @DeviceTreeBase: devicetree.resource
 * @key: the node
 *
 * Return: an enum Bcm2712Pull.
 */
static UBYTE bcm2712_pull(APTR DeviceTreeBase, APTR key)
{
    if (DT_FindProperty(key, (CONST_STRPTR) "bias-pull-up") != NULL)
    {
        return BCM2712_PULL_UP;
    }
    if (DT_FindProperty(key, (CONST_STRPTR) "bias-pull-down") != NULL)
    {
        return BCM2712_PULL_DOWN;
    }

    return DT_FindProperty(key, (CONST_STRPTR) "bias-disable") != NULL ? BCM2712_PULL_NONE : BCM2712_PULL_KEEP;
}

/**
 * bcm2712_text() - A property of a node that holds text.
 * @DeviceTreeBase: devicetree.resource
 * @key: the node
 * @name: the property
 * @length: set to its length with the zeros that end its strings
 *
 * Return: the text; NULL when the property is missing, empty or not ended by a zero.
 */
static const char *bcm2712_text(APTR DeviceTreeBase, APTR key, const char *name, ULONG *length)
{
    APTR property = DT_FindProperty(key, (CONST_STRPTR)name);
    const char *text = property != NULL ? DT_GetPropValue(property) : NULL;

    *length = property != NULL ? DT_GetPropLen(property) : 0;

    return text != NULL && *length != 0 && text[*length - 1u] == '\0' ? text : NULL;
}

/**
 * bcm2712_pin_node() - Take the pins of one node.
 * @DeviceTreeBase: devicetree.resource
 * @controller: the pin controller's node
 * @key: the node: a pin group, or one of its subnodes
 * @board: where they go
 *
 * "pins" holds one string a pin; they share the function and the pull
 * resistor. A pin or a function the layouts do not have is left as it is.
 *
 * Return: FALSE when a driver may not take the pin controller or one of the pins.
 */
static BOOL bcm2712_pin_node(APTR DeviceTreeBase, APTR controller, APTR key, struct Board *board)
{
    ULONG length;
    ULONG functionLength;
    const char *names = bcm2712_text(DeviceTreeBase, key, "pins", &length);
    const char *function = bcm2712_text(DeviceTreeBase, key, "function", &functionLength);
    UBYTE pull = bcm2712_pull(DeviceTreeBase, key);

    for (ULONG at = 0; names != NULL && function != NULL && at < length; at += strlen(names + at) + 1u)
    {
        ULONG number = bcm2712_pin_number(names + at);
        UBYTE value = bcm2712_function(number, function);

        if (number == 0 || value == BCM2712_FUNCTION_UNKNOWN)
        {
            Kprintf("[btuart] pin %s (%s) is left as it is\n", names + at, function);
        }
        else if (!board_take_pin(DeviceTreeBase, controller, (struct BoardPin){(UBYTE)number, value, pull}, board))
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * bcm2712_pin_group() - Take the pins of one pin group.
 * @DeviceTreeBase: devicetree.resource
 * @group: the group's node, below the pin controller
 * @board: where they go
 *
 * Return: FALSE when a driver may not take the pin controller or one of the pins.
 */
BOOL bcm2712_pin_group(APTR DeviceTreeBase, APTR group, struct Board *board)
{
    APTR controller = DT_GetParent(group);
    BOOL usable = bcm2712_pin_node(DeviceTreeBase, controller, group, board);

    for (APTR child = DT_GetChild(group, NULL); usable && child != NULL; child = DT_GetChild(group, child))
    {
        usable = bcm2712_pin_node(DeviceTreeBase, controller, child, board);
    }

    return usable;
}

/**
 * bcm2712_set_pins() - Switch the board's pins, each one's pull resistor first.
 * @board: the board
 *
 * Interrupts are disabled by the caller: the registers hold other drivers'
 * pins too.
 *
 * Return: FALSE, nothing switched, when the chip's stepping cannot be told.
 */
BOOL bcm2712_set_pins(const struct Board *board)
{
    UBYTE *registers = board->gpioRegisters;
    const struct Bcm2712Layout *layout = bcm2712_layout(registers);

    for (ULONG index = 0; layout != NULL && index < board->pinCount; index++)
    {
        const struct BoardPin *pin = &board->pins[index];
        ULONG place = pin->number - PIN_FIRST;
        ULONG pullBit = layout->pullShift + place * PULL_BITS;
        ULONG functionBit = place * FUNCTION_BITS;
        ULONG function = pin->function == BCM2712_FUNCTION_UART0 ? layout->uart0[place] : 0;

        if (pin->pull != BCM2712_PULL_KEEP)
        {
            mmio_update32((volatile __le32 *)(registers + layout->pullRegister), PULL_MASK << pullBit,
                          (ULONG)pin->pull << pullBit);
        }
        mmio_update32((volatile __le32 *)(registers + layout->functionRegister), FUNCTION_MASK << functionBit,
                      function << functionBit);
    }

    return (BOOL)(layout != NULL);
}

/**
 * bcm2712_power() - Drive the power line of the GPIO block.
 * @board: the board, its power line one of the block's
 * @on: TRUE to switch the controller on
 *
 * The level is set first and the line made an output then, so that it never
 * drives an old level. The other lines of the two registers are other
 * drivers', so nobody may come between reading and writing them.
 */
void bcm2712_power(const struct Board *board, BOOL on)
{
    struct ExecBase *SysBase = board->sysBase;
    UBYTE *bank = (UBYTE *)board->powerRegisters + board->powerLine / GPIO_BANK_LINES * GPIO_BANK_STRIDE;
    ULONG mask = 1u << (board->powerLine % GPIO_BANK_LINES);

    Disable();
    mmio_update32((volatile __le32 *)(bank + GPIO_DATA), mask, on != board->powerActiveLow ? mask : 0);
    mmio_clear32((volatile __le32 *)(bank + GPIO_DIRECTION), mask);
    Enable();
}
