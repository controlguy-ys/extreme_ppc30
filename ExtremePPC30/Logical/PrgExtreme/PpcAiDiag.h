#ifndef PPC_AI_DIAG_H
#define PPC_AI_DIAG_H

#include "PpcUiCore.h"

void PpcAiDiag_Init(void);
void PpcAiDiag_Infer(const float *mag_db_128, float peak_hz);

unsigned int PpcAiDiag_GetClass(void);
const char *PpcAiDiag_GetClassName(unsigned int cls);
float PpcAiDiag_GetProb(unsigned int cls);
unsigned int PpcAiDiag_GetAnomalyPct(void);
unsigned long PpcAiDiag_GetInferUs(void);

void PpcAiDiag_RenderPanel(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, unsigned char full_redraw);

#endif
