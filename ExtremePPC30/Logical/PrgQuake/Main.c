#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "quakedef.h"
#include "sys_br.h"

/*
 * PrgQuake -- Standalone B&R Automation Runtime task running id Software Quake 1
 * (GPL-2.0 software 3D renderer) lazily when gPpcUi.ActiveScreen == 8.
 */

enum
{
	QSTATE_IDLE = 0U,
	QSTATE_PRELOAD = 1U,
	QSTATE_INIT = 2U,
	QSTATE_RUN = 3U,
	QSTATE_ERROR = 255U
};

static unsigned short s_qstate = QSTATE_IDLE;
static unsigned char *s_heap = 0;
static int s_heap_size = 0;
static unsigned long s_tick = 0UL;
static unsigned long s_frame_counter = 0UL;
static unsigned long s_fps_window_ms = 0UL;
static unsigned long s_fps_frames = 0UL;
static unsigned short s_fps = 0U;
static unsigned long s_prev_frame_ms = 0UL;
static unsigned long s_last_card_ms = 0UL;
static unsigned char s_was_active = 0U;
static unsigned char s_breather_ticks = 0U;
static char *s_argv[] = { "quake", "-nosound", "-nocdaudio" };

void _INIT ProgramInit(void)
{
	s_qstate = QSTATE_IDLE;
	s_heap = 0;
	s_heap_size = 0;
	s_tick = 0UL;
	s_frame_counter = 0UL;
	s_fps_window_ms = 0UL;
	s_fps_frames = 0UL;
	s_fps = 0U;
	s_prev_frame_ms = 0UL;
	s_last_card_ms = 0UL;
	s_was_active = 0U;
	s_breather_ticks = 0U;

	gQuake.State = QSTATE_IDLE;
	gQuake.Fps = 0U;
	gQuake.LastFrameUs = 0UL;
	gQuake.FrameCounter = 0UL;
	gQuake.PakLoaded = 0;
	gQuake.DirectFbActive = 0;
	gQuake.PakPreloadBytes = 0UL;
	gQuake.PakFileLength = 0UL;
	QuakeSys_SetStatusText("IDLE");
}

