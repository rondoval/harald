/* SPDX-License-Identifier: MPL-2.0 */
/*
 * setup_realtek.c - the setup module for Realtek controllers.
 *
 * A Realtek controller runs its ROM code until it is given a patch. The
 * module identifies the chip by the version its ROM reports, reads the ROM
 * version, asks the platform for the firmware file and the optional config
 * file, and downloads patch and config in fragments. A controller that
 * already runs a patch reports other numbers: it is told to drop the patch
 * and is brought up again. Everything here comes from
 * docs/device-behaviour/controllers.md, section 4.1.
 *
 * Firmware files of the "Realtech" layout are handled. A missing or unfit
 * file leaves the controller on its ROM code, marked as degraded.
 */

#include "core/core_private.h"
#include "core/reader.h"

#define REALTEK_USB_VENDOR 0x0BDAu  /* Realtek's USB vendor ID */
#define REALTEK_COMPANY 0x005Du     /* Realtek's company identifier */
#define REALTEK_FRAGMENT 252u       /* data octets in one download command */
#define REALTEK_INDEX_FIRST_LAP 0x7Fu /* the index wraps to 1 after this */
#define REALTEK_INDEX_LAST 0x80u    /* set in the last fragment's index */
#define REALTEK_DROP_WAIT 200u      /* after dropping loaded firmware, before starting again */
#define REALTEK_VERSION_ANY 0xFFu   /* a chip row that matches every HCI version */
#define REALTEK_SIGNATURE_SIZE 8u   /* the file's first octets */
#define REALTEK_PROJECT_OPCODE 0x00u /* the trailer instruction that carries the project ID */
#define REALTEK_END_OPCODE 0xFFu    /* the trailer instruction that ends the list */

/* Vendor commands. */
enum RealtekOpcode : UWORD
{
    REALTEK_DOWNLOAD = 0xFC20,         /* an index octet and up to 252 data octets */
    REALTEK_READ_REGISTER = 0xFC61,    /* five octets naming a register */
    REALTEK_DROP_FIRMWARE = 0xFC66,    /* no parameters; no answer */
    REALTEK_READ_ROM_VERSION = 0xFC6D, /* no parameters; returns the status and one octet */
};

/* What the module may know about a chip. */
enum RealtekFlag : UBYTE
{
    REALTEK_CONFIG_REQUIRED = 1u << 0, /* setup fails without the config file */
};

/* A chip, by what its ROM reports. */
struct RealtekChip
{
    UWORD       lmpSubversion; /* LMP_Subversion, also the ROM family */
    UWORD       hciRevision;   /* HCI_Subversion */
    UBYTE       hciVersion;    /* HCI_Version, or REALTEK_VERSION_ANY */
    UBYTE       flags;         /* enum RealtekFlag */
    const char *stem;          /* the firmware files are <stem>_fw.bin and <stem>_config.bin */
};

/* The USB chips whose ROM numbers are known. */
static const struct RealtekChip chips[] = {
    {0x8723, 0x000B, 0x06, 0, "rtl8723b"},
    {0x8723, 0x000D, 0x08, REALTEK_CONFIG_REQUIRED, "rtl8723d"},
    {0x8821, 0x000A, 0x06, 0, "rtl8821a"},
    {0x8821, 0x000C, 0x08, 0, "rtl8821c"},
    {0x8761, 0x000A, 0x06, 0, "rtl8761a"},
    {0x8761, 0x000B, 0x0A, 0, "rtl8761bu"},
    {0x8761, 0x000E, REALTEK_VERSION_ANY, 0, "rtl8761cu"},
    {0x8822, 0x000B, 0x07, REALTEK_CONFIG_REQUIRED, "rtl8822b"},
    {0x8822, 0x000C, 0x0A, 0, "rtl8822cu"},
    {0x8852, 0x000A, 0x0B, 0, "rtl8852au"},
    {0x8852, 0x000B, 0x0B, 0, "rtl8852bu"},
    {0x8851, 0x000B, 0x0C, 0, "rtl8851bu"},
    {0x8922, 0x000A, 0x0C, 0, "rtl8922au"},
};

#define REALTEK_CHIPS (sizeof(chips) / sizeof(chips[0]))

/* A firmware file's project ID and the ROM family it is for. */
struct RealtekProject
{
    UBYTE project; /* the ID in the file's trailer */
    UWORD family;  /* the LMP_Subversion of the ROM */
};

