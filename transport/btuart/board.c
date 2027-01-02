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
 * GPIO expander, reached through mailbox.resource, and the UART's clock is
 * asked of the firmware too.
 *
 * On the BCM2712 boards (Raspberry Pi 5, CM5, Pi 500) everything is in the
 * tree: the UART's "clock-frequency", a power line on the SoC's own GPIO
 * block, pin groups in the generic pin configuration. Their registers are
 * reached through Emu68's windows; bcm2712.c knows them. mailbox.resource
 * is opened only where the tree points to the firmware.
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

#include "transport/btuart/bcm2712.h"
#include "transport/btuart/board.h"

#define BOARD_ALIAS "bluetooth"              /* the alias that names the controller's node */
#define BOARD_BROADCOM "brcm,"               /* what a Broadcom chip's compatible string starts with */
#define BOARD_EXPANDER "raspberrypi,firmware-gpio" /* the firmware's GPIO expander */
#define BOARD_EXPANDER_FIRST 128u            /* the mailbox's number of the expander's line 0 */
#define BOARD_CLOCK_UART 2u                  /* the mailbox's number of the UART clock */
#define BOARD_CLOCK_FAILED 0xFFFFFFFFu       /* the mailbox's rate when the firmware did not answer */
#define BOARD_CLOCK_DEFAULT 48000000u        /* the UART clock the firmware sets up, should it not say */
#define BOARD_BAUD_DEFAULT 115200u           /* the line speed of a board that names none */
#define BOARD_GPIO_ACTIVE_LOW 1u             /* in a GPIO's flags cell: asserted is low */
#define BOARD_POWER_CELLS 2u                 /* what the expander takes in shutdown-gpios: line, flags */
#define BOARD_FUNCTION_MAX 7u                /* the highest value of a pin's function field */
#define BOARD_PIN_MAX 57u                    /* the highest pin of the pin controller */

static BOOL board_pin_group(APTR DeviceTreeBase, APTR group, struct Board *board);
static void board_pin_set_bcm2711(const struct Board *board, const struct BoardPin *pin);
static void board_pin_set_bcm2835(const struct Board *board, const struct BoardPin *pin);

/* A kind of pin controller: how its pin groups read, and how a pin is switched. */
struct BoardPinController
{
    const char *compatible;                                              /* the "compatible" string it has */
    BOOL (*group)(APTR DeviceTreeBase, APTR group, struct Board *board); /* take a pin group's pins; FALSE: taken */
    void (*set)(const struct Board *board, const struct BoardPin *pin);  /* switch one pin */
};

