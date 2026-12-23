#ifndef PPC_HAL_DISPLAY_H
#define PPC_HAL_DISPLAY_H

#include <bur/plctypes.h>

enum
{
	PPC_LCD_W = 1024U,
	PPC_LCD_H = 600U,
	PPC_LCD_PITCH_BYTES = (PPC_LCD_W * 4U),
	PPC_LCD_FB_BYTES = (PPC_LCD_PITCH_BYTES * PPC_LCD_H)
};

void PpcHalDisp_Init(void);
void PpcHalDisp_Exit(void);

unsigned long *PpcHalDisp_GetBackBuffer(void);
unsigned long PpcHalDisp_GetVcHandle(void);
unsigned long PpcHalDisp_GetHwFbAddr(void);
unsigned char PpcHalDisp_IsDirectFbActive(void);
unsigned char PpcHalDisp_IsArsim(void);
unsigned long PpcHalDisp_GetLastBlitUs(void);
unsigned char PpcHalDisp_WasVncJustConnected(void);

void PpcHalDisp_FastBurstCopy64(void *dst, const void *src, unsigned long n_bytes);
void PpcHalDisp_BeginFrame(void);
void PpcHalDisp_AddDirtyRect(signed long x, signed long y, signed long w, signed long h);
void PpcHalDisp_InvalidateDirty(void);
unsigned short PpcHalDisp_GetLastDirtyPct(void);
unsigned long PpcHalDisp_GetLastDirtyChunks(void);
unsigned short PpcHalDisp_PresentRect(unsigned long x0, unsigned long y0,
	unsigned long x1, unsigned long y1, unsigned char sync_vnc);
unsigned short PpcHalDisp_PresentDirty(void);
unsigned short PpcHalDisp_PresentFull(void);

#endif
