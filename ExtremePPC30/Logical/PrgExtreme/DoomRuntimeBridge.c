#include "DoomGenericBr.h"
#include "DoomRuntimeBridge.h"
#include "DoomDisplay4PPC30.h"
#include "DoomInput4PPC30.h"

#include <stdio.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <AsIODiag.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#ifdef DOOM_PORT_USE_UPSTREAM_CORE
extern void doomgeneric_Create(int argc, char **argv);
extern void doomgeneric_Tick(void);
#endif

/* 36 MB task heap: 4.2 MB DOOM WAD + 6 MB z_zone + 20 MB RV32 Linux + 2.7 MB 8086 DOS */
unsigned long bur_heap_size = 0x2400000UL;

enum
{
	DOOM_RUNTIME_STATE_BOOT = 0,
	DOOM_RUNTIME_STATE_WAIT_WAD = 10,
	DOOM_RUNTIME_STATE_PRELOAD_WAD = 15,
	DOOM_RUNTIME_STATE_CREATE = 20,
	DOOM_RUNTIME_STATE_RUN = 30,
	DOOM_RUNTIME_STATE_ERROR = 255,
	DOOM_STATUS_RTK_UNSUPPORTED = 25205,
	DOOM_FILEIO_INVALID_PATH = 20700,
	DOOM_FILEIO_NO_MORE_HANDLES = 20702,
	DOOM_FILEIO_ACCESS = 20706,
	DOOM_FILEIO_NOT_FOUND = 20708,
	DOOM_FILEIO_DEVICE = 20709,
	DOOM_FILEIO_DATA = 20719
};

static unsigned char runtime_state;
static unsigned char runtime_error_latched;
static unsigned char s_is_arsim = 1U;
static unsigned long s_run_skip_ticks = 0UL;
static unsigned long s_fast_streak = 0UL;

unsigned char DoomRuntimeBridge_HasError(void)
{
	return runtime_error_latched;
}

static void set_text(char *dest, unsigned short max_len, const char *text)
{
	unsigned short i = 0U;
	if (text == 0)
	{
		dest[0] = 0;
		return;
	}
	while ((i < max_len) && (text[i] != 0))
	{
		dest[i] = text[i];
		i++;
	}
	dest[i] = 0;
}

void DoomRuntimeBridge_SetErrorText(const char *error_text)
{
	if ((error_text != 0) && (error_text[0] != 0) &&
		(runtime_error_latched != 0U) && (gDoom.RuntimeErrorText[0] != 0))
	{
		return;
	}
	set_text((char *)&gDoom.RuntimeErrorText[0],
		(unsigned short)(sizeof(gDoom.RuntimeErrorText) - 1U),
		error_text);
}

static void set_status_text(const char *status_text)
{
	set_text((char *)&gDoom.RuntimeStatusText[0],
		(unsigned short)(sizeof(gDoom.RuntimeStatusText) - 1U),
		status_text);
}

static unsigned char status_matches(unsigned short status)
{
	return ((gDoom.ErrorCode == status) ||
		(gDoom.FileIoStatus == status) ||
		(gDoom.WadBackendStatus == status)) ? 1U : 0U;
}

static void update_status_text(unsigned char wad_preloaded)
{
	if (gDoom.RuntimeErrorText[0] != 0)
	{
		set_status_text((const char *)&gDoom.RuntimeErrorText[0]);
	}
	else if (status_matches(DOOM_STATUS_RTK_UNSUPPORTED) != 0U)
	{
		set_status_text("RTK unsupported function 25205");
	}
	else if (status_matches(DOOM_FILEIO_NOT_FOUND) != 0U)
	{
		set_status_text("doom1.wad not found on USER");
	}
	else if ((status_matches(DOOM_FILEIO_INVALID_PATH) != 0U) ||
		(status_matches(DOOM_FILEIO_DEVICE) != 0U))
	{
		set_status_text("FileIO device/path invalid");
	}
	else if (status_matches(DOOM_FILEIO_ACCESS) != 0U)
	{
		set_status_text("FileIO access denied");
	}
	else if (status_matches(DOOM_FILEIO_NO_MORE_HANDLES) != 0U)
	{
		set_status_text("No FileIO handles available");
	}
	else if (status_matches(DOOM_FILEIO_DATA) != 0U)
	{
		set_status_text("WAD data or range invalid");
	}
	else if (gDoom.ErrorCode == 65534U)
	{
		set_status_text("RAM WAD malloc failed");
	}
	else if (runtime_state == DOOM_RUNTIME_STATE_RUN)
	{
		char buf[64];
		unsigned long blit_us = DoomGeneric_GetLastBlitUs();
		unsigned long render_us = (gDoom.LastFrameUs > blit_us) ? (gDoom.LastFrameUs - blit_us) : 0UL;
		if (DoomDisplay_IsHwFbActive())
		{
			snprintf(buf, sizeof(buf), "DOOM HW R:%lu W:%lums",
				render_us / 1000UL,
				DoomDisplay_GetLastBlitApiUs() / 1000UL);
		}
		else if (DoomDisplay_IsFastGcActive())
		{
			snprintf(buf, sizeof(buf), "DOOM GC R:%lu U:%lu V:%lums",
				render_us / 1000UL,
				DoomDisplay_GetLastUpscaleUs() / 1000UL,
				DoomDisplay_GetLastBlitApiUs() / 1000UL);
		}
		else
		{
			snprintf(buf, sizeof(buf), "DOOM VA#%u R:%lu U:%lu V:%lums",
				(unsigned int)DoomDisplay_GetGcFailStep(),
				render_us / 1000UL,
				DoomDisplay_GetLastUpscaleUs() / 1000UL,
				DoomDisplay_GetLastBlitApiUs() / 1000UL);
		}
		set_status_text(buf);
	}
	else if (runtime_state == DOOM_RUNTIME_STATE_CREATE)
	{
		set_status_text("Starting doomgeneric");
	}
	else if (runtime_state == DOOM_RUNTIME_STATE_PRELOAD_WAD)
	{
		set_status_text("Preloading doom1.wad into RAM");
	}
	else if (wad_preloaded == 0U)
	{
		set_status_text("Waiting for doom1.wad");
	}
	else if (runtime_state == DOOM_RUNTIME_STATE_ERROR)
	{
		set_status_text("Runtime error latched");
	}
	else
	{
		set_status_text("Ready");
	}
}

