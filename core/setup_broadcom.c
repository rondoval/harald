/* SPDX-License-Identifier: MPL-2.0 */
/*
 * setup_broadcom.c - the setup module for Broadcom, Cypress and Infineon
 * controllers.
 *
 * These chips run their ROM code until they are given a patch file: a plain
 * sequence of HCI commands, the last of which starts the patched firmware.
 * The chip then restarts, forgets its address, and on a UART goes back to
 * its power-up speed. So the module has two halves:
 *
 *   on the ROM       name the chip's file and ask for it; on a UART go to
 *                    the board's speed; send the file; go back to the
 *                    power-up speed for the restart
 *   on the firmware  on a UART go to the board's speed again; write the
 *                    address the platform has for the controller
 *
 * Without a file the second half runs on the ROM code. Everything here
 * comes from docs/device-behaviour/controllers.md, section 4.2. A board's
 * own variant of a file (the name with the board in it) is not looked for.
 */

#include "core/core_private.h"

#define BROADCOM_USB_VENDOR 0x0A5Cu   /* Broadcom's USB vendor ID */
#define BROADCOM_COMPANY 0x000Fu      /* Broadcom's company identifier */
#define CYPRESS_COMPANY 0x0131u       /* Cypress Semiconductor's */
#define BROADCOM_BAUD_MAX 3000000u    /* the fastest line speed that needs no change of the chip's UART clock */
#define BROADCOM_MINIDRIVER_WAIT 50u  /* after Download Minidriver, before the file */
#define BROADCOM_LAUNCH_WAIT 250u     /* after the file's last command, while the firmware starts */
#define BROADCOM_RECORD_HEADER 3u     /* a record's opcode and length octet */
#define BROADCOM_HEX_DIGITS 4u        /* digits of a USB number in a file name */
#define BROADCOM_HEX_RADIX 16u        /* their base */
#define BROADCOM_HEX_BITS 4u          /* and the bits one stands for */
#define OCTET_BITS 8u                 /* bits in an octet */

/* What the transport must do before the line's speed is changed. */
#define BROADCOM_LINE_NEEDED (CORE_LINE_BAUD | CORE_LINE_POWER)

/* Vendor commands. */
enum BroadcomOpcode : UWORD
{
    BROADCOM_WRITE_ADDRESS = 0xFC01,       /* six octets: the controller's address */
    BROADCOM_SET_BAUD = 0xFC18,            /* a 16-bit zero and the 32-bit speed */
    BROADCOM_DOWNLOAD_MINIDRIVER = 0xFC2E, /* no parameters: get ready for a patch file */
};

/* The parameters of BROADCOM_SET_BAUD. */
struct BroadcomBaud
{
    UBYTE unused[2]; /* zero */
    UBYTE baud[4];   /* bits per second, least significant octet first */
};

/* A chip, by what its ROM reports. */
struct BroadcomChip
{
    UWORD       lmpSubversion; /* LMP_Subversion */
    UBYTE       bus;           /* the enum CoreBus the number means this chip on */
    const char *name;          /* the patch file's name starts with it */
};

/* The chips whose ROM numbers are known. */
static const struct BroadcomChip chips[] = {
    {0x1111, CORE_BUS_UART, "BCM4362A2"},  {0x2119, CORE_BUS_UART, "BCM4373A0"},
    {0x2122, CORE_BUS_UART, "BCM4343A0"},  {0x2209, CORE_BUS_UART, "BCM43430A1"},
    {0x220E, CORE_BUS_UART, "BCM20702A1"}, {0x230F, CORE_BUS_UART, "BCM4356A2"},
    {0x2310, CORE_BUS_UART, "BCM4343A2"},  {0x4103, CORE_BUS_UART, "BCM4330B1"},
    {0x4106, CORE_BUS_UART, "BCM4335A0"},  {0x410C, CORE_BUS_UART, "BCM43430B0"},
    {0x410D, CORE_BUS_UART, "BCM4334B0"},  {0x410E, CORE_BUS_UART, "BCM43341B0"},
    {0x4204, CORE_BUS_UART, "BCM2076B1"},  {0x420D, CORE_BUS_UART, "BCM4349B1"},
    {0x420E, CORE_BUS_UART, "BCM4349B1"},  {0x4217, CORE_BUS_UART, "BCM4329B1"},
    {0x4406, CORE_BUS_UART, "BCM4324B3"},  {0x4606, CORE_BUS_UART, "BCM4324B5"},
    {0x6106, CORE_BUS_UART, "BCM4359C0"},  {0x6109, CORE_BUS_UART, "BCM4335C0"},
    {0x610C, CORE_BUS_UART, "BCM4354"},    {0x6119, CORE_BUS_UART, "BCM4345C0"},
    {0x6606, CORE_BUS_UART, "BCM4345C5"},  {0x2105, CORE_BUS_USB, "BCM20703A1"},
    {0x210B, CORE_BUS_USB, "BCM43142A0"},  {0x2112, CORE_BUS_USB, "BCM4314A0"},
    {0x2118, CORE_BUS_USB, "BCM20702A0"},  {0x2126, CORE_BUS_USB, "BCM4335A0"},
    {0x220E, CORE_BUS_USB, "BCM20702A1"},  {0x230F, CORE_BUS_USB, "BCM4356A2"},
    {0x4106, CORE_BUS_USB, "BCM4335B0"},   {0x410E, CORE_BUS_USB, "BCM20702B0"},
    {0x6109, CORE_BUS_USB, "BCM4335C0"},   {0x610C, CORE_BUS_USB, "BCM4354"},
    {0x6607, CORE_BUS_USB, "BCM4350C5"},
};

