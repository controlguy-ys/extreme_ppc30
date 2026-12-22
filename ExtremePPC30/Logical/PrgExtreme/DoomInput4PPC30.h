#ifndef DOOM_INPUT_4PPC30_H
#define DOOM_INPUT_4PPC30_H

#include <bur/plctypes.h>

void DoomInput_Init(void);
void DoomInput_Cyclic(void);
unsigned int DoomInput_GetTicksMs(void);
unsigned long DoomInput_GetTicksUs(void);
int DoomInput_GetKey(int *pressed, unsigned char *doomKey);
void DoomInput_PushKey(int pressed, unsigned char doomKey);
unsigned long DoomInput_GetTouchVisualMask(void);
unsigned char DoomInput_IsTouchPadVisible(void);
unsigned long DoomInput_GetOverlayRev(void);

#endif
