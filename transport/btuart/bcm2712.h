/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bcm2712.h - the pin controller and the GPIO block of the BCM2712, the
 * chip of the Raspberry Pi 5, CM5 and Pi 500 (bcm2712.c).
 */

#ifndef BTUART_BCM2712_H
#define BTUART_BCM2712_H

#include <exec/types.h>

#include "transport/btuart/board.h"

#define BCM2712_PIN_CONTROLLER_C0 "brcm,bcm2712c0-pinctrl" /* the pin controller, as the device tree names it */
#define BCM2712_PIN_CONTROLLER_D0 "brcm,bcm2712d0-pinctrl" /* the same, in a tree that names stepping D0 */
#define BCM2712_GPIO "brcm,brcmstb-gpio"                   /* the GPIO block the power line is on */

BOOL bcm2712_pin_group(APTR DeviceTreeBase, APTR group, struct Board *board);
BOOL bcm2712_set_pins(const struct Board *board);
void bcm2712_power(const struct Board *board, BOOL on);

#endif /* BTUART_BCM2712_H */
