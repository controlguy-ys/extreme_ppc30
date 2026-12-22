#ifndef DOOM_RUNTIME_BRIDGE_H
#define DOOM_RUNTIME_BRIDGE_H

#include <bur/plctypes.h>

void DoomRuntimeBridge_Init(void);
void DoomRuntimeBridge_Cyclic(unsigned long tick_count, unsigned char wad_preloaded);
void DoomRuntimeBridge_RequestError(unsigned short error_code);
void DoomRuntimeBridge_SetErrorText(const char *error_text);
unsigned char DoomRuntimeBridge_HasError(void);

#endif
