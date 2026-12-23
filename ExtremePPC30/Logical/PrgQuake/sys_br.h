#ifndef QUAKE_SYS_BR_H
#define QUAKE_SYS_BR_H

#include <setjmp.h>

extern jmp_buf g_quake_fatal_jmp;
extern volatile int g_quake_fatal_code;

void QuakeSys_PreloadInit(void);
void QuakeSys_PreloadExit(void);
int QuakeSys_PreloadStep(unsigned long tick_count);
/* Returns: 0 = busy/loading, 1 = loaded & valid, -1 = waiting for missing pak0.pak, -2 = fatal error */
int QuakeSys_GetPreloadState(void);
unsigned long QuakeSys_GetPreloadBytes(void);
unsigned long QuakeSys_GetFileLength(void);
const char *QuakeSys_GetStatusText(void);
void QuakeSys_SetStatusText(const char *msg);
unsigned long QuakeSys_GetTicksMs(void);
unsigned long QuakeSys_GetTicksUs(void);
unsigned char QuakeSys_IsArsim(void);

/* Independent RAM-backed demo stream from preloaded pak0.pak */
int QuakeSys_PakDemoOpen(const char *name);
int QuakeSys_PakDemoRead(void *dest, int count);
int QuakeSys_PakDemoGetc(void);
void QuakeSys_PakDemoClose(void);
int QuakeSys_PakDemoIsOpen(void);

/* Display & input adapter hooks */
void QuakeVid_RequestFullRefresh(void);
void QuakeVid_DrawStatusCard(const char *title, const char *line1, const char *line2,
	const char *line3, unsigned char show_back_btn, unsigned char is_error);
void QuakeVid_ResetOverlay(void);
unsigned char QuakeVid_IsDirectFbActive(void);
void QuakeVid_CheckBackButton(void);
void QuakeIn_PollTouch(void);
unsigned char QuakeIn_IsPadVisible(void);
unsigned long QuakeIn_GetTouchVisualMask(void);
unsigned long QuakeIn_GetOverlayRev(void);
void QuakeIn_ResetState(void);

#endif
