#include <bur/plctypes.h>
#include <bur/plc.h>
#include "PpcUiSampleApp.h"

void _INIT ProgramInit(void)
{
	PpcUiSample_Init();
}

void _CYCLIC ProgramCyclic(void)
{
	PpcUiSample_Cyclic();
}

void _EXIT ProgramExit(void)
{
	PpcUiSample_Exit();
}
