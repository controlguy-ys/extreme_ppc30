#ifndef PPC_UI_FONT_H
#define PPC_UI_FONT_H

const unsigned char *PpcUiFont_GetGlyph(char ch);
unsigned long PpcUiFont_MeasureWidth(const char *text, unsigned long scale);
void PpcUiFont_DrawText(unsigned long *fb, unsigned long fb_w, unsigned long fb_h,
	signed long x, signed long y, const char *text, unsigned long scale, unsigned long color);
void PpcUiFont_DrawTextCentered(unsigned long *fb, unsigned long fb_w, unsigned long fb_h,
	signed long bx, signed long by, signed long bw, signed long bh,
	const char *text, unsigned long scale, unsigned long color);

#endif
