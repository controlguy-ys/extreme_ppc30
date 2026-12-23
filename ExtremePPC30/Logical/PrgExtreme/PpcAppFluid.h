#ifndef PPC_APP_FLUID_H
#define PPC_APP_FLUID_H

#include "PpcUiCore.h"

void PpcAppFluid_Init(void);
void PpcAppFluid_Step(float dt);
void PpcAppFluid_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw);
void PpcAppFluid_PublishTelemetry(void);

#endif
