/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bcm2712.c - the BCM2712 boards (Raspberry Pi 5, CM5, Pi 500): what the
 * device needs of them beyond what board.c reads for the Pi 4. Everything
 * comes from the device tree; mailbox.resource is not used on this
 * generation.
 *
 * Registers. The SoC's peripherals sit above 4 GiB: the "ranges" of the
 * bus they are on maps them to CPU addresses such as 0x10_7D50C000, which
 * the 68k side cannot reach as they are. Emu68 maps windows of them into
 * the 68k's space and lists them in /emu68/bcm2712-mmio, one property per
 * window: <CPU address high, CPU address low, 68k address, size>. A node's
 * registers are its "reg" through its bus's "ranges", then through the
 * window that covers the result.
 *
 * Pins. The pin controller's pin groups use the generic pin configuration:
 * a group, or each of its subnodes, has "pins" ("gpio24"), "function"
 * ("uart0", "gpio") and at most one of "bias-disable", "bias-pull-up",
 * "bias-pull-down". The registers differ between the chip's C0 and D0
 * steppings, and a tree may name C0 on D0 silicon: the stepping is told by
 * the function the SDIO pins 30 and 31 are switched to, which the firmware
 * sets up. The tables below cover GPIO 24 to 31; they come from the C0 and
 * D0 pin tables of Linux's pin controller driver (pinctrl-bcm2712.c, not
 * Bluetooth code). The D0 layout and its uart0 function are measured on a
 * CM5 Lite; C0 is not measured (docs/cm5-study.md, 5.3). The registers are
 * little-endian. The firmware leaves the UART's pins as plain GPIOs pulled
 * down [measured]: they must be switched.
 *
 * Power. The controller's power line is a line of the "brcm,brcmstb-gpio"
 * block: banks of 32 lines, 0x20 apart, each with its output enable, data
 * and direction registers. The firmware leaves it an input [measured].
 */

#include <exec/types.h>

#include <byteorder.h>
#include <debug.h>
#include <devtree.h>
#include <iomem.h>
#include <strutil.h>

#include "transport/btuart/bcm2712.h"

#define BCM2712_WINDOWS "/emu68/bcm2712-mmio" /* Emu68's windows */
#define BCM2712_WINDOW_CELLS 4u               /* a window: CPU high, CPU low, 68k address, size */
#define BCM2712_NUMBER_CELLS_MAX 2u           /* the most cells a number CDT_ReadCells() reads may have */
#define BCM2712_ADDRESS_CELLS 2u              /* "#address-cells" when a node has none */
#define BCM2712_SIZE_CELLS 1u                 /* "#size-cells" when a node has none */
#define BCM2712_PIN_PREFIX "gpio"             /* a pin's name: the prefix and its number */
#define BCM2712_PIN_FIRST 24u                 /* the first pin the tables cover */
#define BCM2712_PIN_LAST 31u                  /* and the last */
#define BCM2712_PIN_SDIO 30u                  /* a pin whose function tells the stepping */
#define BCM2712_UART_PINS 4u                  /* uart0's pins: GPIO 24 (RTS) to 27 (RXD) */
#define BCM2712_FUNCTION_BITS 4u              /* bits of a pin's function field */
#define BCM2712_FUNCTION_MASK 0xFu            /* and their mask */
#define BCM2712_PULL_BITS 2u                  /* bits of a pin's pull field */
#define BCM2712_PULL_MASK 0x3u                /* and their mask */
#define BCM2712_GPIO_BANK_LINES 32u           /* lines in a bank of the GPIO block */
#define BCM2712_GPIO_BANK_STRIDE 0x20u        /* octets from one bank's registers to the next */
#define BCM2712_GPIO_DATA 0x04u               /* in a bank: the lines' levels */
#define BCM2712_GPIO_DIRECTION 0x08u          /* and their direction, 1 for an input */
#define BCM2712_GPIO_ACTIVE_LOW 1u            /* in a GPIO's flags cell: asserted is low */

/* The steppings of the chip, by their pin controller's registers. */
enum Bcm2712Stepping : UBYTE
{
    BCM2712_STEPPING_UNKNOWN = 0, /* not told yet, or not to be told */
    BCM2712_STEPPING_C0 = 1,      /* the first */
    BCM2712_STEPPING_D0 = 2,      /* the later one, as on the CM5 Lite measured */
};

