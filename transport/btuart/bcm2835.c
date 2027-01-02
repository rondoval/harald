/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bcm2835.c - the pin controller of the Raspberry Pi 4 and CM4 (BCM2711)
 * and the older one it comes from (BCM2835, up to the Raspberry Pi 3).
 *
 * A pin group of the device tree names its pins, what they are switched to
 * and their pull resistors: "brcm,pins", "brcm,function" and "brcm,pull".
 * The two chips differ in the registers of the pull resistors alone.
 */

#include <bcm_gpio.h>
#include <byteorder.h>
#include <devtree.h>

#include "transport/btuart/board.h"

#define FUNCTION_MAX 7u /* the highest value of a pin's function field */
#define PIN_MAX 57u     /* the highest pin of the pin controller */

/* A pin's pull resistor, as "brcm,pull" counts. */
enum TreePull : ULONG
{
    TREE_PULL_OFF = 0,  /* none */
    TREE_PULL_DOWN = 1, /* to ground */
    TREE_PULL_UP = 2,   /* to the supply */
};

/**
 * bcm2835_cells() - A property of a node as cells.
 * @DeviceTreeBase: devicetree.resource
 * @key: the node
 * @name: the property
 * @count: set to how many cells it holds; 0 when it is missing or not made of cells
 *
 * Return: the cells, big-endian.
 */
static const __be32 *bcm2835_cells(APTR DeviceTreeBase, APTR key, const char *name, ULONG *count)
{
    APTR property = DT_FindProperty(key, (CONST_STRPTR)name);
    ULONG length = property != NULL ? DT_GetPropLen(property) : 0;

    *count = length % sizeof(__be32) == 0 ? length / sizeof(__be32) : 0;

    return *count != 0 ? DT_GetPropValue(property) : NULL;
}

/**
 * bcm2835_pull() - A pull resistor as bcm_gpio.h counts it.
 * @pull: as "brcm,pull" counts it
 *
 * Return: the tGpioPull value.
 */
static UBYTE bcm2835_pull(ULONG pull)
{
    if (pull == TREE_PULL_UP)
    {
        return GPIO_PULL_UP;
    }

    return pull == TREE_PULL_DOWN ? GPIO_PULL_DOWN : GPIO_PULL_OFF;
}

/**
 * bcm2835_cell_for() - The value a pin group's property holds for one of its pins.
 * @cells: the property's cells
 * @count: how many it holds
 * @index: which pin of the group
 * @missing: what an empty property stands for
 *
 * Return: the pin's own cell; the first cell, which then stands for every pin, when there is none.
 */
static ULONG bcm2835_cell_for(const __be32 *cells, ULONG count, ULONG index, ULONG missing)
{
    if (count == 0)
    {
        return missing;
    }

    return be32(cells[index < count ? index : 0]);
}

/**
 * bcm2835_pin_group() - Take the pins of one pin group.
 * @DeviceTreeBase: devicetree.resource
 * @group: the group's node
 * @board: where they go
 *
 * "brcm,pins" lists the pins; "brcm,function" and "brcm,pull" hold either
 * one value for all of them or one for each. A group without pins (the
 * Raspberry Pi's tree has a placeholder that holds a text) adds nothing,
 * nor does one of a pin controller the device does not know.
 *
 * Return: FALSE when a driver may not take the pin controller or one of the pins.
 */
static BOOL bcm2835_pin_group(APTR DeviceTreeBase, APTR group, struct Board *board)
{
    ULONG pinCount;
    ULONG functionCount;
    ULONG pullCount;
    const __be32 *pins = bcm2835_cells(DeviceTreeBase, group, "brcm,pins", &pinCount);
    const __be32 *functions = bcm2835_cells(DeviceTreeBase, group, "brcm,function", &functionCount);
    const __be32 *pulls = bcm2835_cells(DeviceTreeBase, group, "brcm,pull", &pullCount);

    for (ULONG index = 0; index < pinCount; index++)
    {
        ULONG number = be32(pins[index]);
        ULONG function = bcm2835_cell_for(functions, functionCount, index, FUNCTION_MAX + 1u);
        UBYTE pull = bcm2835_pull(bcm2835_cell_for(pulls, pullCount, index, TREE_PULL_OFF));

        if (number <= PIN_MAX && function <= FUNCTION_MAX &&
            !board_take_pin(DeviceTreeBase, DT_GetParent(group),
                            (struct BoardPin){(UBYTE)number, (UBYTE)function, pull}, board))
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * bcm2835_set_pins() - Switch the board's pins.
 * @board: the board
 *
 * On a BCM2835 it waits a few microseconds a pin.
 *
 * Return: TRUE.
 */
static BOOL bcm2835_set_pins(const struct Board *board)
{
    for (ULONG index = 0; index < board->pinCount; index++)
    {
        const struct BoardPin *pin = &board->pins[index];

        gpioSetAlternate(board->pinRegisters, pin->number, (tGpioAlternativeFunction)pin->function);
        if (board->pinController == &pinsBcm2835)
        {
            gpioSetPullBcm2835(&board->clock, board->pinRegisters, pin->number, (tGpioPull)pin->pull);
        }
        else
        {
            gpioSetPull(board->pinRegisters, pin->number, (tGpioPull)pin->pull);
        }
    }

    return TRUE;
}

const struct BoardPinController pinsBcm2711 = {"brcm,bcm2711-gpio", bcm2835_pin_group, bcm2835_set_pins};
const struct BoardPinController pinsBcm2835 = {"brcm,bcm2835-gpio", bcm2835_pin_group, bcm2835_set_pins};
