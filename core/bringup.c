/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bringup.c - controller bring-up: one restartable state machine.
 *
 * A table of steps, run in order, one command each:
 *
 *   1. Reset, wait, and read the version. The setup module is chosen now,
 *      from the attach identity and the version.
 *   2. The module runs. After a firmware load the machine starts again from
 *      Reset and reads everything afresh.
 *   3. Features and supported commands are read; each further command is
 *      sent only if the controller has what it needs. A step is fatal or
 *      optional.
 *   4. The wanted state is replayed: name, class of device, scan mode.
 *
 * A fatal failure starts the bring-up again, a bounded number of times.
 */

#include "core/core_private.h"

#define OCTET_BITS 8u                   /* bits in an octet */
#define BRINGUP_RESET_WAIT 100u         /* ms after Reset completes, before the next command */
#define CONNECTION_ACCEPT_TIMEOUT 0x7D00u /* 20 s in slots: how long a connection request waits for us */

/* Event mask before the feature-dependent events: everything up to
 * Page Scan Repetition Mode Change. Two reserved bits of the second octet
 * are set on purpose: one controller family ignores the command otherwise. */
static const UBYTE eventMaskBase[HCI_EVENT_MASK_SIZE] = {0xFF, 0xFF, 0xFB, 0xFF, 0x00, 0x00, 0x00, 0x00};

/* What a step is. */
enum BringupFlag : UBYTE
{
    BRINGUP_FATAL = 1u << 0, /* its failure fails the bring-up */
    BRINGUP_SETUP = 1u << 1, /* not a command: the setup module runs here */
};

/* One step: a command, when it is sent and what is done with its answer. */
struct BringupStep
{
    UWORD opcode;                                                     /* the command */
    UBYTE length;                                                     /* its parameters' length */
    UBYTE returned;                                                   /* the fewest return octets a success has */
    UBYTE flags;                                                      /* enum BringupFlag */
    BOOL (*wanted)(const struct Core *core);                          /* NULL: always */
    void (*build)(const struct Core *core, UBYTE *parameters);        /* NULL: no parameters */
    BOOL (*result)(struct Core *core, const UBYTE *returned);         /* NULL: nothing to keep; FALSE: unusable */
};

static void bringup_run(struct Core *core);

/**
 * result_version() - Keep what Read Local Version Information returned.
 * @core: the core
 * @returned: struct HciLocalVersion
 *
 * Return: TRUE.
 */
static BOOL result_version(struct Core *core, const UBYTE *returned)
{
    const struct HciLocalVersion *version = (const struct HciLocalVersion *)returned;

    core->adapter.hciVersion = version->hciVersion;
    core->adapter.hciRevision = le16(version->hciSubversion);
    core->adapter.lmpVersion = version->lmpVersion;
    core->adapter.manufacturer = le16(version->company);
    core->adapter.lmpSubversion = le16(version->lmpSubversion);

    return TRUE;
}

/**
 * wanted_commands() - Read Local Supported Commands exists from version 1.2.
 * @core: the core
 *
 * Return: TRUE when the controller is newer than 1.1.
 */
static BOOL wanted_commands(const struct Core *core)
{
    return (BOOL)(core->adapter.hciVersion > HCI_VERSION_1_1);
}

/**
 * result_commands() - Keep the supported commands.
 * @core: the core
 * @returned: struct HciLocalCommands
 *
 * Return: TRUE.
 */
static BOOL result_commands(struct Core *core, const UBYTE *returned)
{
    const struct HciLocalCommands *commands = (const struct HciLocalCommands *)returned;

    core_copy(core->adapter.commands, commands->commands, sizeof(core->adapter.commands));

    return TRUE;
}

/**
 * result_features() - Keep page 0 of the features.
 * @core: the core
 * @returned: struct HciLocalFeatures
 *
 * Return: FALSE for a controller without BR/EDR, which is not driven yet.
 */
static BOOL result_features(struct Core *core, const UBYTE *returned)
{
    const struct HciLocalFeatures *features = (const struct HciLocalFeatures *)returned;

    core_copy(core->adapter.features[0], features->features, HCI_FEATURES_SIZE);

    return (BOOL)!core_has_feature(core, HCI_FEATURE_BREDR_NOT_SUPPORTED);
}

/**
 * wanted_extended_features() - Whether the controller has feature pages past 0.
 * @core: the core
 *
 * Return: TRUE when it has.
 */
