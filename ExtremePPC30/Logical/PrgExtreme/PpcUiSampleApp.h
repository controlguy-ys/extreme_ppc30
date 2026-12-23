#ifndef PPC_UI_SAMPLE_APP_H
#define PPC_UI_SAMPLE_APP_H

enum
{
	PPC_SCREEN_MONITOR = 0U,
	PPC_SCREEN_SCOPE   = 1U,
	PPC_SCREEN_TWIN3D  = 2U,
	PPC_SCREEN_CTRL    = 3U,
	PPC_SCREEN_FLUID   = 4U,
	PPC_SCREEN_RAY     = 5U,
	PPC_SCREEN_LINUX   = 6U,
	PPC_SCREEN_DOS     = 7U,
	PPC_SCREEN_DOOM    = 8U,
	PPC_SCREEN_QUAKE   = 9U,
	PPC_SCREEN_COUNT   = 10U
};

void PpcUiSample_Init(void);
void PpcUiSample_Cyclic(void);
void PpcUiSample_Exit(void);

unsigned short PpcUiSample_GetActiveScreen(void);
void PpcUiSample_RequestScreen(unsigned short screen);

#endif
