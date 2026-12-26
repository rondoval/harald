/* SPDX-License-Identifier: MPL-2.0 */
/*
 * board.c - the board's Bluetooth controller, as the device tree describes
 * it (board.h).
 *
 * The firmware's tree has a "bluetooth" node below the UART the controller
 * is wired to, named by the alias "bluetooth":
 *
 *     serial@7e201000 {                          the UART: registers, interrupt
 *         compatible = "arm,pl011", ...;
 *         pinctrl-0 = <&uart0_pins ...>;         the groups of pins that carry its signals
 *         bluetooth {
 *             compatible = "brcm,bcm43438-bt";   the chip family
 *             max-speed = <3000000>;             the fastest line speed
 *             shutdown-gpios = <&expgpio 0 0>;   the power line: controller, line, flags
 *             local-bd-address = [..];           the address, least significant octet first
 *         };
 *     };
 *
 * A pin group names its pins, what they are switched to and their pull
 * resistors ("brcm,pins", "brcm,function", "brcm,pull"). On the Raspberry
 * Pi 4 and the Compute Module 4 the power line is one of the firmware's
 * GPIO expander, reached through mailbox.resource.
 *
 * The tree also says what a driver may take. A node whose "status" is there
 * and not "okay" is switched off, or Emu68 keeps it ("reserved"); the pins
 * Emu68 keeps are in "gpio-reserved-ranges" of their controller. The device
 * does not start when it would need any of these. An Emu68 that marks
 * nothing leaves all of them free.
 */

#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/mailbox.h>

#include <bcm_gpio.h>
#include <byteorder.h>
#include <debug.h>
#include <devtree.h>
#include <strutil.h>

#include "transport/btuart/board.h"

#define BOARD_ALIAS "bluetooth"              /* the alias that names the controller's node */
#define BOARD_BROADCOM "brcm,"               /* what a Broadcom chip's compatible string starts with */
#define BOARD_EXPANDER "raspberrypi,firmware-gpio" /* the firmware's GPIO expander */
#define BOARD_EXPANDER_FIRST 128u            /* the mailbox's number of the expander's line 0 */
#define BOARD_CLOCK_UART 2u                  /* the mailbox's number of the UART clock */
#define BOARD_CLOCK_DEFAULT 48000000u        /* the UART clock the firmware sets up, should it not say */
#define BOARD_BAUD_DEFAULT 115200u           /* the line speed of a board that names none */
#define BOARD_GPIO_ACTIVE_LOW 1u             /* in a GPIO's flags cell: asserted is low */
#define BOARD_POWER_CELLS 3u                 /* shutdown-gpios: controller, line, flags */
#define BOARD_FUNCTION_MAX 7u                /* the highest value of a pin's function field */
#define BOARD_PIN_MAX 57u                    /* the highest pin of the pin controller */

/* A kind of pin controller whose pin groups the device reads: "brcm,pins", "brcm,function", "brcm,pull". */
struct BoardPinController
{
    const char *compatible;                                                 /* the device-tree "compatible" string it has */
    void (*setPull)(const struct Board *board, const struct BoardPin *pin); /* how it sets a pin's pull resistor */
};

/**
 * board_pull_bcm2711() - Set a pin's pull resistor on a BCM2711.
 * @board: the board
 * @pin: the pin and its pull resistor
 */
static void board_pull_bcm2711(const struct Board *board, const struct BoardPin *pin)
{
    gpioSetPull(board->gpioRegisters, pin->number, (tGpioPull)pin->pull);
}

/**
 * board_pull_bcm2835() - Set a pin's pull resistor on a BCM2835 or one of its kin; it waits a few microseconds.
 * @board: the board
 * @pin: the pin and its pull resistor
 */
static void board_pull_bcm2835(const struct Board *board, const struct BoardPin *pin)
{
    gpioSetPullBcm2835(&board->clock, board->gpioRegisters, pin->number, (tGpioPull)pin->pull);
}