#define BROADCOM_CHIPS (sizeof(chips) / sizeof(chips[0]))
#define BROADCOM_UNKNOWN "BCM" /* what an unknown chip's file name starts with */

/**
 * broadcom_needs_reset_wait() - Whether the controller may need time after Reset.
 * @core: the core
 *
 * A chip of this family answers Reset before it is ready for the next
 * command. The first Reset comes before the version is read, so the attach
 * identity has to tell: a board's controller on a UART is of this family.
 *
 * Return: TRUE for a controller on a UART, one with Broadcom's USB vendor ID, or one this module was chosen for.
 */
BOOL broadcom_needs_reset_wait(const struct Core *core)
{
    const struct CoreIdentity *identity = &core->adapter.identity;

    return (BOOL)(identity->bus == CORE_BUS_UART || identity->usbVendor == BROADCOM_USB_VENDOR ||
                  core->bringup.module == &setupBroadcom);
}

/**
 * broadcom_matches() - Whether the controller is one of this family.
 * @core: the core, with the local version read
 *
 * Return: TRUE for Broadcom's USB vendor ID, or its or Cypress's company identifier.
 */
static BOOL broadcom_matches(const struct Core *core)
{
    const struct CoreIdentity *identity = &core->adapter.identity;
    UWORD company = core->adapter.manufacturer;

    return (BOOL)((identity->bus == CORE_BUS_USB && identity->usbVendor == BROADCOM_USB_VENDOR) ||
                  company == BROADCOM_COMPANY || company == CYPRESS_COMPANY);
}

/**
 * broadcom_baud() - The line speed to run the controller at.
 * @core: the core
 *
 * Only switching the chip off brings back one that was left at a high
 * speed: without a power line it stays at the speed it starts at.
 *
 * Return: the board's fastest speed, capped at what the chip does on its
 * power-up clock; 0 when the speed is not to be changed.
 */
static ULONG broadcom_baud(const struct Core *core)
{
    const struct CoreIdentity *identity = &core->adapter.identity;

    if ((identity->line & BROADCOM_LINE_NEEDED) != BROADCOM_LINE_NEEDED || identity->maxBaud <= CORE_LINE_DEFAULT_BAUD)
    {
        return 0;
    }

    return identity->maxBaud < BROADCOM_BAUD_MAX ? identity->maxBaud : BROADCOM_BAUD_MAX;
}

/**
 * broadcom_chip_name() - The name of the chip whose ROM reports the controller's version.
 * @core: the core
 *
 * Return: the name, BROADCOM_UNKNOWN for numbers not in the table.
 */
static const char *broadcom_chip_name(const struct Core *core)
{
    for (ULONG index = 0; index < BROADCOM_CHIPS; index++)
    {
        if (chips[index].lmpSubversion == core->adapter.lmpSubversion && chips[index].bus == core->adapter.identity.bus)
        {
            return chips[index].name;
        }
    }

    return BROADCOM_UNKNOWN;
}

/**
 * broadcom_put_hex() - Write a USB number as "-" and four lower-case hexadecimal digits.
 * @to: where to; BROADCOM_HEX_DIGITS + 2 octets
 * @number: the number
 */
