#ifndef PPC_APP_RAY_H
#define PPC_APP_RAY_H

#include "PpcUiCore.h"

void PpcAppRay_Init(void);
void PpcAppRay_Step(float dt);
void PpcAppRay_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw);
void PpcAppRay_PublishTelemetry(void);

#endif