static BOOL wanted_extended_features(const struct Core *core)
{
    return core_has_feature(core, HCI_FEATURE_EXTENDED_FEATURES);
}

/**
 * build_extended_features() - Ask for feature page 1.
 * @core: the core
 * @parameters: the page number
 */
static void build_extended_features(const struct Core *core, UBYTE *parameters)
{
    (void)core;
    parameters[0] = 1;
}

/**
 * result_extended_features() - Keep feature page 1.
 * @core: the core
 * @returned: struct HciLocalExtendedFeatures
 *
 * Return: TRUE.
 */
static BOOL result_extended_features(struct Core *core, const UBYTE *returned)
{
    const struct HciLocalExtendedFeatures *features = (const struct HciLocalExtendedFeatures *)returned;

    if (features->page == 1)
    {
        core_copy(core->adapter.features[1], features->features, HCI_FEATURES_SIZE);
    }

    return TRUE;
}

/**
 * result_address() - Keep the controller's address.
 * @core: the core
 * @returned: struct HciLocalAddress
 *
 * Return: TRUE.
 */
static BOOL result_address(struct Core *core, const UBYTE *returned)
{
    const struct HciLocalAddress *address = (const struct HciLocalAddress *)returned;

    core_copy(core->adapter.address.octets, address->address, HCI_ADDRESS_SIZE);

    return TRUE;
}

/**
 * result_buffer_size() - Keep the ACL buffer sizes.
 * @core: the core
 * @returned: struct HciBufferSize
 *
 * Return: FALSE when the controller reports no room for ACL data.
 */
static BOOL result_buffer_size(struct Core *core, const UBYTE *returned)
{
    const struct HciBufferSize *size = (const struct HciBufferSize *)returned;

    core->adapter.aclLength = le16(size->aclLength);
    core->adapter.aclPackets = le16(size->aclPackets);

    return (BOOL)(core->adapter.aclLength != 0 && core->adapter.aclPackets != 0);
}

/**
 * mask_set() - Set one bit of an event mask.
 * @mask: the mask
 * @bit: an enum HciEventMaskBit
 */
static void mask_set(UBYTE *mask, ULONG bit)
{
    mask[bit / OCTET_BITS] |= (UBYTE)(1u << (bit % OCTET_BITS));
}

/**
 * wanted_le() - The LE steps run on a controller that does LE.
 * @core: the core
 *
 * Return: TRUE when the controller has the feature.
 */
static BOOL wanted_le(const struct Core *core)
{
    return core_has_feature(core, HCI_FEATURE_LE);
}

/**
 * build_le_host() - Write LE Host Support: on.
 * @core: the core
 * @parameters: struct HciWriteLeHostSupport
 */
static void build_le_host(const struct Core *core, UBYTE *parameters)
{
    struct HciWriteLeHostSupport *support = (struct HciWriteLeHostSupport *)parameters;

    (void)core;
    support->supported = 1;
}

/**
 * result_le_buffer_size() - Keep the LE buffer sizes: with them LE is usable.
 * @core: the core
 * @returned: struct HciLeBufferSize
 *
 * Return: TRUE.
 */
static BOOL result_le_buffer_size(struct Core *core, const UBYTE *returned)
{
    const struct HciLeBufferSize *size = (const struct HciLeBufferSize *)returned;

    core->adapter.leLength = le16(size->aclLength);
    core->adapter.lePackets = size->aclPackets;
    core->adapter.le = TRUE;

    return TRUE;
}

/**
 * build_le_event_mask() - The LE events the core handles.
 * @core: the core
 * @parameters: the LE_Event_Mask
 */
static void build_le_event_mask(const struct Core *core, UBYTE *parameters)
{
    (void)core;
    mask_set(parameters, HCI_LE_MASK_CONNECTION_COMPLETE);
    mask_set(parameters, HCI_LE_MASK_ADVERTISING_REPORT);
    mask_set(parameters, HCI_LE_MASK_LONG_TERM_KEY_REQUEST);
}

/**
 * wanted_event_mask() - Set Event Mask is not sent to a 1.1 controller: some reject any mask.
 * @core: the core
 *
 * Return: TRUE from version 1.2.
 */
static BOOL wanted_event_mask(const struct Core *core)
{
    return (BOOL)(core->adapter.hciVersion >= HCI_VERSION_1_2);
}

/**
 * build_event_mask() - The events wanted: the base, and those the features add.
 * @core: the core
 * @parameters: the Event_Mask
 */
