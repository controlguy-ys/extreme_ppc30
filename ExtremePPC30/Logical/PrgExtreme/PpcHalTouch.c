#include <bur/plctypes.h>
#include <bur/plc.h>
#include <astime.h>
#include <visapi.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"

/*
 * Unified 50 Hz touch & timing HAL for 4PPC30.101G-23B (local Elo touch + VNC pointer).
 * Note: VISAPI TouchAction struct layout is { status, y, x } (Y before X).
 */

static ppc_touch_state_t s_state;
static TouchAction s_raw_action;
static unsigned char s_pending = 0U;
static unsigned long s_poll_div = 0UL;

void PpcHalTouch_Init(void)
{
	s_state.down = 0U;
	s_state.just_pressed = 0U;
	s_state.just_released = 0U;
	s_state.x = 0;
	s_state.y = 0;
	s_state.prev_x = 0;
	s_state.prev_y = 0;
	s_state.press_x = 0;
	s_state.press_y = 0;
	s_raw_action.status = 0UL;
	s_raw_action.y = 0UL;
	s_raw_action.x = 0UL;
	s_pending = 0U;
	s_poll_div = 0UL;
	gPpcUi.TouchActive = 0;
	gPpcUi.TouchX = 0U;
	gPpcUi.TouchY = 0U;
}

void PpcHalTouch_ResetEdges(void)
{
	s_state.just_pressed = 0U;
	s_state.just_released = 0U;
}

void PpcHalTouch_Poll(void)
{
	VCHANDLE vc_handle;
	unsigned short st;
	unsigned char was_down = s_state.down;
	unsigned char now_down;
	signed short nx;
	signed short ny;

	/* Clear one-shot edges every cyclic tick */
	s_state.just_pressed = 0U;
	s_state.just_released = 0U;

	s_poll_div++;
	if ((s_pending == 0U) && ((s_poll_div % 2UL) != 0UL))
	{
		return;
	}

	vc_handle = (VCHANDLE)PpcHalDisp_GetVcHandle();
	if (vc_handle == 0UL)
	{
		return;
	}

	st = VA_Saccess(1, vc_handle);
	if (st != 0U)
	{
		return;
	}

	st = VA_GetTouchAction(1, vc_handle, 1UL, (unsigned long)&s_raw_action);
	(void)VA_Srelease(1, vc_handle);

	if (st == 7000U)
	{
		s_pending = 1U;
		return;
	}
	s_pending = 0U;
	if (st != 0U)
	{
		return;
	}

	nx = (signed short)((s_raw_action.x >= PPC_LCD_W) ? (PPC_LCD_W - 1UL) : s_raw_action.x);
	ny = (signed short)((s_raw_action.y >= PPC_LCD_H) ? (PPC_LCD_H - 1UL) : s_raw_action.y);
	now_down = (s_raw_action.status == 1UL) ? 1U : 0U;

	s_state.prev_x = s_state.x;
	s_state.prev_y = s_state.y;
	s_state.x = nx;
	s_state.y = ny;
	s_state.down = now_down;

	if ((now_down != 0U) && (was_down == 0U))
	{
		s_state.just_pressed = 1U;
		s_state.press_x = nx;
		s_state.press_y = ny;
	}
	else if ((now_down == 0U) && (was_down != 0U))
	{
		s_state.just_released = 1U;
	}

	gPpcUi.TouchActive = now_down ? 1 : 0;
	gPpcUi.TouchX = (unsigned short)nx;
	gPpcUi.TouchY = (unsigned short)ny;
}

const ppc_touch_state_t *PpcHalTouch_GetState(void)
{
	return &s_state;
}

unsigned int PpcHalTouch_GetTicksMs(void)
{
	return (unsigned int)clock_ms();
}

unsigned long PpcHalTouch_GetTicksUs(void)
{
	return ((unsigned long)clock_ms()) * 1000UL;
}
