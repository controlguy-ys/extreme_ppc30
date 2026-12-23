#ifndef PPC_UI_WIDGETS_H
#define PPC_UI_WIDGETS_H

#include "PpcUiCore.h"

/* Draws top navigation bar (y=0..55) with 7 tabs, DT%, FPS, HW/VA, WEB badges, and B&R PPC30 badge.
 * Returns selected screen index (0..6) if tapped, or active_screen otherwise. */
unsigned short PpcUi_NavBar(ppc_ui_ctx_t *ctx, unsigned short active_screen,
	unsigned short fps, unsigned char direct_fb, unsigned short dirty_pct, unsigned char web_active);
void PpcUi_NavBarUpdateStats(ppc_ui_ctx_t *ctx, unsigned short fps, unsigned short dirty_pct, unsigned char web_active);

void PpcUi_Card(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, const char *title);

/* Returns 1 on tap (just_pressed inside bounds) */
unsigned char PpcUi_Button(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, const char *label, unsigned long accent_col);

/* Returns 1 if toggled on this frame */
unsigned char PpcUi_Toggle(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h, const char *label_on, const char *label_off,
	unsigned char *state, unsigned long on_col);

/* Returns 1 if value changed while dragging */
unsigned char PpcUi_Slider(ppc_ui_ctx_t *ctx, signed long id,
	signed long x, signed long y, signed long w, signed long h,
	const char *label, float *value, float min_val, float max_val,
	const char *val_str, unsigned long fill_col);

void PpcUi_ArcGauge(ppc_ui_ctx_t *ctx, signed long cx, signed long cy,
	signed long r_outer, signed long thick,
	float value, float min_val, float max_val, float marker_val,
	unsigned long arc_col, const char *value_str, const char *unit_str);

void PpcUi_Scope(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h,
	const float *ch1, const float *ch2, unsigned int count, unsigned int head,
	float min1, float max1, float min2, float max2,
	unsigned long col1, unsigned long col2, unsigned char show_ch2,
	const char *legend1, const char *legend2);

void PpcUi_Spectrum(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, signed long h,
	const unsigned char *bins, const unsigned char *peaks, unsigned int bin_count,
	unsigned long bar_col, unsigned long peak_col);

#endif