static void build_event_mask(const struct Core *core, UBYTE *parameters)
{
    static const UBYTE pairing[] = {
        HCI_MASK_IO_CAPABILITY_REQUEST,     HCI_MASK_IO_CAPABILITY_RESPONSE,
        HCI_MASK_USER_CONFIRMATION_REQUEST, HCI_MASK_USER_PASSKEY_REQUEST,
        HCI_MASK_SIMPLE_PAIRING_COMPLETE,   HCI_MASK_USER_PASSKEY_NOTIFICATION,
        HCI_MASK_REMOTE_HOST_FEATURES,
    };

    core_copy(parameters, eventMaskBase, sizeof(eventMaskBase));
    if (core_has_feature(core, HCI_FEATURE_INQUIRY_RSSI))
    {
        mask_set(parameters, HCI_MASK_INQUIRY_RESULT_WITH_RSSI);
    }
    if (core_has_feature(core, HCI_FEATURE_EXTENDED_FEATURES))
    {
        mask_set(parameters, HCI_MASK_REMOTE_EXTENDED_FEATURES);
    }
    if (core_has_feature(core, HCI_FEATURE_EXTENDED_INQUIRY))
    {
        mask_set(parameters, HCI_MASK_EXTENDED_INQUIRY_RESULT);
    }
    for (ULONG index = 0; index < sizeof(pairing) && core_has_feature(core, HCI_FEATURE_SIMPLE_PAIRING); index++)
    {
        mask_set(parameters, pairing[index]);
    }
    if (core_has_feature(core, HCI_FEATURE_LE))
    {
        mask_set(parameters, HCI_MASK_ENCRYPTION_KEY_REFRESH);
        mask_set(parameters, HCI_MASK_LE_META);
    }
}

/**
 * wanted_simple_pairing() - Whether the controller can pair simply.
 * @core: the core
 *
 * Return: TRUE when it has Secure Simple Pairing.
 */
static BOOL wanted_simple_pairing(const struct Core *core)
{
    return core_has_feature(core, HCI_FEATURE_SIMPLE_PAIRING);
}

/**
 * build_on() - A single octet that turns something on.
 * @core: the core
 * @parameters: the octet
 */
static void build_on(const struct Core *core, UBYTE *parameters)
{
    (void)core;
    parameters[0] = 1;
}

/**
 * wanted_inquiry_mode() - Whether inquiry results can carry more than the standard form.
 * @core: the core
 *
 * Return: TRUE when the controller reports RSSI with inquiry results.
 */
static BOOL wanted_inquiry_mode(const struct Core *core)
{
    return core_has_feature(core, HCI_FEATURE_INQUIRY_RSSI);
}

/**
 * build_inquiry_mode() - The richest inquiry result the controller has.
 * @core: the core
 * @parameters: the Inquiry_Mode
 */
static void build_inquiry_mode(const struct Core *core, UBYTE *parameters)
{
    parameters[0] = core_has_feature(core, HCI_FEATURE_EXTENDED_INQUIRY) ? HCI_INQUIRY_MODE_EXTENDED
                                                                         : HCI_INQUIRY_MODE_RSSI;
}

/**
 * wanted_link_policy() - Whether Write Default Link Policy Settings is supported.
 * @core: the core
 *
 * Return: TRUE when it is.
 */
static BOOL wanted_link_policy(const struct Core *core)
{
    return core_has_command(core, HCI_SUPPORTED_WRITE_DEFAULT_LINK_POLICY);
}

/**
 * build_link_policy() - Allow the modes the controller has.
 * @core: the core
 * @parameters: the Default_Link_Policy_Settings
 */
static void build_link_policy(const struct Core *core, UBYTE *parameters)
{
    UWORD policy = 0;

    if (core_has_feature(core, HCI_FEATURE_ROLE_SWITCH))
    {
        policy |= HCI_LINK_POLICY_ROLE_SWITCH;
    }
    if (core_has_feature(core, HCI_FEATURE_SNIFF))
    {
        policy |= HCI_LINK_POLICY_SNIFF;
    }
    parameters[0] = (UBYTE)policy;
    parameters[1] = (UBYTE)(policy >> OCTET_BITS);
}

/**
 * build_accept_timeout() - The connection accept timeout.
 * @core: the core
 * @parameters: the Connection_Accept_Timeout
 */
