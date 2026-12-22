#ifndef DOOM_DISPLAY_4PPC30_H
#define DOOM_DISPLAY_4PPC30_H

#include <bur/plctypes.h>

void DoomDisplay_Init(void);
void DoomDisplay_Cyclic(void);
void DoomDisplay_RequestFullRefresh(void);
void DoomDisplay_Present(const unsigned long *argb_pixels,
	unsigned long width, unsigned long height, unsigned long frame_counter);
int DoomDisplay_PresentIndexed(const unsigned char *indexed_pixels,
	const unsigned long *pal32, unsigned long width, unsigned long height,
	unsigned long frame_counter);
void DoomDisplay_Exit(void);
unsigned long DoomDisplay_GetVcHandle(void);
unsigned long DoomDisplay_GetLastUpscaleUs(void);
unsigned long DoomDisplay_GetLastBlitApiUs(void);
unsigned char DoomDisplay_IsFastGcActive(void);
unsigned char DoomDisplay_GetGcFailStep(void);
unsigned char DoomDisplay_IsHwFbActive(void);

#endif
