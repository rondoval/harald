/* SPDX-License-Identifier: MPL-2.0 */
/*
 * device.c - btuart.device: the resident structure and the device's
 * vectors (btuart.h).
 *
 * Initialisation reads the board's Bluetooth controller from the device
 * tree and lists it in the transport registry; a board without one, or
 * with one the device does not drive, does not get the device at all. The
 * controller itself is touched only while its unit is open.
 */

#include <exec/errors.h>
#include <exec/resident.h>
#include <proto/exec.h>

#include <debug.h>

#include "transport/btuart/btuart.h"

#define DEVICE_PRIORITY 0      /* the resident structure's priority */
#define GIC400_VERSION 1       /* the oldest gic400.library that adds interrupt servers */

extern const struct Resident btuartResident;

LONG doNotExecute(void);

/**
 * doNotExecute() - Refuse to run as a program; offset 0 of the module.
 *
 * Return: -1.
 */
LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
    return -1;
}

extern const UBYTE endOfCode; /* end of the module, from the layout script */
static const char deviceName[] = LIBRARY_NAME;
static const char deviceIdString[] = LIBRARY_IDSTRING;
static const APTR initTable[4];

const struct Resident btuartResident __attribute__((used, section(".text.modhdr"))) = {
    RTC_MATCHWORD,
    (struct Resident *)&btuartResident,
    (APTR)&endOfCode,
    RTF_AUTOINIT,
    HARALD_VERSION,
    NT_DEVICE,
    DEVICE_PRIORITY,
    (char *)deviceName,
    (char *)deviceIdString,
    (APTR)initTable,
};

/**
 * device_free() - Free the device base with its vector table.
 * @base: the device base
 */
static void device_free(struct BtuartBase *base)
{
    struct ExecBase *SysBase = base->sysBase;
    ULONG negativeSize = base->device.dd_Library.lib_NegSize;

    if (base->gic400Base != NULL)
    {
        CloseLibrary(base->gic400Base);
    }
    FreeMem((UBYTE *)base - negativeSize, negativeSize + base->device.dd_Library.lib_PosSize);
}

/**
 * DevInit() - Initialise the device base made by MakeLibrary().
 * @device: the new device base (D0)
 * @segList: the module's segment list (A0)
 * @SysBase: exec.library (A6)
 *
 * gic400.library is opened only once the device tree has named a
 * controller, so a machine without one never loads it.
 *
 * Return: the device base; NULL when the board has no controller the
 * device drives, or without gic400.library.
 */
static struct Device *DevInit(struct Device *device asm("d0"), BPTR segList asm("a0"),
                              struct ExecBase *SysBase asm("a6"))
{
    struct BtuartBase *base = (struct BtuartBase *)device;

    base->sysBase = SysBase;
    base->segList = segList;
    base->device.dd_Library.lib_Revision = HARALD_REVISION;
    base->unit.base = base;
    /* The board first: on a machine without the device tree (not Emu68),
     * gic400.library is never loaded, since an old copy of it does not
     * survive its own initialisation there. */
    base->gic400Base = NULL;
    if (!board_find(SysBase, &base->board) ||
        (base->gic400Base = OpenLibrary((CONST_STRPTR) "gic400.library", GIC400_VERSION)) == NULL ||
        !hcit_registry_add(SysBase, deviceName, BTUART_UNIT))
    {
        Kprintf("[btuart] not started\n");
        device_free(base);
        return NULL;
    }

    return device;
}

/**
 * DevExpunge() - Remove the device from the system once nobody has it open.
 * @base: the device base (A6)
 *
 * Called under Forbid().
 *
 * Return: the segment list to unload, 0 while the device is still open.
 */
static BPTR DevExpunge(struct BtuartBase *base asm("a6"))
{
    struct ExecBase *SysBase = base->sysBase;

    if (base->device.dd_Library.lib_OpenCnt > 0)
    {
        base->device.dd_Library.lib_Flags |= LIBF_DELEXP;
        return 0;
    }

    BPTR segList = base->segList;

    hcit_registry_remove(SysBase, deviceName, BTUART_UNIT);
    Remove(&base->device.dd_Library.lib_Node);
    device_free(base);

    return segList;
}

/**
 * DevOpen() - Open the controller's unit for one stack.
 * @request: the opener's request (A1)
 * @unitNumber: the unit asked for (D0)
 * @flags: unused (D1)
 * @base: the device base (A6)
 *
 * The unit is exclusive. Any other unit number fails; opening
 * HCIT_UNIT_NONE is how a stack has the device loaded.
 */
static void DevOpen(struct IOStdReq *request asm("a1"), ULONG unitNumber asm("d0"), ULONG flags asm("d1"),
                    struct BtuartBase *base asm("a6"))
{
    BYTE error = 0;

    (void)flags;
    base->device.dd_Library.lib_OpenCnt++;
    if (unitNumber != BTUART_UNIT)
    {
        error = IOERR_OPENFAIL;
    }
    else if (base->unit.open)
    {
        error = IOERR_UNITBUSY;
    }
    else if (!unit_open(&base->unit))
    {
        error = IOERR_OPENFAIL;
    }

    request->io_Error = error;
    if (error != 0)
    {
        request->io_Device = NULL;
        request->io_Unit = NULL;
        base->device.dd_Library.lib_OpenCnt--;
        return;
    }
    request->io_Unit = (struct Unit *)&base->unit;
    request->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    base->device.dd_Library.lib_Flags &= (UBYTE)~LIBF_DELEXP;
}

/**
 * DevClose() - Close the unit.
 * @request: the opener's request (A1)
 * @base: the device base (A6)
 *
 * Return: the segment list when a delayed expunge can now happen, else 0.
 */
static BPTR DevClose(struct IOStdReq *request asm("a1"), struct BtuartBase *base asm("a6"))
{
    unit_close(&base->unit);
    request->io_Device = NULL;
    request->io_Unit = NULL;
    base->device.dd_Library.lib_OpenCnt--;
    if (base->device.dd_Library.lib_OpenCnt == 0 && (base->device.dd_Library.lib_Flags & LIBF_DELEXP))
    {
        return DevExpunge(base);
    }

    return 0;
}

/**
 * DevReserved() - The reserved vector.
 *
 * Return: 0.
 */
static ULONG DevReserved(void)
{
    return 0;
}

/**
 * DevBeginIO() - Start one request.
 * @request: the request (A1)
 * @base: the device base (A6)
 */
static void DevBeginIO(struct IOStdReq *request asm("a1"), struct BtuartBase *base asm("a6"))
{
    request_begin(&base->unit, request);
}

/**
 * DevAbortIO() - Return a request that waits.
 * @request: the request (A1)
 * @base: the device base (A6)
 *
 * Return: 0.
 */
static LONG DevAbortIO(struct IOStdReq *request asm("a1"), struct BtuartBase *base asm("a6"))
{
    request_abort(&base->unit, request);

    return 0;
}

static const APTR deviceVectors[] = {
    (APTR)DevOpen, (APTR)DevClose, (APTR)DevExpunge, (APTR)DevReserved, (APTR)DevBeginIO, (APTR)DevAbortIO, (APTR)-1,
};

static const APTR initTable[4] = {
    (APTR)sizeof(struct BtuartBase),
    (APTR)deviceVectors,
    NULL,
    (APTR)DevInit,
};
