#ifndef PPC_APP_DOS_H
#define PPC_APP_DOS_H

#include "PpcUiCore.h"

void PpcAppDos_Init(void);
void PpcAppDos_Step(unsigned char is_active);
void PpcAppDos_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw);
unsigned char PpcAppDos_NeedsFullRedraw(void);
void PpcAppDos_InjectAscii(unsigned char ch);
void PpcAppDos_InjectString(const char *s);
void PpcAppDos_InjectWebKey(unsigned int code);
void PpcAppDos_PublishTelemetry(void);
void PpcAppDos_Exit(void);

#endif
