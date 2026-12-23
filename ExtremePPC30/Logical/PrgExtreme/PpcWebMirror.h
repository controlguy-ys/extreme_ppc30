#ifndef PPC_WEB_MIRROR_H
#define PPC_WEB_MIRROR_H

void PpcWebMirror_Init(void);
void PpcWebMirror_Cyclic(void);
void PpcWebMirror_Exit(void);

unsigned char PpcWebMirror_IsClientActive(void);
unsigned long PpcWebMirror_GetFrameCount(void);

#endif
