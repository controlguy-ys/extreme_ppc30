#include <bur/plctypes.h>
#include <bur/plc.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "quakedef.h"
#include "sys_br.h"

/*
 * Touch & remote-pointer input driver for WinQuake on 4PPC30.101G-23B.
 * Reads gPpcUi.TouchActive/X/Y (already polled by PrgExtreme including :8080 web mirror),
 * drives the 16-button translucent overlay, injects Key_Event(), and maps center drag
 * to smooth yaw/pitch freelook.
 */

typedef struct
{
	unsigned short x, y, w, h;
} q_hit_t;

static const q_hit_t s_hits[16] =
{
	{  12U,   9U,  88U,  39U }, /* 0: MENU */
	{ 108U,   9U,  76U,  39U }, /* 1: PAD */
	{ 192U,   9U,  72U,  39U }, /* 2: HMI */
	{  16U, 268U,  72U,  72U }, /* 3: FL */
	{  92U, 268U,  72U,  72U }, /* 4: FWD */
	{ 168U, 268U,  72U,  72U }, /* 5: FR */
	{  16U, 344U,  72U,  72U }, /* 6: LEFT */
	{ 168U, 344U,  72U,  72U }, /* 7: RIGHT */
	{  16U, 420U,  72U,  72U }, /* 8: SL */
	{  92U, 420U,  72U,  72U }, /* 9: BACK */
	{ 168U, 420U,  72U,  72U }, /* 10: SR */
	{ 780U, 268U,  88U,  72U }, /* 11: RUN */
	{ 780U, 346U,  88U,  72U }, /* 12: OK */
	{ 780U, 424U,  88U,  72U }, /* 13: WPN */
	{ 876U, 268U, 132U,  96U }, /* 14: JUMP */
	{ 876U, 372U, 132U, 124U }  /* 15: FIRE */
};

static const int s_hold_keys[10] =
{
	K_UPARROW, K_DOWNARROW, K_LEFTARROW, K_RIGHTARROW,
	',', '.', K_CTRL, K_SPACE, K_ENTER, K_ESCAPE
};

static const int s_wpn_keys[5] = { '2', '3', '4', '5', '1' };

static unsigned char s_pad_visible = 1U;
static unsigned char s_run_latched = 0U;
static unsigned char s_wpn_idx = 0U;
static int s_wpn_active_key = 0;
static unsigned long s_prev_btn_mask = 0UL;
static unsigned long s_touch_btn_mask = 0UL;
static unsigned long s_prev_hold_mask = 0UL;
static unsigned long s_overlay_rev = 1UL;

static unsigned char s_drag_active = 0U;
static unsigned char s_wait_release = 0U;
static signed short s_drag_px = 0;
static signed short s_drag_py = 0;
static float s_look_dx = 0.0f;
static float s_look_dy = 0.0f;

static void sync_key_bit(unsigned long mask, unsigned long bit, int key)
{
	qboolean now = ((mask & (1UL << bit)) != 0UL) ? true : false;
	qboolean prev = ((s_prev_hold_mask & (1UL << bit)) != 0UL) ? true : false;
	if (now != prev)
	{
		Key_Event(key, now);
	}
}

void QuakeIn_ResetState(void)
{
	unsigned int i;
	for (i = 0U; i < 10U; i++)
	{
		if ((s_prev_hold_mask & (1UL << i)) != 0UL)
		{
			Key_Event(s_hold_keys[i], false);
		}
	}
	if (s_wpn_active_key != 0)
	{
		Key_Event(s_wpn_active_key, false);
		s_wpn_active_key = 0;
	}
	if (s_run_latched != 0U)
	{
		Key_Event(K_SHIFT, false);
		s_run_latched = 0U;
	}
	s_prev_btn_mask = 0UL;
	s_touch_btn_mask = 0UL;
	s_prev_hold_mask = 0UL;
	s_drag_active = 0U;
	s_wait_release = 1U;
	s_look_dx = 0.0f;
	s_look_dy = 0.0f;
	s_overlay_rev++;
}

unsigned char QuakeIn_IsPadVisible(void)
{
	return s_pad_visible;
}

unsigned long QuakeIn_GetTouchVisualMask(void)
{
	unsigned long m = s_touch_btn_mask;
	if (s_run_latched != 0U) m |= (1UL << 11);
	return m;
}

unsigned long QuakeIn_GetOverlayRev(void)
{
	return s_overlay_rev;
}