/* The kinds the device knows. They differ in the pull resistors' registers only. */
static const struct BoardPinController pinControllers[] = {
    {"brcm,bcm2711-gpio", board_pull_bcm2711}, /* Raspberry Pi 4, CM4 */
    {"brcm,bcm2835-gpio", board_pull_bcm2835}, /* Raspberry Pi 3 and older */
};

/* A pin's pull resistor, as "brcm,pull" counts. */
enum BoardTreePull : ULONG
{
    BOARD_TREE_PULL_OFF = 0,  /* none */
    BOARD_TREE_PULL_DOWN = 1, /* to ground */
    BOARD_TREE_PULL_UP = 2,   /* to the supply */
};

/* The kinds of UART the device drives. */
static const struct UartOps *const uarts[] = {
    &uartPl011,
};

/* The packet types of its own a Broadcom chip sends: link-manager diagnostics of 63 octets, and three lone octets. */
static const struct H4Extra broadcomExtras[] = {{0x07, 63}, {0x00, 0}, {0x31, 0}, {0x34, 0}};

/**
 * board_uart() - Find the UART the controller's node hangs below.
 * @DeviceTreeBase: devicetree.resource
 * @uart: the UART's node
 * @board: where its kind, registers and interrupt go
 *
 * Return: FALSE for a UART a driver may not take, a kind the device does not drive, or one the 68k side
 * cannot reach.
 */
static BOOL board_uart(APTR DeviceTreeBase, APTR uart, struct Board *board)
{
    if (!DT_IsAvailable(DeviceTreeBase, uart))
    {
        Kprintf("[btuart] the controller's UART (%s) is switched off or taken\n", DT_GetKeyName(uart));
        return FALSE;
    }
    board->uartOps = NULL;
    for (ULONG index = 0; index < sizeof(uarts) / sizeof(uarts[0]); index++)
    {
        if (DT_IsCompatible(DeviceTreeBase, uart, (CONST_STRPTR)uarts[index]->compatible))
        {
            board->uartOps = uarts[index];
        }
    }
    board->uartRegisters = DT_GetBaseAddressVirtual(DeviceTreeBase, uart, 0);
    /* Which controller the interrupt arrives at is not judged here: the interrupt library says at the unit's
     * opening whether it serves it */
    const BOOL interrupt = DT_ResolveInterrupt(DeviceTreeBase, uart, 0, &board->interrupt);
    if (board->uartOps == NULL || board->uartRegisters == NULL || !interrupt)
    {
        Kprintf("[btuart] the controller's UART (%s) cannot be driven\n", DT_GetKeyName(uart));
        return FALSE;
    }

    return TRUE;
}

/**
 * board_power_line() - Find how the controller's power is switched.
 * @DeviceTreeBase: devicetree.resource
 * @bluetooth: the controller's node
 * @board: where the line goes
 *
 * "shutdown-gpios" names the GPIO controller by its phandle, the line and
 * its flags. Only the firmware's expander is driven.
 */
static void board_power_line(APTR DeviceTreeBase, APTR bluetooth, struct Board *board)
{
    APTR property = DT_FindProperty(bluetooth, (CONST_STRPTR) "shutdown-gpios");
    const __be32 *cells = property != NULL ? DT_GetPropValue(property) : NULL;

    board->power = BOARD_POWER_NONE;
    if (cells == NULL || DT_GetPropLen(property) < BOARD_POWER_CELLS * sizeof(__be32))
    {
        return;
    }

    APTR root = DT_OpenKey((CONST_STRPTR) "/");
    APTR controller = DT_FindByPHandle(DeviceTreeBase, root, be32(cells[0]));

    if (board->mailboxBase != NULL && DT_IsCompatible(DeviceTreeBase, controller, (CONST_STRPTR)BOARD_EXPANDER))
    {
        board->power = BOARD_POWER_MAILBOX;
        board->powerLine = BOARD_EXPANDER_FIRST + be32(cells[1]);
        board->powerActiveLow = (BOOL)((be32(cells[2]) & BOARD_GPIO_ACTIVE_LOW) != 0);
    }
    DT_CloseKey(root);
}