static const struct RealtekProject projects[] = {
    {0, 0x1200},  {1, 0x8723},  {9, 0x8723},  {2, 0x8821},  {10, 0x8821}, {3, 0x8761},  {14, 0x8761},
    {51, 0x8761}, {7, 0x8703},  {8, 0x8822},  {13, 0x8822}, {18, 0x8852}, {20, 0x8852}, {25, 0x8852},
    {47, 0x8852}, {36, 0x8851}, {44, 0x8922},
};

static const UBYTE signatureFile[REALTEK_SIGNATURE_SIZE] = {'R', 'e', 'a', 'l', 't', 'e', 'c', 'h'};
static const UBYTE signatureEnd[] = {0x51, 0x04, 0xFD, 0x77};
static const UBYTE registerKeyId[] = {0x10, 0xA4, 0xAD, 0x00, 0xB0};

/**
 * realtek_matches() - Whether the controller is a Realtek one.
 * @core: the core, with the local version read
 *
 * Return: TRUE for Realtek's USB vendor ID or its company identifier.
 */
static BOOL realtek_matches(const struct Core *core)
{
    const struct CoreIdentity *identity = &core->adapter.identity;

    return (BOOL)((identity->bus == CORE_BUS_USB && identity->usbVendor == REALTEK_USB_VENDOR) ||
                  core->adapter.manufacturer == REALTEK_COMPANY);
}

/**
 * realtek_chip() - Find the chip whose ROM reports the controller's version.
 * @core: the core
 *
 * Return: its index in the table, REALTEK_CHIPS when the numbers are not a ROM's.
 */
static ULONG realtek_chip(const struct Core *core)
{
    const struct Adapter *adapter = &core->adapter;

    for (ULONG index = 0; index < REALTEK_CHIPS; index++)
    {
        const struct RealtekChip *chip = &chips[index];

        if (chip->lmpSubversion == adapter->lmpSubversion && chip->hciRevision == adapter->hciRevision &&
            (chip->hciVersion == REALTEK_VERSION_ANY || chip->hciVersion == adapter->hciVersion))
        {
            return index;
        }
    }

    return REALTEK_CHIPS;
}

/**
 * realtek_degraded() - Leave the controller on its ROM code.
 * @core: the core
 */
static void realtek_degraded(struct Core *core)
{
    core->adapter.degraded |= CORE_DEGRADED_FIRMWARE;
    bringup_setup_done(core, SETUP_CONTINUE);
}

/**
 * realtek_want() - Ask the platform for one of the chip's files.
 * @core: the core
 * @suffix: what follows the chip's stem
 */
static void realtek_want(struct Core *core, const char *suffix)
{
    char name[CORE_FILE_SIZE];
    ULONG length = core_copy_text(name, sizeof(name), chips[core->realtek.chip].stem);

    core_copy_text(name + length, (ULONG)sizeof(name) - length, suffix);
    core_want_firmware(core, name);
}

/**
 * realtek_project() - Read the project ID from a firmware file's trailer.
 * @data: the file
 * @length: its length
 *
 * The file ends with a signature; before it sits a list of instructions
 * stored back to front: an opcode, a length, then the data at lower
 * addresses.
 *
 * Return: the project ID, -1 when the trailer is malformed or has none.
 */
static LONG realtek_project(const UBYTE *data, ULONG length)
{
    if (length < sizeof(signatureEnd) ||
        !core_same_octets(data + length - sizeof(signatureEnd), signatureEnd, sizeof(signatureEnd)))
    {
        return -1;
    }

    ULONG position = length - (ULONG)sizeof(signatureEnd);

    while (position >= 2 && data[position - 1] != REALTEK_END_OPCODE)
    {
        UBYTE opcode = data[position - 1];
        ULONG size = data[position - 2];

        if (size > position - 2)
        {
            return -1;
        }
        if (opcode == REALTEK_PROJECT_OPCODE && size == 1)
        {
            return data[position - 3];
        }
        position -= 2 + size;
    }

    return -1;
}

/**
 * realtek_family_fits() - Whether a firmware file is for the chip's ROM family.
 * @core: the core
 * @data: the file
 * @length: its length
 *
 * Return: TRUE when the file's project ID names the chip's family.
 */
static BOOL realtek_family_fits(const struct Core *core, const UBYTE *data, ULONG length)
{
    LONG project = realtek_project(data, length);

    for (ULONG index = 0; index < sizeof(projects) / sizeof(projects[0]); index++)
    {
        if (projects[index].project == project)
        {
            return (BOOL)(projects[index].family == chips[core->realtek.chip].lmpSubversion);
        }
    }

    return FALSE;
}

