#include "DoomGenericBr.h"
#include "DoomRuntimeBridge.h"
#include "DoomDisplay4PPC30.h"
#include "DoomInput4PPC30.h"
#include "DoomStream4PPC30.h"
#include "PpcHalTouch.h"

#include <bur/plctypes.h>
#include <bur/plc.h>
#include <AsIODiag.h>
#include <Globaltyp.h>
#include <Globalvar.h>

enum
{
	DOOM_PORT_STATUS_READY_NO_WAD = 1,
	DOOM_PORT_BUILD_RAM_MAPPED = 2
};

static unsigned long doom_tick_count;
static unsigned long doom_frame_count;
static unsigned long doom_fps_window_start_ms;
static unsigned long doom_fps_window_frames;
static unsigned char doom_is_arsim = 1U;
static unsigned long doom_last_blit_us = 0UL;

#ifdef DOOM_PORT_USE_UPSTREAM_SCREENBUFFER
extern unsigned long *DG_ScreenBuffer;
#endif

static unsigned long compute_frame_checksum(const unsigned long *pixels, unsigned long count)
{
	unsigned long hash = 2166136261UL;
	unsigned long i;
	for (i = 0UL; i < count; i += 37UL)
	{
		hash ^= pixels[i];
		hash *= 16777619UL;
	}
	return hash;
}

static unsigned long compute_indexed_checksum(const unsigned char *pixels, unsigned long count)
{
	unsigned long hash = 2166136261UL;
	unsigned long i;
	for (i = 0UL; i < count; i += 251UL)
	{
		hash ^= (unsigned long)pixels[i];
		hash *= 16777619UL;
	}
	return hash;
}

unsigned long DoomGeneric_GetLastBlitUs(void)
{
	return doom_last_blit_us;
}

void DG_Init(void)
{
	doom_tick_count = 0UL;
	doom_frame_count = 0UL;
	doom_fps_window_start_ms = 0UL;
	doom_fps_window_frames = 0UL;
	doom_is_arsim = DiagCpuIsARsim() ? 1U : 0U;
	doom_last_blit_us = 0UL;

	gDoom.State = DOOM_PORT_STATUS_READY_NO_WAD;
	gDoom.ErrorCode = 0U;
	gDoom.BuildMode = DOOM_PORT_BUILD_RAM_MAPPED;
	gDoom.Heartbeat = 0UL;
	gDoom.TickCounter = 0UL;
	gDoom.FrameCounter = 0UL;
	gDoom.FrameChecksum = 0UL;
	gDoom.LastFrameUs = 0UL;
	gDoom.MaxFrameUs = 0UL;
	gDoom.Fps = 0U;

	DoomWadPreload_Init();
	DoomInput_Init();
	DoomDisplay_Init();
}

void DG_DrawFrame(void)
{
	unsigned long now_ms;
	unsigned long elapsed_ms;

	doom_frame_count++;
	doom_fps_window_frames++;
	gDoom.FrameCounter = doom_frame_count;

	now_ms = (unsigned long)DoomInput_GetTicksMs();
	if (doom_fps_window_start_ms == 0UL)
	{
		doom_fps_window_start_ms = now_ms;
	}
	elapsed_ms = now_ms - doom_fps_window_start_ms;
	if (elapsed_ms >= 1000UL)
	{
		gDoom.Fps = (unsigned short)(((doom_fps_window_frames * 1000UL) + (elapsed_ms / 2UL)) / elapsed_ms);
		doom_fps_window_frames = 0UL;
		doom_fps_window_start_ms = now_ms;
	}

#ifdef DOOM_PORT_USE_UPSTREAM_SCREENBUFFER
	if (DG_ScreenBuffer != 0)
	{
		unsigned long bt0 = DoomInput_GetTicksUs();
		gDoom.FrameChecksum = compute_frame_checksum(
			(const unsigned long *)DG_ScreenBuffer,
			(unsigned long)(DOOMGENERIC_RESX * DOOMGENERIC_RESY));
		DoomDisplay_Present((const unsigned long *)DG_ScreenBuffer,
			DOOMGENERIC_RESX, DOOMGENERIC_RESY, doom_frame_count);
		doom_last_blit_us = DoomInput_GetTicksUs() - bt0;
	}
#endif
}

