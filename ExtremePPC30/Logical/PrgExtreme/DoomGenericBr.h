#ifndef DOOM_GENERIC_BR_H
#define DOOM_GENERIC_BR_H

#include <bur/plctypes.h>

#define DOOM_PORT_USE_UPSTREAM_CORE
#define DOOM_PORT_USE_UPSTREAM_SCREENBUFFER

#define DOOMGENERIC_RESX 320U
#define DOOMGENERIC_RESY 200U

void DoomPort_Init(void);
void DoomPort_Cyclic(void);
void DoomPort_Exit(void);

void DoomWadPreload_Init(void);
void DoomWadPreload_Cyclic(unsigned long tick_count);
void DoomWadPreload_Exit(void);
unsigned char DoomWadPreload_IsDone(void);
unsigned char DoomWadPreload_IsHeaderValid(void);
unsigned char DoomWadPreload_HasError(void);

void DG_Init(void);
void DG_DrawFrame(void);
void DG_DrawFrameIndexed(const unsigned char *indexed_pixels, const unsigned long *pal32);
unsigned long DoomGeneric_GetLastBlitUs(void);
void DG_SleepMs(unsigned int ms);
unsigned int DG_GetTicksMs(void);
int DG_GetKey(int *pressed, unsigned char *doomKey);
void DG_SetWindowTitle(const char *title);

#endif