/* A pin's pull resistor, as the pin controller's registers count it. */
enum Bcm2712Pull : UBYTE
{
    BCM2712_PULL_NONE = 0,    /* none */
    BCM2712_PULL_DOWN = 1,    /* to ground */
    BCM2712_PULL_UP = 2,      /* to the supply */
    BCM2712_PULL_KEEP = 0xFF, /* the tree names none: left as it is */
};

/* Functions a pin can be switched to, as the registers count them. */
enum Bcm2712Function : UBYTE
{
    BCM2712_FUNCTION_GPIO = 0,       /* a plain GPIO */
    BCM2712_FUNCTION_NONE = 0xFF,    /* a function the tables do not know for the pin */
};

/* One stepping's registers for GPIO 24 to 31. */
struct Bcm2712Layout
{
    ULONG functionRegister;           /* the register of their function fields */
    ULONG pullRegister;               /* the register of their pull fields */
    UBYTE pullShift;                  /* the bit GPIO 24's pull field starts at */
    UBYTE sdioFunction;               /* the function the firmware gives the SDIO pins */
    UBYTE uart0[BCM2712_UART_PINS];   /* uart0's function on GPIO 24 to 27 */
};

/* The layouts, by enum Bcm2712Stepping less one. */
static const struct Bcm2712Layout layouts[] = {
    {0x0C, 0x24, 2, 4, {3, 4, 4, 4}},  /* C0: from the driver's tables, not measured */
    {0x08, 0x14, 12, 1, {4, 4, 4, 4}}, /* D0: measured on a CM5 Lite */
};

#define BCM2712_LAYOUTS (sizeof(layouts) / sizeof(layouts[0]))

/**
 * bcm2712_cells() - The number of cells a bus gives its children's numbers.
 * @DeviceTreeBase: devicetree.resource
 * @bus: the bus's node
 * @name: "#address-cells" or "#size-cells"
 * @missing: what a missing property stands for
 *
 * Return: the count; 0 for one larger than the device can read.
 */
static ULONG bcm2712_cells(APTR DeviceTreeBase, APTR bus, const char *name, ULONG missing)
{
    ULONG cells = CDT_GetPropULONG(DeviceTreeBase, bus, name, missing);

    return cells <= BCM2712_NUMBER_CELLS_MAX ? cells : 0;
}

/* How many cells each number of a record of "ranges" has. */
struct Bcm2712RangeCells
{
    ULONG child;  /* the address on the bus: the bus's "#address-cells" */
    ULONG parent; /* the address on its parent: the parent's "#address-cells" */
    ULONG size;   /* the size: the bus's "#size-cells" */
};

/**
 * bcm2712_range_cells() - Read how many cells a bus's "ranges" records have.
 * @DeviceTreeBase: devicetree.resource
 * @bus: the bus's node
 * @cells: where the counts go
 *
 * Return: the cells of a whole record; 0 when a count is one the device cannot read.
 */
static ULONG bcm2712_range_cells(APTR DeviceTreeBase, APTR bus, struct Bcm2712RangeCells *cells)
{
    cells->child = bcm2712_cells(DeviceTreeBase, bus, "#address-cells", BCM2712_ADDRESS_CELLS);
    cells->parent = bcm2712_cells(DeviceTreeBase, DT_GetParent(bus), "#address-cells", BCM2712_ADDRESS_CELLS);
    cells->size = bcm2712_cells(DeviceTreeBase, bus, "#size-cells", BCM2712_SIZE_CELLS);
    if (cells->child == 0 || cells->parent == 0 || cells->size == 0)
    {
        return 0;
    }

    return cells->child + cells->parent + cells->size;
}

/**
 * bcm2712_through_ranges() - An address on a bus as its parent sees it.
 * @DeviceTreeBase: devicetree.resource
 * @bus: the bus's node
 * @address: the address on the bus
 * @parent: set to the address on the bus's parent
 *
 * An empty "ranges" maps one to one.
 *
 * Return: FALSE when no record of "ranges" covers the address.
 */