static void broadcom_put_hex(char *to, UWORD number)
{
    static const char digits[] = "0123456789abcdef";

    to[0] = '-';
    for (ULONG index = 0; index < BROADCOM_HEX_DIGITS; index++)
    {
        ULONG shift = (BROADCOM_HEX_DIGITS - 1u - index) * BROADCOM_HEX_BITS;

        to[1u + index] = digits[((ULONG)number >> shift) % BROADCOM_HEX_RADIX];
    }
    to[1u + BROADCOM_HEX_DIGITS] = '\0';
}

/**
 * broadcom_want_file() - Ask the platform for the chip's patch file.
 * @core: the core
 *
 * The name is the chip's, on USB followed by the vendor and product
 * numbers, and ".hcd".
 */
static void broadcom_want_file(struct Core *core)
{
    const struct CoreIdentity *identity = &core->adapter.identity;
    char name[CORE_FILE_SIZE];
    char number[BROADCOM_HEX_DIGITS + 2u];
    ULONG length = core_copy_text(name, sizeof(name), broadcom_chip_name(core));

    if (identity->bus == CORE_BUS_USB)
    {
        broadcom_put_hex(number, identity->usbVendor);
        length += core_copy_text(name + length, (ULONG)sizeof(name) - length, number);
        broadcom_put_hex(number, identity->usbProduct);
        length += core_copy_text(name + length, (ULONG)sizeof(name) - length, number);
    }
    core_copy_text(name + length, (ULONG)sizeof(name) - length, ".hcd");
    core_want_firmware(core, name);
}

/**
 * broadcom_file_fits() - Whether a patch file is a whole sequence of command records.
 * @data: the file
 * @length: its length
 *
 * A record is a 16-bit opcode, a length octet and that many parameters.
 *
 * Return: FALSE for an empty file or one whose last record is cut short.
 */
static BOOL broadcom_file_fits(const UBYTE *data, ULONG length)
{
    ULONG position = 0;

    while (length - position >= BROADCOM_RECORD_HEADER)
    {
        position += BROADCOM_RECORD_HEADER + data[position + 2u];
        if (position > length)
        {
            return FALSE;
        }
    }

    return (BOOL)(length != 0 && position == length);
}

/**
 * broadcom_address_done() - The address was written, or the chip refused: setup is over.
 * @core: the core
 * @context: unused
 * @result: unused; a controller that keeps its own address is still usable
 */
static void broadcom_address_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    (void)result;
    bringup_setup_done(core, SETUP_NOTHING);
}

/**
 * broadcom_address() - Write the address the platform has for the controller.
 * @core: the core
 *
 * The last step: without an address from the platform the controller keeps
 * what it reports itself.
 */
static void broadcom_address(struct Core *core)
{
    const struct CoreIdentity *identity = &core->adapter.identity;

    if (!identity->addressValid)
    {
        bringup_setup_done(core, SETUP_NOTHING);
        return;
    }

    UBYTE *parameters = command_new(core, BROADCOM_WRITE_ADDRESS, CORE_ADDRESS_SIZE);

    if (parameters == NULL)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    core_copy(parameters, identity->address, CORE_ADDRESS_SIZE);
    command_send(core, broadcom_address_done, NULL);
}

/**
 * broadcom_line_done() - The transport changed the line's speed: carry on.
 * @core: the core
 * @done: FALSE when it could not; the two ends then differ
 */
static void broadcom_line_done(struct Core *core, BOOL done)
{
    if (done)
    {
        core->broadcom.next(core);
    }
    else
    {
        bringup_setup_done(core, SETUP_FAILED);
    }
}

/**
 * broadcom_baud_done() - The chip took the new speed: the transport follows.
 * @core: the core
 * @context: unused
 * @result: how the command ended; its answer came at the old speed
 */
static void broadcom_baud_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    if (result->status != HCI_SUCCESS)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    core_want_line(core, broadcom_baud(core), FALSE, broadcom_line_done);
}

/**
 * broadcom_speed_up() - Take the line to the board's speed, then go on.
 * @core: the core
 * @next: what follows
 *
 * Where the speed is not to be changed, @next runs at once.
 */
static void broadcom_speed_up(struct Core *core, BroadcomNext next)
{
    ULONG baud = broadcom_baud(core);

    if (baud == 0)
    {
        next(core);
        return;
    }

    struct BroadcomBaud *parameters = command_new(core, BROADCOM_SET_BAUD, sizeof(*parameters));

    if (parameters == NULL)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    for (ULONG index = 0; index < sizeof(parameters->baud); index++)
    {
        parameters->baud[index] = (UBYTE)(baud >> (index * OCTET_BITS));
    }
    core->broadcom.next = next;
    command_send(core, broadcom_baud_done, NULL);
}