/**
 * realtek_find_patch() - Find the chip's patch in a firmware file.
 * @core: the core
 * @data: the file
 * @length: its length
 *
 * After the signature come the firmware version, the patch count, and
 * three arrays: chip IDs, patch lengths, patch offsets. The patch for this
 * chip is the one whose chip ID is the ROM version plus one.
 *
 * Return: FALSE when the file is malformed or holds no patch for the chip.
 */
static BOOL realtek_find_patch(struct Core *core, const UBYTE *data, ULONG length)
{
    struct RealtekSetup *realtek = &core->realtek;
    struct Reader reader;
    struct Reader ids;
    struct Reader lengths;
    struct Reader offsets;

    reader_init(&reader, data, length);
    if (reader_left(&reader) < REALTEK_SIGNATURE_SIZE ||
        !core_same_octets(reader_bytes(&reader, REALTEK_SIGNATURE_SIZE), signatureFile, REALTEK_SIGNATURE_SIZE))
    {
        return FALSE;
    }

    const UBYTE *version = reader_bytes(&reader, sizeof(realtek->version));
    ULONG count = reader_le16(&reader);

    reader_sub(&reader, &ids, count * sizeof(UWORD));
    reader_sub(&reader, &lengths, count * sizeof(UWORD));
    reader_sub(&reader, &offsets, count * sizeof(ULONG));
    if (reader_failed(&reader))
    {
        return FALSE;
    }
    core_copy(realtek->version, version, sizeof(realtek->version));

    for (ULONG index = 0; index < count; index++)
    {
        ULONG chipId = reader_le16(&ids);
        ULONG patchLength = reader_le16(&lengths);
        ULONG offset = reader_le32(&offsets);

        if (chipId == realtek->romVersion + 1u)
        {
            realtek->patch = data + offset;
            realtek->patchLength = patchLength;
            return (BOOL)(patchLength >= sizeof(realtek->version) && offset <= length &&
                          patchLength <= length - offset);
        }
    }

    return FALSE;
}

/**
 * realtek_image_copy() - Copy a piece of the image to download.
 * @realtek: the module's state
 * @to: where to
 * @offset: where in the image the piece starts
 * @length: its length
 *
 * The image is the patch with its last four octets replaced by the
 * firmware version, followed by the whole config file.
 */
static void realtek_image_copy(const struct RealtekSetup *realtek, UBYTE *to, ULONG offset, ULONG length)
{
    ULONG versionAt = realtek->patchLength - (ULONG)sizeof(realtek->version);

    for (ULONG index = 0; index < length; index++)
    {
        ULONG at = offset + index;

        if (at < versionAt)
        {
            to[index] = realtek->patch[at];
        }
        else if (at < realtek->patchLength)
        {
            to[index] = realtek->version[at - versionAt];
        }
        else
        {
            to[index] = realtek->config[at - realtek->patchLength];
        }
    }
}

static void realtek_download(struct Core *core);

/**
 * realtek_fragment_done() - A download command ended.
 * @core: the core
 * @context: non-NULL for the last fragment
 * @result: how it ended; a success returns the status and the index
 */
static void realtek_fragment_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    if (result->status != HCI_SUCCESS || result->length != 2)
    {
        bringup_setup_done(core, SETUP_FAILED);
    }
    else if (context != NULL)
    {
        bringup_setup_done(core, SETUP_LOADED);
    }
    else
    {
        realtek_download(core);
    }
}

/**
 * realtek_download() - Send the next fragment of the image.
 * @core: the core
 *
 * The image goes in fragments of 252 octets, numbered 0, 1 ... 0x7F, 1 ...
 * The last has bit 7 set in its number and is sent even when it is empty.
 */
static void realtek_download(struct Core *core)
{
    struct RealtekSetup *realtek = &core->realtek;
    ULONG total = realtek->patchLength + realtek->configLength;
    ULONG number = realtek->sent / REALTEK_FRAGMENT;
    BOOL last = (BOOL)(number == total / REALTEK_FRAGMENT);
    ULONG size = last ? total - realtek->sent : REALTEK_FRAGMENT;
    UBYTE index = number == 0 ? 0 : (UBYTE)((number - 1u) % REALTEK_INDEX_FIRST_LAP + 1u);
    UBYTE *parameters = command_new(core, REALTEK_DOWNLOAD, 1u + size);

    if (parameters == NULL)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    parameters[0] = last ? (UBYTE)(index | REALTEK_INDEX_LAST) : index;
    realtek_image_copy(realtek, parameters + 1, realtek->sent, size);
    realtek->sent += size;
    command_send(core, realtek_fragment_done, last ? core : NULL);
}