/**
 * board_address() - Read the address the platform has for the controller.
 * @DeviceTreeBase: devicetree.resource
 * @bluetooth: the controller's node
 * @board: where it goes
 *
 * The firmware fills "local-bd-address" in; all zeros means it did not.
 */
static void board_address(APTR DeviceTreeBase, APTR bluetooth, struct Board *board)
{
    APTR property = DT_FindProperty(bluetooth, (CONST_STRPTR) "local-bd-address");
    const UBYTE *octets = property != NULL ? DT_GetPropValue(property) : NULL;

    board->addressValid = FALSE;
    if (octets == NULL || DT_GetPropLen(property) != HCIT_ADDRESS_SIZE)
    {
        return;
    }
    for (ULONG index = 0; index < HCIT_ADDRESS_SIZE; index++)
    {
        board->address[index] = octets[index];
        if (octets[index] != 0)
        {
            board->addressValid = TRUE;
        }
    }
}

/**
 * board_chip() - Read which chip the controller is.
 * @DeviceTreeBase: devicetree.resource
 * @bluetooth: the controller's node
 * @board: where its name and its own packet types go
 */
static void board_chip(APTR DeviceTreeBase, APTR bluetooth, struct Board *board)
{
    APTR property = DT_FindProperty(bluetooth, (CONST_STRPTR) "compatible");
    const char *name = property != NULL ? DT_GetPropValue(property) : NULL;

    board->chip[0] = '\0';
    board->extras = NULL;
    board->extraCount = 0;
    if (name == NULL || DT_GetPropLen(property) == 0)
    {
        return;
    }
    hcit_copy_name(board->chip, name);
    if (strncmp(board->chip, BOARD_BROADCOM, sizeof(BOARD_BROADCOM) - 1u) == 0)
    {
        board->extras = broadcomExtras;
        board->extraCount = sizeof(broadcomExtras) / sizeof(broadcomExtras[0]);
    }
}

/**
 * board_cells() - A property of a node as cells.
 * @DeviceTreeBase: devicetree.resource
 * @key: the node
 * @name: the property
 * @count: set to how many cells it holds; 0 when it is missing or not made of cells
 *
 * Return: the cells, big-endian.
 */
static const __be32 *board_cells(APTR DeviceTreeBase, APTR key, const char *name, ULONG *count)
{
    APTR property = DT_FindProperty(key, (CONST_STRPTR)name);
    ULONG length = property != NULL ? DT_GetPropLen(property) : 0;

    *count = length % sizeof(__be32) == 0 ? length / sizeof(__be32) : 0;

    return *count != 0 ? DT_GetPropValue(property) : NULL;
}

/**
 * board_pin_controller() - Find the pin controller a pin group belongs to.
 * @DeviceTreeBase: devicetree.resource
 * @group: the pin group's node
 * @board: gets the controller's kind and where the 68k side reaches its registers
 *
 * Return: FALSE, @board untouched, when it is not a kind the device knows or has no registers.
 */