void QuakeIn_PollTouch(void)
{
	unsigned long cur_btn_mask = 0UL;
	unsigned long cur_hold_mask = 0UL;
	unsigned long pressed_edges;
	unsigned long released_edges;
	unsigned int i;

	if (gPpcUi.ActiveScreen != 9U)
	{
		return;
	}

	if (s_wait_release != 0U)
	{
		if (gPpcUi.TouchActive == 0)
		{
			s_wait_release = 0U;
		}
		else
		{
			return;
		}
	}

	if (gPpcUi.TouchActive != 0)
	{
		signed short tx = (signed short)gPpcUi.TouchX;
		signed short ty = (signed short)gPpcUi.TouchY;
		int hit = -1;
		for (i = 0U; i < 16U; i++)
		{
			if ((s_pad_visible == 0U) && (i >= 3U)) continue;
			if ((tx >= (signed short)s_hits[i].x) &&
				(tx < (signed short)(s_hits[i].x + s_hits[i].w)) &&
				(ty >= (signed short)s_hits[i].y) &&
				(ty < (signed short)(s_hits[i].y + s_hits[i].h)))
			{
				hit = (int)i;
				break;
			}
		}
		if (hit >= 0)
		{
			cur_btn_mask |= (1UL << (unsigned int)hit);
			s_drag_active = 0U;
		}
		else
		{
			if (s_drag_active != 0U)
			{
				s_look_dx += (float)(tx - s_drag_px);
				s_look_dy += (float)(ty - s_drag_py);
			}
			s_drag_active = 1U;
			s_drag_px = tx;
			s_drag_py = ty;
		}
	}
	else
	{
		s_drag_active = 0U;
	}

	pressed_edges = cur_btn_mask & (~s_prev_btn_mask);
	released_edges = (~cur_btn_mask) & s_prev_btn_mask;

	if ((pressed_edges & (1UL << 1)) != 0UL)
	{
		s_pad_visible = s_pad_visible ? 0U : 1U;
		s_overlay_rev++;
	}
	if ((pressed_edges & (1UL << 2)) != 0UL)
	{
		gPpcUi.RequestScreen = 0U;
		s_prev_btn_mask = cur_btn_mask;
		s_touch_btn_mask = cur_btn_mask;
		s_overlay_rev++;
		return;
	}
	if ((pressed_edges & (1UL << 11)) != 0UL)
	{
		s_run_latched = s_run_latched ? 0U : 1U;
		Key_Event(K_SHIFT, s_run_latched ? true : false);
		s_overlay_rev++;
	}
	if ((pressed_edges & (1UL << 13)) != 0UL)
	{
		int wk = s_wpn_keys[s_wpn_idx];
		s_wpn_idx = (unsigned char)((s_wpn_idx + 1U) % 5U);
		if (s_wpn_active_key != 0) Key_Event(s_wpn_active_key, false);
		s_wpn_active_key = wk;
		Key_Event(wk, true);
	}
	if ((released_edges & (1UL << 13)) != 0UL)
	{
		if (s_wpn_active_key != 0)
		{
			Key_Event(s_wpn_active_key, false);
			s_wpn_active_key = 0;
		}
	}

	if (cur_btn_mask != s_prev_btn_mask)
	{
		s_overlay_rev++;
	}
	s_prev_btn_mask = cur_btn_mask;
	s_touch_btn_mask = cur_btn_mask;

	if ((cur_btn_mask & (1UL << 4)) != 0UL) cur_hold_mask |= (1UL << 0);
	if ((cur_btn_mask & (1UL << 3)) != 0UL) cur_hold_mask |= (1UL << 0) | (1UL << 2);
	if ((cur_btn_mask & (1UL << 5)) != 0UL) cur_hold_mask |= (1UL << 0) | (1UL << 3);
	if ((cur_btn_mask & (1UL << 9)) != 0UL) cur_hold_mask |= (1UL << 1);
	if ((cur_btn_mask & (1UL << 6)) != 0UL) cur_hold_mask |= (1UL << 2);
	if ((cur_btn_mask & (1UL << 7)) != 0UL) cur_hold_mask |= (1UL << 3);
	if ((cur_btn_mask & (1UL << 8)) != 0UL) cur_hold_mask |= (1UL << 4);
	if ((cur_btn_mask & (1UL << 10)) != 0UL) cur_hold_mask |= (1UL << 5);
	if ((cur_btn_mask & (1UL << 15)) != 0UL) cur_hold_mask |= (1UL << 6);
	if ((cur_btn_mask & (1UL << 14)) != 0UL) cur_hold_mask |= (1UL << 7);
	if ((cur_btn_mask & (1UL << 12)) != 0UL) cur_hold_mask |= (1UL << 8);
	if ((cur_btn_mask & (1UL << 0)) != 0UL) cur_hold_mask |= (1UL << 9);

	for (i = 0U; i < 10U; i++)
	{
		sync_key_bit(cur_hold_mask, i, s_hold_keys[i]);
	}
	s_prev_hold_mask = cur_hold_mask;
}

void IN_Init(void)
{
	QuakeIn_ResetState();
}

void IN_Shutdown(void)
{
	QuakeIn_ResetState();
}

void IN_Commands(void)
{
}

void IN_Move(usercmd_t *cmd)
{
	(void)cmd;
	if ((s_look_dx != 0.0f) || (s_look_dy != 0.0f))
	{
		cl.viewangles[YAW] -= s_look_dx * 0.25f;
		cl.viewangles[PITCH] += s_look_dy * 0.18f;
		if (cl.viewangles[PITCH] > 80.0f) cl.viewangles[PITCH] = 80.0f;
		if (cl.viewangles[PITCH] < -70.0f) cl.viewangles[PITCH] = -70.0f;
		s_look_dx = 0.0f;
		s_look_dy = 0.0f;
	}
}
