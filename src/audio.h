#ifndef IOS_KL7_AUDIO_H
#define IOS_KL7_AUDIO_H

#include "fdt.h"

/* Proof of life for the KL7's audio hardware, from the live device tree and the
 * PMIC's control bus (the same pwrap every other PMIC user on this port uses).
 * Reads only: nothing is written, so it cannot disturb the boot. */
int audio_bringup(const fdt_u8 *dtb, fdt_u32 dtb_size);

#endif