static BOOL board_pin_controller(APTR DeviceTreeBase, APTR group, struct Board *board)
{
    APTR controller = DT_GetParent(group);
    APTR registers = DT_GetBaseAddressVirtual(DeviceTreeBase, controller, 0);

    for (ULONG index = 0; registers != NULL && index < sizeof(pinControllers) / sizeof(pinControllers[0]); index++)
    {
        if (DT_IsCompatible(DeviceTreeBase, controller, (CONST_STRPTR)pinControllers[index].compatible))
        {
            board->gpioRegisters = registers;
            board->pinController = &pinControllers[index];
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * board_tree_pull() - A pull resistor as bcm_gpio.h counts it.
 * @pull: as "brcm,pull" counts it
 *
 * Return: the tGpioPull value.
 */
static UBYTE board_tree_pull(ULONG pull)
{
    if (pull == BOARD_TREE_PULL_UP)
    {
        return GPIO_PULL_UP;
    }

    return pull == BOARD_TREE_PULL_DOWN ? GPIO_PULL_DOWN : GPIO_PULL_OFF;
}

/**
 * board_cell_for() - The value a pin group's property holds for one of its pins.
 * @cells: the property's cells
 * @count: how many it holds
 * @index: which pin of the group
 * @missing: what an empty property stands for
 *
 * Return: the pin's own cell; the first cell, which then stands for every pin, when there is none.
 */
static ULONG board_cell_for(const __be32 *cells, ULONG count, ULONG index, ULONG missing)
{
    if (count == 0)
    {
        return missing;
    }

    return be32(cells[index < count ? index : 0]);
}

/**
 * board_pin_group() - Take the pins of one pin group.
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
static BOOL board_pin_group(APTR DeviceTreeBase, APTR group, struct Board *board)
{
    ULONG pinCount;
    ULONG functionCount;
    ULONG pullCount;
    const __be32 *pins = board_cells(DeviceTreeBase, group, "brcm,pins", &pinCount);
    const __be32 *functions = board_cells(DeviceTreeBase, group, "brcm,function", &functionCount);
    const __be32 *pulls = board_cells(DeviceTreeBase, group, "brcm,pull", &pullCount);

    if (pinCount == 0 || !board_pin_controller(DeviceTreeBase, group, board))
    {
        return TRUE;
    }

    APTR controller = DT_GetParent(group);

    if (!DT_IsAvailable(DeviceTreeBase, controller))
    {
        Kprintf("[btuart] the UART's pin controller (%s) is switched off or taken\n", DT_GetKeyName(controller));
        return FALSE;
    }
    for (ULONG index = 0; index < pinCount && board->pinCount < BOARD_PINS_MAX; index++)
    {
        ULONG number = be32(pins[index]);
        ULONG function = board_cell_for(functions, functionCount, index, BOARD_FUNCTION_MAX + 1u);
        ULONG pull = board_cell_for(pulls, pullCount, index, BOARD_TREE_PULL_OFF);

        if (number > BOARD_PIN_MAX || function > BOARD_FUNCTION_MAX)
        {
            continue;
        }
        if (!DT_IsPinFree(DeviceTreeBase, controller, number))
        {
            Kprintf("[btuart] GPIO %ld, one of the UART's pins, is taken\n", number);
            return FALSE;
        }
        board->pins[board->pinCount++] = (struct BoardPin){(UBYTE)number, (UBYTE)function, board_tree_pull(pull)};
    }

    return TRUE;
}

/**
 * board_uart_pins() - Read which pins carry the UART's signals.
 * @DeviceTreeBase: devicetree.resource
 * @uart: the UART's node
 * @board: where they go
 *
 * "pinctrl-0" of the UART names its pin groups by their phandles. A tree
 * that names none leaves the pins as the Pi's firmware set them up.
 *
 * Return: FALSE when a driver may not take one of the pins or their controller.
 */
static BOOL board_uart_pins(APTR DeviceTreeBase, APTR uart, struct Board *board)
{
    ULONG count;
    const __be32 *groups = board_cells(DeviceTreeBase, uart, "pinctrl-0", &count);
    APTR root = DT_OpenKey((CONST_STRPTR) "/");
    BOOL usable = TRUE;

    board->pinCount = 0;
    board->gpioRegisters = NULL;
    board->pinController = NULL;
    for (ULONG index = 0; usable && index < count; index++)
    {
        APTR group = DT_FindByPHandle(DeviceTreeBase, root, be32(groups[index]));

        if (group != NULL)
        {
            usable = board_pin_group(DeviceTreeBase, group, board);
        }
    }
    DT_CloseKey(root);

    return usable;
}

/**
 * board_controller() - Find the Bluetooth controller's node.
 * @DeviceTreeBase: devicetree.resource, NULL without it
 *
 * Its own status counts beside the UART's: "dtoverlay=disable-bt" switches
 * the controller off and leaves the UART on, for other uses.
 *
 * Return: the node; NULL when the board has none, or it is switched off.
 */
static APTR board_controller(APTR DeviceTreeBase)
{
    CONST_STRPTR path = DeviceTreeBase != NULL ? DT_GetAlias(DeviceTreeBase, (CONST_STRPTR)BOARD_ALIAS) : NULL;
    APTR bluetooth = path != NULL ? DT_OpenKey(path) : NULL;

    if (bluetooth == NULL)
    {
        Kprintf("[btuart] the device tree names no Bluetooth controller\n");
        return NULL;
    }
    if (!DT_IsAvailable(DeviceTreeBase, bluetooth))
    {
        Kprintf("[btuart] the Bluetooth controller (%s) is switched off or taken\n", path);
        DT_CloseKey(bluetooth);
        return NULL;
    }

    return bluetooth;
}

/**
 * board_find() - Read the board's Bluetooth controller from the device tree.
 * @SysBase: exec.library
 * @board: where it goes
 *
 * Only the tree is read: no register is touched before board_pins().
 *
 * Return: FALSE when the board has none, has it on something the device does not drive, or when a driver may
 * not take the controller, its UART or one of the pins.
 */
BOOL board_find(struct ExecBase *SysBase, struct Board *board)
{
    APTR DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
    APTR bluetooth = board_controller(DeviceTreeBase);

    if (bluetooth == NULL)
    {
        return FALSE;
    }
    if (!DT_GetClock(DeviceTreeBase, &board->clock))
    {
        Kprintf("[btuart] the device tree names no clock\n");
        DT_CloseKey(bluetooth);
        return FALSE;
    }

    APTR MailboxBase = OpenResource((CONST_STRPTR) "mailbox.resource");
    BOOL uartFound = board_uart(DeviceTreeBase, DT_GetParent(bluetooth), board);
    BOOL pinsFree = board_uart_pins(DeviceTreeBase, DT_GetParent(bluetooth), board);

    board->mailboxBase = MailboxBase;
    board->uartClock = MailboxBase != NULL ? MB_GetClockRate(BOARD_CLOCK_UART) : 0;
    if (board->uartClock == 0)
    {
        board->uartClock = BOARD_CLOCK_DEFAULT;
    }
    board->maxBaud = DT_GetPropertyValueULONG(DeviceTreeBase, bluetooth, "max-speed", BOARD_BAUD_DEFAULT);
    board_power_line(DeviceTreeBase, bluetooth, board);
    board_address(DeviceTreeBase, bluetooth, board);
    board_chip(DeviceTreeBase, bluetooth, board);
    DT_CloseKey(bluetooth);
    if (!uartFound || !pinsFree)
    {
        return FALSE;
    }
    Kprintf("[btuart] %s on %s at %lx, interrupt %ld, clock %ld Hz, up to %ld baud, power %ld\n", board->chip,
            board->uartOps->compatible, (ULONG)board->uartRegisters, board->interrupt, board->uartClock,
            board->maxBaud, (ULONG)board->power);
    Kprintf("[btuart] the device tree names %ld of the UART's pins\n", board->pinCount);

    return TRUE;
}

/**
 * board_pins() - Give the UART's signals their pins.
 * @board: the board
 *
 * The pins, what they are switched to and their pull resistors are the
 * device tree's. On the Raspberry Pi the two inputs are pulled up, so that
 * an unpowered controller reads as "may not be sent to" and as an idle line.
 */
void board_pins(const struct Board *board)
{
    tGpioRegs *gpio = board->gpioRegisters;

    for (ULONG index = 0; index < board->pinCount; index++)
    {
        const struct BoardPin *pin = &board->pins[index];

        gpioSetAlternate(gpio, pin->number, (tGpioAlternativeFunction)pin->function);
        board->pinController->setPull(board, pin);
    }
}

/**
 * board_power() - Switch the controller on or off.
 * @board: the board
 * @on: TRUE to switch it on
 *
 * The caller waits for the controller to follow.
 */
void board_power(const struct Board *board, BOOL on)
{
    APTR MailboxBase = board->mailboxBase;

    if (board->power == BOARD_POWER_MAILBOX)
    {
        MB_SetGPIOState(board->powerLine, (ULONG)(on != board->powerActiveLow));
    }
}
