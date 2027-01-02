/* SPDX-License-Identifier: MPL-2.0 */
/*
 * board.c - the board's wireless controller, as the device tree describes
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
 * What a pin group holds depends on the pin controller: bcm2835.c and
 * bcm2712.c know the kinds. On the Raspberry Pi 4 and the Compute Module 4
 * the power line is one of the firmware's GPIO expander, reached through
 * mailbox.resource, and the firmware is asked for the UART's clock too. On
 * the Raspberry Pi 5 and the CM5 (BCM2712) the tree has the clock
 * ("clock-frequency" of the UART), and the power line is one of the chip's
 * own GPIO block.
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
#define BOARD_POWER_CELLS 2u                 /* the cells a GPIO controller takes in shutdown-gpios: line, flags */

/* The kinds of UART the device drives. */
static const struct UartOps *const uarts[] = {
    &uartPl011,
    &uartNs16550,
};

/* The kinds of pin controller the device knows. */
static const struct BoardPinController *const pinControllers[] = {
    &pinsBcm2711,
    &pinsBcm2835,
    &pinsBcm2712C0,
    &pinsBcm2712D0,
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
 * @controller: the controller's node
 * @board: has mailbox.resource; gets the line
 *
 * "shutdown-gpios" names the GPIO controller, the line and its flags. Two
 * kinds are driven: the firmware's expander, through mailbox.resource, and
 * the BCM2712's GPIO block. With any other, or without mailbox.resource for
 * the expander, the board has no power line.
 *
 * Return: FALSE when a driver may not take the line or its controller.
 */
static BOOL board_power_line(APTR DeviceTreeBase, APTR controller, struct Board *board)
{
    struct dt_reference line;

    board->power = BOARD_POWER_NONE;
    if (!CDT_GetReference(DeviceTreeBase, controller, "shutdown-gpios", "#gpio-cells", 0, &line) ||
        line.cells < BOARD_POWER_CELLS)
    {
        return TRUE;
    }

    ULONG number = be32(line.args[0]);

    board->powerLine = number;
    board->powerActiveLow = (BOOL)((be32(line.args[1]) & BOARD_GPIO_ACTIVE_LOW) != 0);
    if (CDT_IsCompatible(DeviceTreeBase, line.key, (CONST_STRPTR)BOARD_EXPANDER))
    {
        board->power = board->mailboxBase != NULL ? BOARD_POWER_MAILBOX : BOARD_POWER_NONE;
        board->powerLine += BOARD_EXPANDER_FIRST;
    }
    else if (CDT_IsCompatible(DeviceTreeBase, line.key, (CONST_STRPTR)BCM2712_GPIO))
    {
        board->powerRegisters = CDT_GetRegAddress(DeviceTreeBase, line.key, 0);
        board->power = board->powerRegisters != NULL ? BOARD_POWER_GPIO : BOARD_POWER_NONE;
    }
    if (board->power != BOARD_POWER_NONE &&
        (!CDT_IsAvailable(DeviceTreeBase, line.key) || !CDT_IsPinFree(DeviceTreeBase, line.key, number)))
    {
        Kprintf("[btuart] the controller's power line, %ld of %s, is taken\n", number, DT_GetKeyName(line.key));
        return FALSE;
    }

    return TRUE;
}

/**
 * board_address() - Read the address the platform has for the controller.
 * @DeviceTreeBase: devicetree.resource
 * @controller: the controller's node
 * @board: where it goes
 *
 * The firmware fills "local-bd-address" in; all zeros means it did not.
 */
static void board_address(APTR DeviceTreeBase, APTR controller, struct Board *board)
{
    APTR property = DT_FindProperty(controller, (CONST_STRPTR) "local-bd-address");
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
 * @controller: the controller's node
 * @board: where its name and its own packet types go
 */
static void board_chip(APTR DeviceTreeBase, APTR controller, struct Board *board)
{
    const char *name = (const char *)CDT_GetCompatible(DeviceTreeBase, controller, 0);

    board->chip[0] = '\0';
    board->extras = NULL;
    board->extraCount = 0;
    if (name == NULL)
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
 * board_take_pin() - Take one of the UART's pins.
 * @DeviceTreeBase: devicetree.resource
 * @controller: the pin controller's node
 * @pin: the pin, what it is switched to and its pull resistor
 * @board: where it goes, while there is room
 *
 * Return: FALSE when a driver may not take the pin or its controller.
 */
BOOL board_take_pin(APTR DeviceTreeBase, APTR controller, struct BoardPin pin, struct Board *board)
{
    if (!CDT_IsAvailable(DeviceTreeBase, controller))
    {
        Kprintf("[btuart] the UART's pin controller (%s) is switched off or taken\n", DT_GetKeyName(controller));
        return FALSE;
    }
    if (!CDT_IsPinFree(DeviceTreeBase, controller, pin.number))
    {
        Kprintf("[btuart] GPIO %ld, one of the UART's pins, is taken\n", (ULONG)pin.number);
        return FALSE;
    }
    if (board->pinCount == BOARD_PINS_MAX)
    {
        Kprintf("[btuart] GPIO %ld is one pin too many: it is left as it is\n", (ULONG)pin.number);
        return TRUE;
    }
    board->pins[board->pinCount++] = pin;

    return TRUE;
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
        if (CDT_IsCompatible(DeviceTreeBase, controller, (CONST_STRPTR)pinControllers[index]->compatible))
        {
            board->pinRegisters = registers;
            board->pinController = pinControllers[index];
            return TRUE;
        }
    }

    return FALSE;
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
    APTR property = DT_FindProperty(uart, (CONST_STRPTR) "pinctrl-0");
    ULONG count = property != NULL ? DT_GetPropLen(property) / sizeof(__be32) : 0;
    struct dt_reference group;
    BOOL usable = TRUE;

    board->pinCount = 0;
    board->pinRegisters = NULL;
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
 * board_controller() - Find the controller's node.
 * @DeviceTreeBase: devicetree.resource, NULL without it
 *
 * Its own status counts beside the UART's: "dtoverlay=disable-bt" switches
 * the controller off and leaves the UART on, for other uses.
 *
 * Return: the node; NULL when the board has none, or it is switched off.
 */
static APTR board_controller(APTR DeviceTreeBase)
{
    APTR controller = DeviceTreeBase != NULL ? CDT_FindKeyByAlias(DeviceTreeBase, (CONST_STRPTR)BOARD_ALIAS) : NULL;

    if (controller == NULL)
    {
        Kprintf("[btuart] the device tree names no wireless controller\n");
        return NULL;
    }
    if (!CDT_IsAvailable(DeviceTreeBase, controller))
    {
        Kprintf("[btuart] the wireless controller (%s) is switched off or taken\n", DT_GetKeyName(controller));
        DT_CloseKey(controller);
        return NULL;
    }

    return controller;
}

/**
 * board_clock() - Find the clock the UART's speed is divided from.
 * @DeviceTreeBase: devicetree.resource
 * @uart: the UART's node
 * @board: has mailbox.resource; gets the clock
 *
 * The firmware is asked when the UART's node does not have the clock as
 * "clock-frequency". Should it not say either, its usual one is taken.
 */
static void board_clock(APTR DeviceTreeBase, APTR uart, struct Board *board)
{
    APTR MailboxBase = board->mailboxBase;

    board->uartClock = CDT_GetPropULONG(DeviceTreeBase, uart, "clock-frequency", 0);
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
 * board_find() - Read the board's wireless controller from the device tree.
 * @SysBase: exec.library
 * @board: where it goes
 *
 * Only the tree is read: no register is touched before board_set_pins().
 *
 * Return: FALSE when the board has none, has it on something the device does not drive, or when a driver may
 * not take the controller, its UART or one of the pins.
 */
BOOL board_find(struct ExecBase *SysBase, struct Board *board)
{
    APTR DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
    APTR controller = board_controller(DeviceTreeBase);

    if (controller == NULL)
    {
        return FALSE;
    }
    if (!CDT_GetClock(DeviceTreeBase, &board->clock))
    {
        Kprintf("[btuart] the device tree names no clock\n");
        DT_CloseKey(controller);
        return FALSE;
    }

    board->mailboxBase = OpenResource((CONST_STRPTR) "mailbox.resource");

    BOOL uartFound = board_uart(DeviceTreeBase, DT_GetParent(controller), board);
    BOOL pinsFree = board_uart_pins(DeviceTreeBase, DT_GetParent(controller), board);

    board->maxBaud = CDT_GetPropULONG(DeviceTreeBase, controller, "max-speed", BOARD_BAUD_DEFAULT);
    BOOL powerFree = board_power_line(DeviceTreeBase, controller, board);
    board_clock(DeviceTreeBase, DT_GetParent(controller), board);
    board_address(DeviceTreeBase, controller, board);
    board_chip(DeviceTreeBase, controller, board);
    DT_CloseKey(controller);
    if (!uartFound || !pinsFree || !powerFree)
    {
        return FALSE;
    }
    Kprintf("[btuart] %s on %s at %lx, interrupt %ld, clock %ld Hz, up to %ld baud, power %ld\n", board->chip,
            board->uartOps->compatible, (ULONG)board->uartRegisters,
            CDT_GetGicNumber(DeviceTreeBase, &board->interrupt), board->uartClock, board->maxBaud, (ULONG)board->power);
    Kprintf("[btuart] the device tree names %ld of the UART's pins\n", board->pinCount);

    return TRUE;
}

/**
 * board_set_pins() - Give the UART's signals their pins.
 * @SysBase: exec.library
 * @board: the board
 *
 * The pins, what they are switched to and their pull resistors are the
 * device tree's. On the Raspberry Pi the two inputs are pulled up, so that
 * an unpowered controller reads as "may not be sent to" and as an idle line.
 * The registers hold other drivers' pins too, so interrupts are disabled.
 *
 * Return: FALSE, nothing switched, when the pin controller's registers are not as the device knows them.
 */
BOOL board_set_pins(struct ExecBase *SysBase, const struct Board *board)
{
    Disable();
    BOOL set = (BOOL)(board->pinCount == 0 || board->pinController->set(board));
    Enable();

    return set;
}

/**
 * board_power() - Switch the controller on or off.
 * @SysBase: exec.library
 * @board: the board
 * @on: TRUE to switch it on
 *
 * The caller waits for the controller to follow.
 */
void board_power(struct ExecBase *SysBase, const struct Board *board, BOOL on)
{
    APTR MailboxBase = board->mailboxBase;

    if (board->power == BOARD_POWER_MAILBOX)
    {
        MB_SetGPIOState(board->powerLine, (ULONG)(on != board->powerActiveLow));
    }
    else if (board->power == BOARD_POWER_GPIO)
    {
        /* The line shares its registers with other drivers' */
        Disable();
        bcm2712_power(board, on);
        Enable();
    }
}
