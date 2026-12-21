/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bcm2712.h - what the BCM2712 boards (Raspberry Pi 5, CM5, Pi 500) need
 * of the device beyond the Pi 4's: their registers through Emu68's
 * windows, their pin controller and their GPIO block (bcm2712.c).
 */

#ifndef BTUART_BCM2712_H
#define BTUART_BCM2712_H

#include <exec/types.h>

#include "transport/btuart/board.h"

#define BCM2712_PIN_CONTROLLER_C0 "brcm,bcm2712c0-pinctrl" /* the pin controller, as the tree names it */
#define BCM2712_PIN_CONTROLLER_D0 "brcm,bcm2712d0-pinctrl" /* the same, on a tree that names the D0 stepping */
#define BCM2712_GPIO "brcm,brcmstb-gpio"                   /* the GPIO block the power line is on */

APTR bcm2712_address(APTR DeviceTreeBase, APTR key, ULONG index);
void bcm2712_pin_group(APTR DeviceTreeBase, APTR group, struct Board *board);
void bcm2712_pin_set(const struct Board *board, const struct BoardPin *pin);
BOOL bcm2712_power_line(APTR DeviceTreeBase, APTR controller, const ULONG *cells, struct Board *board);
void bcm2712_power(const struct Board *board, BOOL on);

#endif /* BTUART_BCM2712_H */