void DoomRuntimeBridge_Init(void)
{
	DG_Init();
	runtime_state = DOOM_RUNTIME_STATE_WAIT_WAD;
	runtime_error_latched = 0U;
	s_is_arsim = DiagCpuIsARsim() ? 1U : 0U;
	s_run_skip_ticks = 0UL;
	s_fast_streak = 0UL;
	gDoom.RuntimeState = runtime_state;
	gDoom.RuntimeError = 0U;
	gDoom.RuntimeCreateCount = 0UL;
	gDoom.RuntimeTickCount = 0UL;
	DoomRuntimeBridge_SetErrorText("");
	set_status_text("Waiting for doom1.wad");
}

void DoomRuntimeBridge_RequestError(unsigned short error_code)
{
	runtime_error_latched = 1U;
	runtime_state = DOOM_RUNTIME_STATE_ERROR;
	gDoom.State = 65535U;
	gDoom.ErrorCode = error_code;
	gDoom.RuntimeState = runtime_state;
	gDoom.RuntimeError = error_code;
	update_status_text(0U);
}

void DoomRuntimeBridge_Cyclic(unsigned long tick_count, unsigned char wad_preloaded)
{
#ifdef DOOM_PORT_USE_UPSTREAM_CORE
	static char arg0[] = "doomgeneric";
	static char arg1[] = "-iwad";
	static char arg2[] = "doom1.wad";
	static char *argv[] = { arg0, arg1, arg2 };
	unsigned long t0_us;
	unsigned long dt_us;

	(void)tick_count;

	switch (runtime_state)
	{
		case DOOM_RUNTIME_STATE_WAIT_WAD:
			if (wad_preloaded != 0U)
			{
				runtime_state = DOOM_RUNTIME_STATE_CREATE;
			}
			else if (gDoom.WadPreloadBytes > 0UL)
			{
				runtime_state = DOOM_RUNTIME_STATE_PRELOAD_WAD;
			}
			else if (DoomWadPreload_HasError() != 0U)
			{
				DoomRuntimeBridge_RequestError((gDoom.ErrorCode != 0U) ? gDoom.ErrorCode : 65535U);
			}
			break;

		case DOOM_RUNTIME_STATE_PRELOAD_WAD:
			if (wad_preloaded != 0U)
			{
				runtime_state = DOOM_RUNTIME_STATE_CREATE;
			}
			else if (DoomWadPreload_HasError() != 0U)
			{
				DoomRuntimeBridge_RequestError((gDoom.ErrorCode != 0U) ? gDoom.ErrorCode : 65535U);
			}
			break;

		case DOOM_RUNTIME_STATE_CREATE:
			gDoom.RuntimeState = runtime_state;
			gDoom.RuntimeCreateCount++;
			doomgeneric_Create(3, argv);
			if (runtime_error_latched == 0U)
			{
				runtime_state = DOOM_RUNTIME_STATE_RUN;
			}
			break;

		case DOOM_RUNTIME_STATE_RUN:
			if (runtime_error_latched != 0U)
			{
				runtime_state = DOOM_RUNTIME_STATE_ERROR;
				break;
			}
			if ((s_is_arsim == 0U) && (s_run_skip_ticks > 0UL))
			{
				s_run_skip_ticks--;
				break;
			}
			gDoom.RuntimeTickCount++;
			t0_us = DoomInput_GetTicksUs();
			doomgeneric_Tick();
			dt_us = DoomInput_GetTicksUs() - t0_us;
			if ((dt_us >= 1500UL) || (gDoom.LastFrameUs == 0UL))
			{
				gDoom.LastFrameUs = dt_us;
				if (dt_us > gDoom.MaxFrameUs)
				{
					gDoom.MaxFrameUs = dt_us;
				}
			}
			if (s_is_arsim == 0U)
			{
				if (dt_us < 1500UL)
				{
					s_run_skip_ticks = 0UL;
				}
				else if (dt_us <= 45000UL)
				{
					s_fast_streak++;
					if (s_fast_streak >= 20UL)
					{
						s_fast_streak = 0UL;
						s_run_skip_ticks = 1UL;
					}
					else
					{
						s_run_skip_ticks = 0UL;
					}
				}
				else if (dt_us <= 80000UL)
				{
					s_fast_streak = 0UL;
					s_run_skip_ticks = 1UL;
				}
				else
				{
					s_fast_streak = 0UL;
					s_run_skip_ticks = 2UL;
				}
			}
			break;

		case DOOM_RUNTIME_STATE_ERROR:
			gDoom.RuntimeError = (gDoom.RuntimeError == 0U) ? runtime_state : gDoom.RuntimeError;
			break;

		default:
			runtime_state = DOOM_RUNTIME_STATE_ERROR;
			gDoom.RuntimeError = runtime_state;
			break;
	}
#else
	(void)tick_count;
	(void)wad_preloaded;
#endif
	gDoom.RuntimeState = runtime_state;
	update_status_text(wad_preloaded);
}
