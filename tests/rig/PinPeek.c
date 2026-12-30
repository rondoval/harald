/* SPDX-License-Identifier: MPL-2.0 */
/*
 * PinPeek - a rig that prints what every GPIO pin of a BCM2711 (Pi 4, CM4)
 * is set to, read from the pin controller's registers:
 *
 *     PinPeek >RAM:pins.txt
 *
 * One line per pin: its function select code (0 input, 1 output, 4 to 7
 * alternate functions 0 to 3, 3 and 2 alternate functions 4 and 5) and its
 * pull resistor (0 none, 1 up, 2 down), then the registers around the pull
 * registers as they are.  It changes nothing.
 *
 * Run before btuart.device is loaded, it shows how the Pi's firmware left
 * the pins of the Bluetooth UART.
 */

#include <devtree.h>
#include <exec/types.h>
#include <iomem.h>
#include <proto/devicetree.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>

#define PIN_COUNT 58u             /* the pins the BCM2711 has */
#define FUNCTION_REGISTER 0x00u   /* GPFSEL0, the first function select register */
#define FUNCTION_PINS 10u         /* pins in one function select register */
#define FUNCTION_BITS 3u          /* bits of one pin there */
#define FUNCTION_MASK 0x7u        /* a function select code */
#define PULL_REGISTER 0xE4u       /* GPIO_PUP_PDN_CNTRL_REG0, the first pull register */
#define PULL_PINS 16u             /* pins in one pull register */
#define PULL_BITS 2u              /* bits of one pin there */
#define PULL_MASK 0x3u            /* a pull code */
#define REGISTER_SIZE 4u          /* octets in a register */
#define RAW_FIRST 0xC0u           /* the first register printed as it is */
#define RAW_LAST 0xF0u            /* the last */

APTR DeviceTreeBase; /* devicetree.resource */

/**
 * pin_field() - Read one pin's field from a row of registers.
 * @registers: the pin controller's registers
 * @first: the offset of the row's first register
 * @pins: pins in one register
 * @bits: bits of one pin
 * @mask: the field's mask
 * @pin: the pin
 *
 * Return: the field.
 */
static ULONG pin_field(const UBYTE *registers, ULONG first, ULONG pins, ULONG bits, ULONG mask, ULONG pin)
{
    ULONG value = mmio_read32(registers + first + (pin / pins) * REGISTER_SIZE);

    return (value >> ((pin % pins) * bits)) & mask;
}

/**
 * main() - Print every pin's function and pull.
 *
 * Return: RETURN_OK, or RETURN_FAIL when the pin controller is not found.
 */
int main(void)
{
    DeviceTreeBase = OpenResource((CONST_STRPTR) "devicetree.resource");
    if (DeviceTreeBase == NULL)
    {
        printf("no devicetree.resource\n");
        return RETURN_FAIL;
    }

    APTR key = CDT_FindKeyByAlias(DeviceTreeBase, (CONST_STRPTR) "gpio");
    const UBYTE *registers = CDT_GetRegAddress(DeviceTreeBase, key, 0);

    if (registers == NULL || !CDT_IsCompatible(DeviceTreeBase, key, (CONST_STRPTR) "brcm,bcm2711-gpio"))
    {
        printf("no BCM2711 pin controller\n");
        return RETURN_FAIL;
    }
    printf("pin controller %s at %08lx\n", (const char *)DT_GetKeyName(key), (ULONG)registers);
    for (ULONG pin = 0; pin < PIN_COUNT; pin++)
    {
        printf("pin %2lu function %lu pull %lu\n", pin,
               pin_field(registers, FUNCTION_REGISTER, FUNCTION_PINS, FUNCTION_BITS, FUNCTION_MASK, pin),
               pin_field(registers, PULL_REGISTER, PULL_PINS, PULL_BITS, PULL_MASK, pin));
    }
    for (ULONG offset = RAW_FIRST; offset <= RAW_LAST; offset += REGISTER_SIZE)
    {
        printf("register %02lx = %08lx\n", offset, (ULONG)mmio_read32(registers + offset));
    }
    DT_CloseKey(key);

    return RETURN_OK;
}
