#ifndef PPC_APP_LINUX_H
#define PPC_APP_LINUX_H

#include "PpcUiCore.h"

void PpcAppLinux_Init(void);
void PpcAppLinux_Step(unsigned char is_active);
void PpcAppLinux_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw);
void PpcAppLinux_InjectKey(unsigned char ch);
void PpcAppLinux_InjectString(const char *s);
void PpcAppLinux_PublishTelemetry(void);
void PpcAppLinux_Exit(void);

#endif