void _CYCLIC ProgramCyclic(void)
{
	unsigned long now_ms;
	unsigned char active = (gPpcUi.ActiveScreen == 8U) ? 1U : 0U;

	s_tick++;
	if (active == 0U)
	{
		if (s_was_active != 0U)
		{
			s_was_active = 0U;
			s_breather_ticks = 0U;
			QuakeIn_ResetState();
		}
		return;
	}

	now_ms = QuakeSys_GetTicksMs();
	if (s_was_active == 0U)
	{
		s_was_active = 1U;
		s_prev_frame_ms = now_ms;
		s_fps_window_ms = now_ms;
		s_fps_frames = 0UL;
		s_last_card_ms = 0UL;
		QuakeVid_RequestFullRefresh();
	}

	switch (s_qstate)
	{
		case QSTATE_IDLE:
			QuakeSys_PreloadInit();
			s_qstate = QSTATE_PRELOAD;
			gQuake.State = QSTATE_PRELOAD;
			break;

		case QSTATE_PRELOAD:
		{
			int rc = QuakeSys_PreloadStep(s_tick);
			QuakeVid_CheckBackButton();
			if (rc == 1)
			{
				s_qstate = QSTATE_INIT;
				gQuake.State = QSTATE_INIT;
				QuakeVid_DrawStatusCard("QUAKE 3D ENGINE", "INITIALIZING HOST...",
					"USER/Quake/id1/pak0.pak", QuakeSys_GetStatusText(), 1U, 0U);
			}
			else if (rc == -2)
			{
				s_qstate = QSTATE_ERROR;
				gQuake.State = QSTATE_ERROR;
				QuakeVid_DrawStatusCard("QUAKE 3D ENGINE", QuakeSys_GetStatusText(),
					"PAK: USER/Quake/id1/pak0.pak", "CHECK MEMORY / PAK FILE", 1U, 1U);
			}
			else if ((s_last_card_ms == 0UL) || ((now_ms - s_last_card_ms) >= 150UL))
			{
				char line3[80];
				s_last_card_ms = now_ms;
				snprintf(line3, sizeof(line3), "PRELOAD: %lu / %lu B",
					QuakeSys_GetPreloadBytes(), QuakeSys_GetFileLength());
				QuakeVid_DrawStatusCard("QUAKE 3D ENGINE", QuakeSys_GetStatusText(),
					"PAK: USER/Quake/id1/pak0.pak", line3, 1U, (rc == -1) ? 1U : 0U);
			}
			break;
		}

		case QSTATE_INIT:
		{
			quakeparms_t parms;
			int jmp_rc;
			if (s_heap == 0)
			{
				s_heap_size = 10 * 1024 * 1024;
				s_heap = (unsigned char *)malloc((size_t)s_heap_size);
				if (s_heap == 0)
				{
					s_heap_size = 8 * 1024 * 1024;
					s_heap = (unsigned char *)malloc((size_t)s_heap_size);
				}
				if (s_heap == 0)
				{
					QuakeSys_SetStatusText("HEAP MALLOC FAILED (8 MB)");
					s_qstate = QSTATE_ERROR;
					gQuake.State = QSTATE_ERROR;
					break;
				}
			}
			memset(&parms, 0, sizeof(parms));
			parms.basedir = ".";
			parms.cachedir = "";
			parms.argc = 3;
			parms.argv = s_argv;
			parms.memsize = s_heap_size;
			parms.membase = s_heap;

			g_quake_fatal_code = 0;
			jmp_rc = setjmp(g_quake_fatal_jmp);
			if (jmp_rc == 0)
			{
				QuakeSys_SetStatusText("HOST_INIT START");
				Host_Init(&parms);
				QuakeVid_RequestFullRefresh();
				s_prev_frame_ms = QuakeSys_GetTicksMs();
				s_fps_window_ms = s_prev_frame_ms;
				s_fps_frames = 0UL;
				s_qstate = QSTATE_RUN;
				gQuake.State = QSTATE_RUN;
			}
			else if (jmp_rc == 2)
			{
				gPpcUi.RequestScreen = 0U;
			}
			else
			{
				s_qstate = QSTATE_ERROR;
				gQuake.State = QSTATE_ERROR;
				QuakeVid_DrawStatusCard("QUAKE 3D ERROR", QuakeSys_GetStatusText(),
					"ENGINE HALTED SAFELY", "TAP BACK TO RETURN", 1U, 1U);
			}
			break;
		}

		case QSTATE_RUN:
		{
			unsigned long dt_ms = now_ms - s_prev_frame_ms;
			unsigned long t0_ms = now_ms;
			unsigned long frame_ms;
			float dt;
			int jmp_rc;

			if ((QuakeSys_IsArsim() == 0U) && (s_breather_ticks > 0U))
			{
				s_breather_ticks--;
				QuakeIn_PollTouch();
				break;
			}

			s_prev_frame_ms = now_ms;
			dt = (float)dt_ms * 0.001f;
			if (dt < 0.005f) dt = 0.005f;
			if (dt > 0.05f) dt = 0.05f;

			g_quake_fatal_code = 0;
			jmp_rc = setjmp(g_quake_fatal_jmp);
			if (jmp_rc == 0)
			{
				Host_Frame(dt);
			}
			else if (jmp_rc == 2)
			{
				gPpcUi.RequestScreen = 0U;
				break;
			}
			else
			{
				s_qstate = QSTATE_ERROR;
				gQuake.State = QSTATE_ERROR;
				QuakeVid_DrawStatusCard("QUAKE 3D ERROR", QuakeSys_GetStatusText(),
					"ENGINE HALTED SAFELY", "TAP BACK TO RETURN", 1U, 1U);
				break;
			}

			s_frame_counter++;
			s_fps_frames++;
			now_ms = QuakeSys_GetTicksMs();
			frame_ms = now_ms - t0_ms;
			if (QuakeSys_IsArsim() == 0U)
			{
				s_breather_ticks = (frame_ms >= 45UL) ? 2U : ((frame_ms >= 22UL) ? 1U : 0U);
			}
			gQuake.LastFrameUs = frame_ms * 1000UL;
			gQuake.FrameCounter = s_frame_counter;
			gQuake.DirectFbActive = QuakeVid_IsDirectFbActive() ? 1 : 0;
			if ((now_ms - s_fps_window_ms) >= 1000UL)
			{
				unsigned long el = now_ms - s_fps_window_ms;
				s_fps = (unsigned short)(((s_fps_frames * 1000UL) + (el / 2UL)) / el);
				s_fps_frames = 0UL;
				s_fps_window_ms = now_ms;
				gQuake.Fps = s_fps;
			}
			break;
		}

		case QSTATE_ERROR:
			QuakeVid_CheckBackButton();
			if ((s_last_card_ms == 0UL) || ((now_ms - s_last_card_ms) >= 500UL))
			{
				s_last_card_ms = now_ms;
				QuakeVid_DrawStatusCard("QUAKE 3D ENGINE", QuakeSys_GetStatusText(),
					"PAK: USER/Quake/id1/pak0.pak", "TAP BACK TO MONITOR", 1U, 1U);
			}
			break;

		default:
			break;
	}
}

void _EXIT ProgramExit(void)
{
	if (s_heap != 0)
	{
		free(s_heap);
		s_heap = 0;
	}
	QuakeSys_PreloadExit();
	gQuake.DirectFbActive = 0;
}