static void build_accept_timeout(const struct Core *core, UBYTE *parameters)
{
    (void)core;
    parameters[0] = (UBYTE)CONNECTION_ACCEPT_TIMEOUT;
    parameters[1] = (UBYTE)(CONNECTION_ACCEPT_TIMEOUT >> OCTET_BITS);
}

/**
 * build_name() - The wanted local name, padded with zeros.
 * @core: the core
 * @parameters: the Local_Name
 */
static void build_name(const struct Core *core, UBYTE *parameters)
{
    for (ULONG index = 0; index < HCI_NAME_SIZE && core->wanted.name[index] != '\0'; index++)
    {
        parameters[index] = (UBYTE)core->wanted.name[index];
    }
}

/**
 * build_class() - The wanted class of device.
 * @core: the core
 * @parameters: the Class_Of_Device
 */
static void build_class(const struct Core *core, UBYTE *parameters)
{
    core_copy(parameters, core->wanted.classOfDevice, HCI_CLASS_SIZE);
}

/**
 * wanted_extended_response() - Whether the controller sends an extended inquiry response.
 * @core: the core
 *
 * Return: TRUE when it does.
 */
static BOOL wanted_extended_response(const struct Core *core)
{
    return core_has_feature(core, HCI_FEATURE_EXTENDED_INQUIRY);
}

/**
 * build_extended_response() - The extended inquiry response: the local name.
 * @core: the core
 * @parameters: struct HciWriteExtendedInquiryResponse
 *
 * A name too long for the response is cut and marked as shortened.
 */
static void build_extended_response(const struct Core *core, UBYTE *parameters)
{
    struct HciWriteExtendedInquiryResponse *response = (struct HciWriteExtendedInquiryResponse *)parameters;
    const ULONG room = HCI_EIR_SIZE - 2u;
    ULONG length = 0;

    while (core->wanted.name[length] != '\0')
    {
        length++;
    }

    UBYTE type = length > room ? HCI_DATA_SHORTENED_NAME : HCI_DATA_COMPLETE_NAME;

    if (length > room)
    {
        length = room;
    }
    response->response[0] = (UBYTE)(length + 1u);
    response->response[1] = type;
    core_copy(&response->response[2], core->wanted.name, length);
}

/**
 * build_scan() - The wanted scan mode.
 * @core: the core
 * @parameters: the Scan_Enable
 */
static void build_scan(const struct Core *core, UBYTE *parameters)
{
    parameters[0] = core->wanted.scan;
}

/* The steps, in the order they run. */
static const struct BringupStep steps[] = {
    {HCI_RESET, 0, 1, BRINGUP_FATAL, NULL, NULL, NULL},
    {HCI_READ_LOCAL_VERSION_INFORMATION, 0, sizeof(struct HciLocalVersion), BRINGUP_FATAL, NULL, NULL,
     result_version},
    {HCI_NO_OPERATION, 0, 0, BRINGUP_SETUP, NULL, NULL, NULL},
    {HCI_READ_LOCAL_SUPPORTED_COMMANDS, 0, sizeof(struct HciLocalCommands), 0, wanted_commands, NULL,
     result_commands},
    {HCI_READ_LOCAL_SUPPORTED_FEATURES, 0, sizeof(struct HciLocalFeatures), BRINGUP_FATAL, NULL, NULL,
     result_features},
    {HCI_READ_LOCAL_EXTENDED_FEATURES, 1, sizeof(struct HciLocalExtendedFeatures), 0, wanted_extended_features,
     build_extended_features, result_extended_features},
    {HCI_READ_BD_ADDR, 0, sizeof(struct HciLocalAddress), BRINGUP_FATAL, NULL, NULL, result_address},
    {HCI_READ_BUFFER_SIZE, 0, sizeof(struct HciBufferSize), BRINGUP_FATAL, NULL, NULL, result_buffer_size},
    {HCI_WRITE_LE_HOST_SUPPORT, sizeof(struct HciWriteLeHostSupport), 1, 0, wanted_le, build_le_host, NULL},
    {HCI_LE_READ_BUFFER_SIZE, 0, sizeof(struct HciLeBufferSize), 0, wanted_le, NULL, result_le_buffer_size},
    {HCI_LE_SET_EVENT_MASK, HCI_LE_EVENT_MASK_SIZE, 1, 0, wanted_le, build_le_event_mask, NULL},
    {HCI_WRITE_SIMPLE_PAIRING_MODE, 1, 1, 0, wanted_simple_pairing, build_on, NULL},
    {HCI_SET_EVENT_MASK, HCI_EVENT_MASK_SIZE, 1, BRINGUP_FATAL, wanted_event_mask, build_event_mask, NULL},
    {HCI_WRITE_INQUIRY_MODE, 1, 1, 0, wanted_inquiry_mode, build_inquiry_mode, NULL},
    {HCI_WRITE_DEFAULT_LINK_POLICY_SETTINGS, 2, 1, 0, wanted_link_policy, build_link_policy, NULL},
    {HCI_WRITE_CONNECTION_ACCEPT_TIMEOUT, 2, 1, 0, NULL, build_accept_timeout, NULL},
    {HCI_WRITE_LOCAL_NAME, HCI_NAME_SIZE, 1, 0, NULL, build_name, NULL},
    {HCI_WRITE_CLASS_OF_DEVICE, HCI_CLASS_SIZE, 1, 0, NULL, build_class, NULL},
    {HCI_WRITE_EXTENDED_INQUIRY_RESPONSE, sizeof(struct HciWriteExtendedInquiryResponse), 1, 0,
     wanted_extended_response, build_extended_response, NULL},
    {HCI_WRITE_SCAN_ENABLE, 1, 1, 0, NULL, build_scan, NULL},
};