/**
 * realtek_firmware() - The file asked for arrived, or there is none.
 * @core: the core
 * @data: the file, or NULL
 * @length: its length
 *
 * First the firmware file, then, unless the chip has a security key, the
 * config file; then the download starts.
 */
static void realtek_firmware(struct Core *core, const UBYTE *data, ULONG length)
{
    struct RealtekSetup *realtek = &core->realtek;

    if (!realtek->wantConfig)
    {
        if (data == NULL || !realtek_family_fits(core, data, length) || !realtek_find_patch(core, data, length))
        {
            realtek_degraded(core);
            return;
        }
        realtek->config = NULL;
        realtek->configLength = 0;
        realtek->sent = 0;
        realtek->wantConfig = TRUE;
        if (realtek->secure)
        {
            realtek_download(core);
        }
        else
        {
            realtek_want(core, "_config.bin");
        }
        return;
    }
    if (data == NULL && (chips[realtek->chip].flags & REALTEK_CONFIG_REQUIRED))
    {
        realtek_degraded(core);
        return;
    }
    realtek->config = data;
    realtek->configLength = data != NULL ? length : 0;
    realtek_download(core);
}

/**
 * realtek_key_done() - The security key ID was read: ask for the firmware file.
 * @core: the core
 * @context: unused
 * @result: how it ended; a success returns the status and the register's value
 *
 * A chip with a key takes no config file. A chip that does not answer has none.
 */
static void realtek_key_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    core->realtek.secure = (BOOL)(result->status == HCI_SUCCESS && result->length >= 2 &&
                                  result->parameters[1] != 0);
    core->realtek.wantConfig = FALSE;
    realtek_want(core, "_fw.bin");
}

/**
 * realtek_rom_version_done() - Read ROM Version ended: read the security key ID.
 * @core: the core
 * @context: unused
 * @result: how it ended; a success returns the status and the version
 */
static void realtek_rom_version_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    (void)context;
    if (result->status != HCI_SUCCESS || result->length < 2)
    {
        realtek_degraded(core);
        return;
    }
    core->realtek.romVersion = result->parameters[1];
    bringup_command(core, REALTEK_READ_REGISTER, registerKeyId, sizeof(registerKeyId), realtek_key_done);
}

/**
 * realtek_dropped() - The wait after dropping loaded firmware is over.
 * @context: the core
 */
static void realtek_dropped(APTR context)
{
    bringup_setup_done(context, SETUP_AGAIN);
}

/**
 * realtek_drop() - Tell a controller that runs a patch to drop it.
 * @core: the core
 *
 * The controller does not answer; after a wait the bring-up starts again
 * and the ROM reports its own numbers.
 */
static void realtek_drop(struct Core *core)
{
    if (command_new(core, REALTEK_DROP_FIRMWARE, 0) == NULL)
    {
        bringup_setup_done(core, SETUP_FAILED);
        return;
    }
    command_set_unanswered(core);
    command_send(core, NULL, NULL);
    core->realtek.dropped = TRUE;
    timer_arm(&core->timers, &core->bringup.timer, REALTEK_DROP_WAIT, realtek_dropped, core);
}

/**
 * realtek_start() - Run the module.
 * @core: the core, with the local version read
 *
 * Numbers that are no ROM's mean a patch is loaded: it is dropped, once.
 * If the numbers are still unknown after that, the chip is used as it is.
 */
static void realtek_start(struct Core *core)
{
    ULONG chip = realtek_chip(core);

    if (chip == REALTEK_CHIPS)
    {
        if (core->realtek.dropped)
        {
            bringup_setup_done(core, SETUP_CONTINUE);
        }
        else
        {
            realtek_drop(core);
        }
        return;
    }
    core->realtek.chip = (UBYTE)chip;
    bringup_command(core, REALTEK_READ_ROM_VERSION, NULL, 0, realtek_rom_version_done);
}

const struct SetupModule setupRealtek = {
    "Realtek",
    realtek_matches,
    realtek_start,
    realtek_firmware,
    NULL,
};
