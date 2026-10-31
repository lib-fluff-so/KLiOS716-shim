#ifndef IOS_KL7_GPU_H
#define IOS_KL7_GPU_H

#include "fdt.h"

int gpu_bringup(const fdt_u8 *dtb, fdt_u32 dtb_size);

#if PANEL_DEMO
void gpu_panel_demo(void);
#endif

#endif