/* The kinds the device knows. */
static const struct BoardPinController pinControllers[] = {
    {"brcm,bcm2711-gpio", board_pin_group, board_pin_set_bcm2711},   /* Raspberry Pi 4, CM4 */
    {"brcm,bcm2835-gpio", board_pin_group, board_pin_set_bcm2835},   /* Raspberry Pi 3 and older */
    {BCM2712_PIN_CONTROLLER_C0, bcm2712_pin_group, bcm2712_pin_set}, /* Raspberry Pi 5, CM5, Pi 500 */
    {BCM2712_PIN_CONTROLLER_D0, bcm2712_pin_group, bcm2712_pin_set}, /* the same, named D0 */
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
    &uartPl011,   /* Raspberry Pi 4, CM4 */
    &uartNs16550, /* Raspberry Pi 5, CM5, Pi 500 */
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
    if (!CDT_IsAvailable(DeviceTreeBase, uart))
    {
        Kprintf("[btuart] the controller's UART (%s) is switched off or taken\n", DT_GetKeyName(uart));
        return FALSE;
    }
    board->uartOps = NULL;
    for (ULONG index = 0; index < sizeof(uarts) / sizeof(uarts[0]); index++)
    {
        if (CDT_IsCompatible(DeviceTreeBase, uart, (CONST_STRPTR)uarts[index]->compatible))
        {
            board->uartOps = uarts[index];
        }
    }
    board->uartRegisters = CDT_GetRegAddress(DeviceTreeBase, uart, 0);
    /* Which controller the interrupt arrives at is not judged here: the interrupt library says at the unit's
     * opening whether it serves it */
    const BOOL interrupt = CDT_GetInterrupt(DeviceTreeBase, uart, 0, &board->interrupt);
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
 * "shutdown-gpios" names the GPIO controller, the line and
 * its flags. The firmware's expander (the Pi 4) is driven through
 * mailbox.resource, which board_find() then opens; the BCM2712's GPIO
 * block directly.
 */
static void board_power_line(APTR DeviceTreeBase, APTR bluetooth, struct Board *board)
{
    struct dt_reference line;

    board->power = BOARD_POWER_NONE;
    if (!CDT_GetReference(DeviceTreeBase, bluetooth, "shutdown-gpios", "#gpio-cells", 0, &line) ||
        line.cells < BOARD_POWER_CELLS)
    {
        return;
    }
    if (CDT_IsCompatible(DeviceTreeBase, line.key, (CONST_STRPTR)BOARD_EXPANDER))
    {
        board->power = BOARD_POWER_MAILBOX;
        board->powerLine = BOARD_EXPANDER_FIRST + be32(line.args[0]);
        board->powerActiveLow = (BOOL)((be32(line.args[1]) & BOARD_GPIO_ACTIVE_LOW) != 0);
    }
    else
    {
        ULONG cells[BOARD_POWER_CELLS] = {be32(line.args[0]), be32(line.args[1])};

        (void)bcm2712_power_line(DeviceTreeBase, line.key, cells, board);
    }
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
    APTR registers = CDT_GetRegAddress(DeviceTreeBase, controller, 0);

    for (ULONG index = 0; registers != NULL && index < sizeof(pinControllers) / sizeof(pinControllers[0]); index++)
    {
        if (CDT_IsCompatible(DeviceTreeBase, controller, (CONST_STRPTR)pinControllers[index].compatible))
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

    if (pinCount == 0)
    {
        return TRUE;
    }

    APTR controller = DT_GetParent(group);

    if (!CDT_IsAvailable(DeviceTreeBase, controller))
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
        if (!CDT_IsPinFree(DeviceTreeBase, controller, number))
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
 * that names none leaves the pins as the Pi's firmware set them up; so
 * does a pin controller of a kind the device does not know.
 *
 * Return: FALSE when a driver may not take one of the pins or their controller.
 */
static BOOL board_uart_pins(APTR DeviceTreeBase, APTR uart, struct Board *board)
{
    ULONG count;
    struct dt_reference group;
    BOOL usable = TRUE;

    (void)board_cells(DeviceTreeBase, uart, "pinctrl-0", &count);
    board->pinCount = 0;
    board->pinLayout = 0;
    board->gpioRegisters = NULL;
    board->pinController = NULL;
    for (ULONG index = 0; usable && index < count; index++)
    {
        /* A phandle that no node has is passed over */
        if (CDT_GetReference(DeviceTreeBase, uart, "pinctrl-0", NULL, index, &group) &&
            board_pin_controller(DeviceTreeBase, group.key, board))
        {
            usable = board->pinController->group(DeviceTreeBase, group.key, board);
        }
    }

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
    APTR bluetooth = DeviceTreeBase != NULL ? CDT_FindKeyByAlias(DeviceTreeBase, (CONST_STRPTR)BOARD_ALIAS) : NULL;

    if (bluetooth == NULL)
    {
        Kprintf("[btuart] the device tree names no Bluetooth controller\n");
        return NULL;
    }
    if (!CDT_IsAvailable(DeviceTreeBase, bluetooth))
    {
        Kprintf("[btuart] the Bluetooth controller (%s) is switched off or taken\n", DT_GetKeyName(bluetooth));
        DT_CloseKey(bluetooth);
        return NULL;
    }

    return bluetooth;
}

/**
 * board_clock() - Find the UART's clock, and whether mailbox.resource is needed.
 * @SysBase: exec.library
 * @DeviceTreeBase: devicetree.resource
 * @uart: the UART's node
 * @board: its power line read; gets the clock and mailbox.resource
 *
 * The clock is the UART's "clock-frequency" (the BCM2712). A tree without
 * it, as the Pi 4's, has the firmware asked through mailbox.resource; so
 * does a power line on the firmware's expander. Without the resource that
 * line cannot be driven, and the clock is the firmware's usual one.
 */
static void board_clock(struct ExecBase *SysBase, APTR DeviceTreeBase, APTR uart, struct Board *board)
{
    APTR MailboxBase = NULL;

    board->uartClock = CDT_GetPropULONG(DeviceTreeBase, uart, "clock-frequency", 0);
    if (board->uartClock == 0 || board->power == BOARD_POWER_MAILBOX)
    {
        MailboxBase = OpenResource((CONST_STRPTR) "mailbox.resource");
    }
    board->mailboxBase = MailboxBase;
    if (MailboxBase == NULL && board->power == BOARD_POWER_MAILBOX)
    {
        board->power = BOARD_POWER_NONE;
    }
    if (board->uartClock == 0 && MailboxBase != NULL)
    {
        board->uartClock = MB_GetClockRate(BOARD_CLOCK_UART);
    }
    if (board->uartClock == 0 || board->uartClock == BOARD_CLOCK_FAILED)
    {
        board->uartClock = BOARD_CLOCK_DEFAULT;
    }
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
    if (!CDT_GetClock(DeviceTreeBase, &board->clock))
    {
        Kprintf("[btuart] the device tree names no clock\n");
        DT_CloseKey(bluetooth);
        return FALSE;
    }

    BOOL uartFound = board_uart(DeviceTreeBase, DT_GetParent(bluetooth), board);
    BOOL pinsFree = board_uart_pins(DeviceTreeBase, DT_GetParent(bluetooth), board);

    board->maxBaud = CDT_GetPropULONG(DeviceTreeBase, bluetooth, "max-speed", BOARD_BAUD_DEFAULT);
    board_power_line(DeviceTreeBase, bluetooth, board);
    board_clock(SysBase, DeviceTreeBase, DT_GetParent(bluetooth), board);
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
    for (ULONG index = 0; index < board->pinCount; index++)
    {
        board->pinController->set(board, &board->pins[index]);
    }
}

/**
 * board_pin_set_bcm2711() - Switch one pin of the Pi 4's GPIO.
 * @board: the board
 * @pin: the pin, its pull resistor as bcm_gpio.h counts it
 */
static void board_pin_set_bcm2711(const struct Board *board, const struct BoardPin *pin)
{
    gpioSetAlternate(board->gpioRegisters, pin->number, (tGpioAlternativeFunction)pin->function);
    gpioSetPull(board->gpioRegisters, pin->number, (tGpioPull)pin->pull);
}

/**
 * board_pin_set_bcm2835() - Switch one pin of the older Pis' GPIO.
 * @board: the board
 * @pin: the pin, its pull resistor as bcm_gpio.h counts it
 */
static void board_pin_set_bcm2835(const struct Board *board, const struct BoardPin *pin)
{
    gpioSetAlternate(board->gpioRegisters, pin->number, (tGpioAlternativeFunction)pin->function);
    gpioSetPullBcm2835(&board->clock, board->gpioRegisters, pin->number, (tGpioPull)pin->pull);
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
    else if (board->power == BOARD_POWER_GPIO)
    {
        bcm2712_power(board, on);
    }
}
