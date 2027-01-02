/* SPDX-License-Identifier: MPL-2.0 */
/*
 * bcm2712.h - the GPIO block of the BCM2712, the chip of the Raspberry Pi 5
 * and CM5 (bcm2712.c). Its pin controller is in board.h with the others.
 */

#ifndef BTUART_BCM2712_H
#define BTUART_BCM2712_H

#include <exec/types.h>

#include "transport/btuart/board.h"

#define BCM2712_GPIO "brcm,brcmstb-gpio" /* the GPIO block, as the device tree names it */

void bcm2712_power(const struct Board *board, BOOL on);

#endif /* BTUART_BCM2712_H */