#define BRINGUP_STEPS (sizeof(steps) / sizeof(steps[0]))

/* The setup modules, in the order they are asked. */
static const struct SetupModule *const setupModules[] = {
    &setupRealtek,
    &setupBroadcom,
};

/**
 * bringup_queue() - Queue a step's command.
 * @core: the core
 * @step: the step
 * @done: what runs when the command ends, or NULL
 *
 * Return: FALSE when the command queue is full.
 */
static BOOL bringup_queue(struct Core *core, const struct BringupStep *step, CommandDone done)
{
    UBYTE *parameters = command_new(core, step->opcode, step->length);

    if (parameters == NULL)
    {
        return FALSE;
    }
    if (step->build != NULL)
    {
        step->build(core, parameters);
    }
    command_send(core, done, NULL);

    return TRUE;
}

/**
 * bringup_finished() - The last step is done: the controller runs.
 * @core: the core
 */
static void bringup_finished(struct Core *core)
{
    static const UBYTE none[HCI_ADDRESS_SIZE];

    if (core_same_address(core->adapter.address.octets, none))
    {
        core->adapter.degraded |= CORE_DEGRADED_ADDRESS;
    }
    core->bringup.attempts = 0;
    acl_reset(core);
    core_set_state(core, CORE_STATE_RUNNING);
}

/**
 * bringup_reset_waited() - The wait after Reset is over: run the next step.
 * @context: the core
 *
 * A controller can answer Reset before it is ready for the next command
 * (seen on a BCM4345C0 on a UART, just powered up). Every controller is
 * given the wait, since the chip is not known before Reset.
 */
static void bringup_reset_waited(APTR context)
{
    bringup_run(context);
}

/**
 * bringup_step_done() - A step's command ended.
 * @core: the core
 * @context: unused
 * @result: how it ended
 */
static void bringup_step_done(struct Core *core, APTR context, const struct CommandResult *result)
{
    const struct BringupStep *step = &steps[core->bringup.step];
    BOOL usable = (BOOL)(result->status == HCI_SUCCESS && result->length >= step->returned);

    (void)context;
    if (usable && step->result != NULL)
    {
        usable = step->result(core, result->parameters);
    }
    if (!usable && (step->flags & BRINGUP_FATAL))
    {
        core_controller_failed(core);
        return;
    }
    core->bringup.step++;
    if (step->opcode == HCI_RESET)
    {
        timer_arm(&core->timers, &core->bringup.timer, BRINGUP_RESET_WAIT, bringup_reset_waited, core);
        return;
    }
    bringup_run(core);
}

/**
 * bringup_setup() - The setup step: choose the module and run it.
 * @core: the core
 *
 * On the firmware a module loaded, the module is not chosen again: what it
 * has to do there runs, if anything.
 *
 * Return: TRUE when a module runs; bringup_setup_done() carries on.
 */