/**
 * broadcom_launched() - The wait for the firmware to start is over: bring the controller up on it.
 * @context: the core
 */
static void broadcom_launched(APTR context)
{
    bringup_setup_done(context, SETUP_LOADED);
}

/**
 * broadcom_launch_wait() - The line is at the speed the restarted chip uses: wait for it.
 * @core: the core
 */
static void broadcom_launch_wait(struct Core *core)
{
    timer_arm(&core->timers, &core->broadcom.timer, BROADCOM_LAUNCH_WAIT, broadcom_launched, core);
}

static void broadcom_record(struct Core *core);

/**
 * broadcom_record_done() - One of the file's commands ended.
 * @core: the core
 * @context: unused
 * @result: how it ended
 */
static void broadcom_record_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    if (result->status != HCI_SUCCESS)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    broadcom_record(core);
}

/**
 * broadcom_record() - Send the file's next command.
 * @core: the core
 *
 * After the last one the chip restarts at its power-up speed, so the line
 * goes back to it before the wait.
 */
static void broadcom_record(struct Core *core)
{
    struct BroadcomSetup *broadcom = &core->broadcom;

    if (broadcom->sent == broadcom->length)
    {
        if (broadcom_baud(core) != 0)
        {
            broadcom->next = broadcom_launch_wait;
            core_want_line(core, CORE_LINE_DEFAULT_BAUD, FALSE, broadcom_line_done);
        }
        else
        {
            broadcom_launch_wait(core);
        }
        return;
    }

    const UBYTE *record = broadcom->file + broadcom->sent;
    UWORD opcode = (UWORD)(record[0] | (record[1] << OCTET_BITS));
    ULONG size = record[2];
    UBYTE *parameters = command_new(core, opcode, size);

    if (parameters == NULL)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    core_copy(parameters, record + BROADCOM_RECORD_HEADER, size);
    broadcom->sent += BROADCOM_RECORD_HEADER + size;
    command_send(core, broadcom_record_done, NULL);
}

/**
 * broadcom_minidriver_waited() - The chip is ready for the file.
 * @context: the core
 */
static void broadcom_minidriver_waited(APTR context)
{
    broadcom_record(context);
}

/**
 * broadcom_minidriver_done() - Download Minidriver ended: wait, then send the file.
 * @core: the core
 * @context: unused
 * @result: how it ended
 */
static void broadcom_minidriver_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    if (result->status != HCI_SUCCESS)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    timer_arm(&core->timers, &core->broadcom.timer, BROADCOM_MINIDRIVER_WAIT, broadcom_minidriver_waited, core);
}

/**
 * broadcom_minidriver() - Tell the chip a patch file follows.
 * @core: the core
 */
static void broadcom_minidriver(struct Core *core)
{
    if (command_new(core, BROADCOM_DOWNLOAD_MINIDRIVER, 0) == NULL)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    command_send(core, broadcom_minidriver_done, NULL);
}

/**
 * broadcom_loaded() - What is left to do on the firmware, or on the ROM code without a file.
 * @core: the core
 *
 * The line goes to the board's speed, then the address is written.
 */
static void broadcom_loaded(struct Core *core)
{
    broadcom_speed_up(core, broadcom_address);
}

/**
 * broadcom_firmware() - The patch file arrived, or there is none.
 * @core: the core
 * @data: the file, or NULL
 * @length: its length
 *
 * A UART chip without its file is marked as degraded; a USB one is fully
 * usable on its ROM code. A file that does not hold together is not sent.
 */
static void broadcom_firmware(struct Core *core, const UBYTE *data, ULONG length)
{
    if (data == NULL || !broadcom_file_fits(data, length))
    {
        if (data != NULL || core->adapter.identity.bus != CORE_BUS_USB)
        {
            core->adapter.degraded |= CORE_DEGRADED_FIRMWARE;
        }
        broadcom_loaded(core);
        return;
    }
    core->broadcom.file = data;
    core->broadcom.length = length;
    core->broadcom.sent = 0;
    broadcom_speed_up(core, broadcom_minidriver);
}

const struct SetupModule setupBroadcom = {
    "Broadcom",
    broadcom_matches,
    broadcom_want_file,
    broadcom_firmware,
    broadcom_loaded,
};
