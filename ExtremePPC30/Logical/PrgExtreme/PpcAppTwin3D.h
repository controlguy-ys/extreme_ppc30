#ifndef PPC_APP_TWIN3D_H
#define PPC_APP_TWIN3D_H

#include "PpcUiCore.h"

void PpcAppTwin3D_Init(void);
void PpcAppTwin3D_Step(float dt);
void PpcAppTwin3D_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw);
void PpcAppTwin3D_PublishTelemetry(void);

#endif
