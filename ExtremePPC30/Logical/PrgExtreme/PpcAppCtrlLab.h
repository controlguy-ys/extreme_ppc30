#ifndef PPC_APP_CTRL_LAB_H
#define PPC_APP_CTRL_LAB_H

#include "PpcUiCore.h"

void PpcAppCtrlLab_Init(void);
void PpcAppCtrlLab_Step(float dt);
void PpcAppCtrlLab_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw);
void PpcAppCtrlLab_PublishTelemetry(void);

#endif