static BOOL bringup_setup(struct Core *core)
{
    if (core->bringup.setupDone)
    {
        if (core->bringup.module == NULL || core->bringup.module->loaded == NULL)
        {
            return FALSE;
        }
        core->bringup.module->loaded(core);
        return TRUE;
    }
    core->bringup.module = NULL;
    for (ULONG index = 0; index < sizeof(setupModules) / sizeof(setupModules[0]); index++)
    {
        if (setupModules[index]->matches(core))
        {
            core->bringup.module = setupModules[index];
            core->bringup.module->start(core);
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * bringup_run() - Run the steps from the current one until a command is under way.
 * @core: the core
 */
static void bringup_run(struct Core *core)
{
    while (core->bringup.step < BRINGUP_STEPS)
    {
        const struct BringupStep *step = &steps[core->bringup.step];

        if (step->flags & BRINGUP_SETUP)
        {
            if (bringup_setup(core))
            {
                return;
            }
        }
        else if (step->wanted == NULL || step->wanted(core))
        {
            if (!bringup_queue(core, step, bringup_step_done))
            {
                core_controller_failed(core);
            }
            return;
        }
        core->bringup.step++;
    }
    bringup_finished(core);
}

/**
 * bringup_powered() - The controller was switched off and on: run the steps.
 * @core: the core
 * @done: FALSE when the transport could not
 */
static void bringup_powered(struct Core *core, BOOL done)
{
    if (done)
    {
        bringup_run(core);
    }
    else
    {
        core_controller_failed(core);
    }
}

/**
 * bringup_start() - Bring the controller up from Reset.
 * @core: the core, torn down
 *
 * Each start counts as an attempt until one succeeds; past the limit the
 * controller is given up. Where the transport can switch the controller
 * off and on it does so first: a controller on a line keeps the speed the
 * last bring-up left it at, and only its power-up speed is known.
 */
void bringup_start(struct Core *core)
{
    struct CoreIdentity identity = core->adapter.identity;

    if (core->bringup.attempts >= CORE_BRINGUP_ATTEMPTS_MAX)
    {
        core_set_state(core, CORE_STATE_FAILED);
        return;
    }
    core->bringup.attempts++;
    core->bringup.step = 0;
    core->bringup.setupDone = FALSE;
    core->bringup.module = NULL;
    core->realtek.dropped = FALSE;

    UBYTE state = core->adapter.state;

    core_clear(&core->adapter, sizeof(core->adapter));
    core->adapter.identity = identity;
    core->adapter.state = state;
    core_set_state(core, CORE_STATE_STARTING);
    if (identity.line & CORE_LINE_POWER)
    {
        core_want_line(core, CORE_LINE_DEFAULT_BAUD, TRUE, bringup_powered);
    }
    else
    {
        bringup_run(core);
    }
}

/**
 * bringup_setup_done() - The setup module ended.
 * @core: the core
 * @result: an enum SetupResult
 */
void bringup_setup_done(struct Core *core, UBYTE result)
{
    core_post(core, CORE_EVENT_FIRMWARE_DONE, 0, 0);
    if (result == SETUP_FAILED)
    {
        core_controller_failed(core);
        return;
    }
    if (result == SETUP_NOTHING)
    {
        core->bringup.step++;
    }
    else
    {
        core->bringup.setupDone = (BOOL)(result == SETUP_LOADED);
        core->bringup.step = 0;
    }
    bringup_run(core);
}

/**
 * bringup_replay() - Send one step's command again, outside bring-up.
 * @core: the core, running
 * @opcode: the step's command
 */
static void bringup_replay(struct Core *core, UWORD opcode)
{
    for (ULONG index = 0; index < BRINGUP_STEPS; index++)
    {
        const struct BringupStep *step = &steps[index];

        if (step->opcode == opcode && (step->wanted == NULL || step->wanted(core)))
        {
            (void)bringup_queue(core, step, NULL);
        }
    }
}

/**
 * bringup_write_name() - The wanted name changed: write it.
 * @core: the core, running
 */
void bringup_write_name(struct Core *core)
{
    bringup_replay(core, HCI_WRITE_LOCAL_NAME);
    bringup_replay(core, HCI_WRITE_EXTENDED_INQUIRY_RESPONSE);
}

/**
 * bringup_write_class() - The wanted class of device changed: write it.
 * @core: the core, running
 */
void bringup_write_class(struct Core *core)
{
    bringup_replay(core, HCI_WRITE_CLASS_OF_DEVICE);
}

/**
 * bringup_write_scan() - The wanted scan mode changed: write it.
 * @core: the core, running
 */
void bringup_write_scan(struct Core *core)
{
    bringup_replay(core, HCI_WRITE_SCAN_ENABLE);
}