static BOOL bcm2712_through_ranges(APTR DeviceTreeBase, APTR bus, u64 address, u64 *parent)
{
    APTR property = DT_FindProperty(bus, (CONST_STRPTR) "ranges");
    ULONG length = property != NULL ? DT_GetPropLen(property) : 0;
    struct Bcm2712RangeCells sizes;
    ULONG record = bcm2712_range_cells(DeviceTreeBase, bus, &sizes);
    ULONG count = record != 0 ? length / sizeof(__be32) / record : 0;
    const __be32 *cells = count != 0 ? DT_GetPropValue(property) : NULL;

    *parent = address;
    if (property != NULL && length == 0)
    {
        return TRUE;
    }
    for (ULONG index = 0; index < count; index++, cells += record)
    {
        u64 child = CDT_ReadCells(cells, sizes.child);
        u64 size = CDT_ReadCells(cells + sizes.child + sizes.parent, sizes.size);

        if (address >= child && address - child < size)
        {
            *parent = CDT_ReadCells(cells + sizes.child, sizes.parent) + (address - child);
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * bcm2712_window() - Where the 68k side reaches a CPU address.
 * @DeviceTreeBase: devicetree.resource
 * @cpu: the CPU address
 *
 * Return: the address in the window of /emu68/bcm2712-mmio that covers it; NULL when none does.
 */
static APTR bcm2712_window(APTR DeviceTreeBase, u64 cpu)
{
    APTR windows = DT_OpenKey((CONST_STRPTR)BCM2712_WINDOWS);
    APTR found = NULL;

    for (APTR property = DT_GetProperty(windows, NULL); property != NULL && found == NULL;
         property = DT_GetProperty(windows, property))
    {
        const __be32 *cells = DT_GetPropValue(property);
        u64 base = CDT_ReadCells(cells, BCM2712_NUMBER_CELLS_MAX);

        if (DT_GetPropLen(property) == BCM2712_WINDOW_CELLS * sizeof(__be32) && cpu >= base &&
            cpu - base < be32(cells[3]))
        {
            found = (APTR)(be32(cells[2]) + (ULONG)(cpu - base));
        }
    }
    DT_CloseKey(windows);

    return found;
}

/**
 * bcm2712_address() - Where the 68k side reaches a node's registers through Emu68's windows.
 * @DeviceTreeBase: devicetree.resource
 * @key: the node
 * @index: which record of its "reg"
 *
 * The node's "reg" goes through its bus's "ranges" to a CPU address, then
 * through the window that covers it. For the registers CDT_GetRegAddress()
 * cannot reach, since the bus maps them above 4 GiB.
 *
 * Return: the address; NULL when the node has no such record or no window covers it.
 */
APTR bcm2712_address(APTR DeviceTreeBase, APTR key, ULONG index)
{
    APTR bus = DT_GetParent(key);
    APTR property = DT_FindProperty(key, (CONST_STRPTR) "reg");
    ULONG addressCells = bcm2712_cells(DeviceTreeBase, bus, "#address-cells", BCM2712_ADDRESS_CELLS);
    ULONG record = addressCells + bcm2712_cells(DeviceTreeBase, bus, "#size-cells", BCM2712_SIZE_CELLS);
    u64 cpu;

    if (property == NULL || addressCells == 0 || DT_GetPropLen(property) < (index + 1u) * record * sizeof(__be32))
    {
        return NULL;
    }
    if (!bcm2712_through_ranges(DeviceTreeBase, bus, CDT_ReadCells((const __be32 *)DT_GetPropValue(property) +
                                                                       index * record, addressCells), &cpu))
    {
        return NULL;
    }

    return bcm2712_window(DeviceTreeBase, cpu);
}

/**
 * bcm2712_field() - Read a pin's field of a stepping's register.
 * @registers: the pin controller
 * @offset: the register
 * @bit: where the field starts
 * @mask: its mask, unshifted
 *
 * Return: the field.
 */
static ULONG bcm2712_field(APTR registers, ULONG offset, ULONG bit, ULONG mask)
{
    return (mmio_read32((UBYTE *)registers + offset) >> bit) & mask;
}

/**
 * bcm2712_stepping() - Tell the stepping from the function of an SDIO pin.
 * @registers: the pin controller
 *
 * Exactly one layout must read the SDIO function there.
 *
 * Return: an enum Bcm2712Stepping; BCM2712_STEPPING_UNKNOWN when none or both do.
 */
static UBYTE bcm2712_stepping(APTR registers)
{
    ULONG bit = (BCM2712_PIN_SDIO - BCM2712_PIN_FIRST) * BCM2712_FUNCTION_BITS;
    UBYTE found = BCM2712_STEPPING_UNKNOWN;
    ULONG matches = 0;

    for (ULONG index = 0; index < BCM2712_LAYOUTS; index++)
    {
        if (bcm2712_field(registers, layouts[index].functionRegister, bit, BCM2712_FUNCTION_MASK) ==
            layouts[index].sdioFunction)
        {
            found = (UBYTE)(index + 1u);
            matches++;
        }
    }

    return matches == 1 ? found : BCM2712_STEPPING_UNKNOWN;
}

/**
 * bcm2712_pin_number() - Read a pin's number from its name.
 * @name: "gpio" and the number
 *
 * Return: the number; 0 for a name that is not one the tables cover.
 */
static ULONG bcm2712_pin_number(const char *name)
{
    ULONG number = 0;

    if (strncmp(name, BCM2712_PIN_PREFIX, sizeof(BCM2712_PIN_PREFIX) - 1u) != 0)
    {
        return 0;
    }
    number = (ULONG)atoi(name + sizeof(BCM2712_PIN_PREFIX) - 1u);

    return number >= BCM2712_PIN_FIRST && number <= BCM2712_PIN_LAST ? number : 0;
}

/**
 * bcm2712_function() - A function's value for a pin.
 * @layout: the stepping's layout
 * @pin: the pin
 * @name: the function, as the tree names it
 *
 * Return: the value; BCM2712_FUNCTION_NONE for one the tables do not know.
 */
static UBYTE bcm2712_function(const struct Bcm2712Layout *layout, ULONG pin, const char *name)
{
    if (strcmp(name, "gpio") == 0)
    {
        return BCM2712_FUNCTION_GPIO;
    }
    if (strcmp(name, "uart0") == 0 && pin - BCM2712_PIN_FIRST < BCM2712_UART_PINS)
    {
        return layout->uart0[pin - BCM2712_PIN_FIRST];
    }

    return BCM2712_FUNCTION_NONE;
}

/**
 * bcm2712_pull() - The pull resistor a configuration node asks for.
 * @DeviceTreeBase: devicetree.resource
 * @key: the node
 *
 * Return: an enum Bcm2712Pull; BCM2712_PULL_KEEP when it names none.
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
 * @length: set to its length, its terminating zeros included
 *
 * Return: the text; NULL when the property is missing, empty or not terminated.
 */
static const char *bcm2712_text(APTR DeviceTreeBase, APTR key, const char *name, ULONG *length)
{
    APTR property = DT_FindProperty(key, (CONST_STRPTR)name);
    const char *text = property != NULL ? DT_GetPropValue(property) : NULL;

    *length = property != NULL ? DT_GetPropLen(property) : 0;

    return text != NULL && *length != 0 && text[*length - 1u] == '\0' ? text : NULL;
}

/**
 * bcm2712_pin_config() - Take the pins of one configuration node.
 * @DeviceTreeBase: devicetree.resource
 * @key: the node: a pin group, or one of its subnodes
 * @board: where they go; its stepping is known
 *
 * "pins" may list several pins, one string each; they share "function"
 * and the pull resistor. A pin the tables do not cover, or a function they
 * do not know for it, is left as it is.
 */
static void bcm2712_pin_config(APTR DeviceTreeBase, APTR key, struct Board *board)
{
    const struct Bcm2712Layout *layout = &layouts[board->pinLayout - 1u];
    ULONG namesLength;
    ULONG functionLength;
    const char *names = bcm2712_text(DeviceTreeBase, key, "pins", &namesLength);
    const char *function = bcm2712_text(DeviceTreeBase, key, "function", &functionLength);
    UBYTE pull = bcm2712_pull(DeviceTreeBase, key);

    for (ULONG at = 0; names != NULL && function != NULL && at < namesLength; at += strlen(names + at) + 1u)
    {
        ULONG number = bcm2712_pin_number(names + at);
        UBYTE value = number != 0 ? bcm2712_function(layout, number, function) : BCM2712_FUNCTION_NONE;

        if (value == BCM2712_FUNCTION_NONE || board->pinCount >= BOARD_PINS_MAX)
        {
            Kprintf("[btuart] pin %s (%s) is left as it is\n", names + at, function);
            continue;
        }
        board->pins[board->pinCount++] = (struct BoardPin){(UBYTE)number, value, pull};
    }
}

/**
 * bcm2712_pin_group() - Take the pins of one pin group.
 * @DeviceTreeBase: devicetree.resource
 * @group: the group's node, below the pin controller
 * @board: where they go; the controller's registers are in it
 *
 * The first group tells the stepping; a stepping that cannot be told
 * leaves every pin as the firmware set it up.
 *
 * Return: TRUE.
 */
BOOL bcm2712_pin_group(APTR DeviceTreeBase, APTR group, struct Board *board)
{
    if (board->pinLayout == BCM2712_STEPPING_UNKNOWN)
    {
        board->pinLayout = bcm2712_stepping(board->gpioRegisters);
        Kprintf("[btuart] BCM2712 pin controller, stepping %s\n",
                board->pinLayout == BCM2712_STEPPING_D0   ? "D0"
                : board->pinLayout == BCM2712_STEPPING_C0 ? "C0 (its tables are not measured)"
                                                          : "unknown: the pins are left as they are");
    }
    if (board->pinLayout == BCM2712_STEPPING_UNKNOWN)
    {
        return TRUE;
    }
    bcm2712_pin_config(DeviceTreeBase, group, board);
    for (APTR child = DT_GetChild(group, NULL); child != NULL; child = DT_GetChild(group, child))
    {
        bcm2712_pin_config(DeviceTreeBase, child, board);
    }

    return TRUE;
}

/**
 * bcm2712_pin_set() - Switch one pin to its function, its pull resistor first.
 * @board: the board
 * @pin: the pin, as bcm2712_pin_group() took it
 */
void bcm2712_pin_set(const struct Board *board, const struct BoardPin *pin)
{
    const struct Bcm2712Layout *layout = &layouts[board->pinLayout - 1u];
    UBYTE *registers = board->gpioRegisters;
    ULONG index = pin->number - BCM2712_PIN_FIRST;
    ULONG pullBit = layout->pullShift + index * BCM2712_PULL_BITS;
    ULONG functionBit = index * BCM2712_FUNCTION_BITS;

    if (pin->pull != BCM2712_PULL_KEEP)
    {
        mmio_update32((volatile __le32 *)(registers + layout->pullRegister), BCM2712_PULL_MASK << pullBit,
                      (ULONG)pin->pull << pullBit);
    }
    mmio_update32((volatile __le32 *)(registers + layout->functionRegister), BCM2712_FUNCTION_MASK << functionBit,
                  (ULONG)pin->function << functionBit);
}

/**
 * bcm2712_power_line() - Take the power line if it is one of the GPIO block's.
 * @DeviceTreeBase: devicetree.resource
 * @controller: the node "shutdown-gpios" names
 * @cells: its cells after the phandle, in CPU order: the line and its flags
 * @board: where the line goes
 *
 * Return: FALSE, @board untouched, when the controller is not the GPIO block or cannot be reached.
 */
BOOL bcm2712_power_line(APTR DeviceTreeBase, APTR controller, const ULONG *cells, struct Board *board)
{
    APTR registers = CDT_IsCompatible(DeviceTreeBase, controller, (CONST_STRPTR)BCM2712_GPIO)
                         ? CDT_GetRegAddress(DeviceTreeBase, controller, 0)
                         : NULL;

    if (registers == NULL && CDT_IsCompatible(DeviceTreeBase, controller, (CONST_STRPTR)BCM2712_GPIO))
    {
        registers = bcm2712_address(DeviceTreeBase, controller, 0);
    }
    if (registers == NULL)
    {
        return FALSE;
    }
    board->power = BOARD_POWER_GPIO;
    board->powerRegisters = registers;
    board->powerLine = cells[0];
    board->powerActiveLow = (BOOL)((cells[1] & BCM2712_GPIO_ACTIVE_LOW) != 0);

    return TRUE;
}

/**
 * bcm2712_power() - Drive the power line of the GPIO block.
 * @board: the board, its power line one of the block's
 * @on: TRUE to switch the controller on
 *
 * The level is written first, then the line made an output, so that it
 * never shows the old level as an output.
 */
void bcm2712_power(const struct Board *board, BOOL on)
{
    UBYTE *bank = (UBYTE *)board->powerRegisters +
                  board->powerLine / BCM2712_GPIO_BANK_LINES * BCM2712_GPIO_BANK_STRIDE;
    ULONG mask = 1u << (board->powerLine % BCM2712_GPIO_BANK_LINES);

    if (on != board->powerActiveLow)
    {
        mmio_set32((volatile __le32 *)(bank + BCM2712_GPIO_DATA), mask);
    }
    else
    {
        mmio_clear32((volatile __le32 *)(bank + BCM2712_GPIO_DATA), mask);
    }
    mmio_clear32((volatile __le32 *)(bank + BCM2712_GPIO_DIRECTION), mask);
}
