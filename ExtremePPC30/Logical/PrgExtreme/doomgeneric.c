#include <stdio.h>

#include "m_argv.h"

#include "doomgeneric.h"
#ifdef DOOM_PORT_BNR
#include "DoomRuntimeBridge.h"
#include "i_system.h"
#endif

pixel_t* DG_ScreenBuffer = NULL;

void M_FindResponseFile(void);
void D_DoomMain (void);


void doomgeneric_Create(int argc, char **argv)
{
	// save arguments
    myargc = argc;
    myargv = argv;

	M_FindResponseFile();

	DG_ScreenBuffer = malloc(DOOMGENERIC_RESX * DOOMGENERIC_RESY * 4);
#ifdef DOOM_PORT_BNR
	if (DG_ScreenBuffer == NULL)
	{
		I_Error("DG_ScreenBuffer malloc failed");
		return;
	}
#endif

#ifndef DOOM_PORT_PLATFORM_INIT_EXTERNAL
	DG_Init();
#endif

	D_DoomMain ();
}