void DG_DrawFrameIndexed(const unsigned char *indexed_pixels, const unsigned long *pal32)
{
	unsigned long now_ms;
	unsigned long elapsed_ms;
	unsigned long bt0;
	int did_blit;

	if ((indexed_pixels == 0) || (pal32 == 0))
	{
		return;
	}

	bt0 = DoomInput_GetTicksUs();
	did_blit = DoomDisplay_PresentIndexed(indexed_pixels, pal32,
		DOOMGENERIC_RESX, DOOMGENERIC_RESY, doom_frame_count + 1UL);
	if ((did_blit == 0) && (doom_frame_count > 0UL))
	{
		return;
	}
	doom_last_blit_us = DoomInput_GetTicksUs() - bt0;

	doom_frame_count++;
	doom_fps_window_frames++;
	gDoom.FrameCounter = doom_frame_count;

	now_ms = (unsigned long)DoomInput_GetTicksMs();
	if (doom_fps_window_start_ms == 0UL)
	{
		doom_fps_window_start_ms = now_ms;
	}
	elapsed_ms = now_ms - doom_fps_window_start_ms;
	if (elapsed_ms >= 1000UL)
	{
		gDoom.Fps = (unsigned short)(((doom_fps_window_frames * 1000UL) + (elapsed_ms / 2UL)) / elapsed_ms);
		doom_fps_window_frames = 0UL;
		doom_fps_window_start_ms = now_ms;
	}

	gDoom.FrameChecksum = compute_indexed_checksum(
		indexed_pixels,
		(unsigned long)(DOOMGENERIC_RESX * DOOMGENERIC_RESY));
	DoomStream_OnFrame(indexed_pixels, pal32, doom_frame_count, now_ms);
}

void DG_SleepMs(unsigned int ms)
{
	(void)ms;
}

unsigned int DG_GetTicksMs(void)
{
	return DoomInput_GetTicksMs();
}

int DG_GetKey(int *pressed, unsigned char *doomKey)
{
	return DoomInput_GetKey(pressed, doomKey);
}

void DG_SetWindowTitle(const char *title)
{
	(void)title;
}

void DoomPort_Init(void)
{
	DoomRuntimeBridge_Init();
	DoomStream_Init();
}

void DoomPort_Cyclic(void)
{
	doom_tick_count++;
	gDoom.Heartbeat++;
	gDoom.TickCounter = doom_tick_count;

	if (gDoomInput.bResetError)
	{
		gDoomInput.bResetError = 0;
		DoomRuntimeBridge_Init();
		return;
	}

	/* Guard AR startup before touching FileIO/DOOM heap */
	if ((doom_is_arsim == 0U) && (PpcHalTouch_GetTicksMs() < 2500UL))
	{
		return;
	}

	DoomInput_Cyclic();
	DoomDisplay_Cyclic();
	DoomStream_Cyclic();

	if (DoomWadPreload_IsDone() == 0U && DoomWadPreload_HasError() == 0U)
	{
		DoomWadPreload_Cyclic(doom_tick_count);
	}
	else if (DoomWadPreload_IsDone() != 0U)
	{
		gDoom.State = 4U;
	}

	DoomRuntimeBridge_Cyclic(doom_tick_count, DoomWadPreload_IsDone());
}

void DoomPort_Exit(void)
{
	DoomStream_Exit();
	DoomDisplay_Exit();
	DoomWadPreload_Exit();
	gDoom.State = DOOM_PORT_STATUS_READY_NO_WAD;
}
