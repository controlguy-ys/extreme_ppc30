#ifndef PPC_UI_CORE_H
#define PPC_UI_CORE_H

#include "PpcHalTouch.h"

/* 32-bpp BGRA colors (LE memory [B, G, R, X] = 0xFFRRGGBB) */
#define PPC_COL_BG         0xFF0D1117UL
#define PPC_COL_SURFACE    0xFF161C24UL
#define PPC_COL_SURFACE2   0xFF1E2631UL
#define PPC_COL_NAV        0xFF10151CUL
#define PPC_COL_BORDER     0xFF2D3846UL
#define PPC_COL_BORDER_HI  0xFF4A5A6AUL
#define PPC_COL_TEXT       0xFFE8F0F8UL
#define PPC_COL_MUTED      0xFF7D90A4UL
#define PPC_COL_ORANGE     0xFFFF7900UL
#define PPC_COL_CYAN       0xFF00C2FFUL
#define PPC_COL_GREEN      0xFF2ECC71UL
#define PPC_COL_RED        0xFFE74C3CUL
#define PPC_COL_YELLOW     0xFFF1C40FUL
#define PPC_COL_WHITE      0xFFFFFFFFUL
#define PPC_COL_BLACK      0xFF000000UL

typedef struct
{
	unsigned long *fb;
	unsigned long w;
	unsigned long h;
	const ppc_touch_state_t *touch;
	signed short active_id;
} ppc_ui_ctx_t;

void PpcUi_InitContext(ppc_ui_ctx_t *ctx, unsigned long *fb,
	unsigned long w, unsigned long h, const ppc_touch_state_t *touch);

/* Q14 trigonometric helpers (angle 0..255 -> 0..2*pi, output -16384..+16384) */
signed short PpcUi_SinQ14(unsigned int angle256);
signed short PpcUi_CosQ14(unsigned int angle256);

void PpcUi_Clear(ppc_ui_ctx_t *ctx, unsigned long color);
void PpcUi_FillRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, unsigned long color);
void PpcUi_DrawRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, signed long thick, unsigned long color);
void PpcUi_FillRoundRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, signed long radius, unsigned long color);
void PpcUi_DrawRoundRect(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, signed long radius, unsigned long color);
void PpcUi_FillRectAlpha(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, unsigned long color, unsigned char alpha);
void PpcUi_DrawLine(ppc_ui_ctx_t *ctx, signed long x0, signed long y0,
	signed long x1, signed long y1, unsigned long color);
void PpcUi_DrawLineThick(ppc_ui_ctx_t *ctx, signed long x0, signed long y0,
	signed long x1, signed long y1, signed long thick, unsigned long color);
void PpcUi_FillCircle(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r, unsigned long color);
void PpcUi_DrawCircle(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r, unsigned long color);

/* 270-degree ring arc sweeping clockwise from 135 deg (angle_idx 0..192 -> 270 deg) */
void PpcUi_DrawRingArc(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r_outer, signed long thick,
	unsigned int start_deg, unsigned int sweep_deg, unsigned long color);

void PpcUi_DrawBrandBadge(ppc_ui_ctx_t *ctx, signed long x, signed long y, unsigned long scale);

unsigned char PpcUi_HitTest(const ppc_touch_state_t *t,
	signed long x, signed long y, signed long w, signed long h);

#endif
