#include <bur/plctypes.h>
#include <bur/plc.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalTouch.h"
#include "PpcUiSampleApp.h"
#include "DoomInput4PPC30.h"
#include "DoomTouch4PPC30.h"
#include "doomkeys.h"

/*
 * 4PPC30 DOOM Input & Timing Adapter.
 * Consumes unified PpcHalTouch state (single VA_GetTouchAction poll per cycle)
 * and supports edge-triggered gDoomInput overrides plus the translucent touch pad.
 * Tapping HMI always switches back to Screen 0 (MONITOR), even when PAD is hidden.
 */

enum
{
	DOOM_KEY_QUEUE_SIZE = 64,
	DOOM_BTN_COUNT = 11,
	DOOM_HOLD_KEY_COUNT = 10
};

typedef struct
{
	unsigned char pressed;
	unsigned char key;
} doom_key_ev_t;

typedef struct
{
	unsigned char prev;
	unsigned char key;
} doom_btn_state_t;

static const doom_touch_btn_t s_touch_btns[DOOM_TBTN_COUNT] =
{
	{  12U,   9U,  88U,  39U, "MENU", 2U },
	{ 108U,   9U,  76U,  39U, "PAD",  2U },
	{ 192U,   9U,  72U,  39U, "HMI",  2U },
	{  16U, 268U,  72U,  72U, "\\",   0U },
	{  92U, 268U,  72U,  72U, "^",    0U },
	{ 168U, 268U,  72U,  72U, "/",    0U },
	{  16U, 344U,  72U,  72U, "<",    0U },
	{ 168U, 344U,  72U,  72U, ">",    0U },
	{  16U, 420U,  72U,  72U, "SL",   0U },
	{  92U, 420U,  72U,  72U, "v",    0U },
	{ 168U, 420U,  72U,  72U, "SR",   0U },
	{ 780U, 268U,  88U,  72U, "RUN",  0U },
	{ 780U, 346U,  88U,  72U, "OK",   0U },
	{ 780U, 424U,  88U,  72U, "WPN",  0U },
	{ 876U, 268U, 132U,  96U, "USE",  0U },
	{ 876U, 372U, 132U, 124U, "FIRE", 1U }
};

static const unsigned char s_hold_keys[DOOM_HOLD_KEY_COUNT] =
{
	KEY_UPARROW,
	KEY_DOWNARROW,
	KEY_LEFTARROW,
	KEY_RIGHTARROW,
	KEY_STRAFE_L,
	KEY_STRAFE_R,
	KEY_FIRE,
	KEY_USE,
	KEY_ENTER,
	KEY_ESCAPE
};

static const unsigned char s_wpn_keys[4] = { '2', '3', '4', '1' };

static doom_key_ev_t key_queue[DOOM_KEY_QUEUE_SIZE];
static unsigned int key_head;
static unsigned int key_tail;
static unsigned int key_count;

static doom_btn_state_t btn_states[DOOM_BTN_COUNT];
static unsigned short prev_key_override;

static unsigned long s_prev_btn_mask = 0UL;
static unsigned long s_touch_btn_mask = 0UL;
static unsigned long s_prev_hold_key_mask = 0UL;
static unsigned char s_run_latched = 0U;
static unsigned char s_pad_visible = 1U;
static unsigned char s_wpn_idx = 0U;
static unsigned char s_wpn_active_key = 0U;
static unsigned long s_overlay_rev = 1UL;

const doom_touch_btn_t *DoomTouch_GetButtons(unsigned int *count_out)
{
	if (count_out != 0)
	{
		*count_out = (unsigned int)DOOM_TBTN_COUNT;
	}
	return s_touch_btns;
}

unsigned long DoomInput_GetTouchVisualMask(void)
{
	return s_touch_btn_mask | ((s_run_latched != 0U) ? (1UL << DOOM_TBTN_RUN) : 0UL);
}

unsigned char DoomInput_IsTouchPadVisible(void)
{
	return s_pad_visible;
}

unsigned long DoomInput_GetOverlayRev(void)
{
	return s_overlay_rev;
}

void DoomInput_PushKey(int pressed, unsigned char doomKey)
{
	if ((doomKey == 0U) || (key_count >= DOOM_KEY_QUEUE_SIZE))
	{
		return;
	}
	key_queue[key_head].pressed = (pressed != 0) ? 1U : 0U;
	key_queue[key_head].key = doomKey;
	key_head = (key_head + 1U) % DOOM_KEY_QUEUE_SIZE;
	key_count++;
	if (pressed != 0)
	{
		gDoom.LastDoomKey = (unsigned short)doomKey;
	}
}

static void sync_button(unsigned int idx, unsigned char cur, unsigned char key)
{
	btn_states[idx].key = key;
	if (cur != btn_states[idx].prev)
	{
		btn_states[idx].prev = cur;
		DoomInput_PushKey((cur != 0U) ? 1 : 0, key);
	}
}

static void release_all_touch_keys(void)
{
	unsigned int i;
	for (i = 0U; i < (unsigned int)DOOM_HOLD_KEY_COUNT; i++)
	{
		if ((s_prev_hold_key_mask & (1UL << i)) != 0UL)
		{
			DoomInput_PushKey(0, s_hold_keys[i]);
		}
	}
	if (s_wpn_active_key != 0U)
	{
		DoomInput_PushKey(0, s_wpn_active_key);
		s_wpn_active_key = 0U;
	}
	s_prev_hold_key_mask = 0UL;
	s_prev_btn_mask = 0UL;
	s_touch_btn_mask = 0UL;
}

static int hit_test_touch(unsigned long x, unsigned long y,
	unsigned long *out_btn_mask, unsigned long *out_hold_mask)
{
	unsigned int i;
	int hit_idx = -1;

	*out_btn_mask = 0UL;
	*out_hold_mask = 0UL;

	for (i = 0U; i < (unsigned int)DOOM_TBTN_COUNT; i++)
	{
		const doom_touch_btn_t *b = &s_touch_btns[i];
		if ((s_pad_visible == 0U) &&
			(i != DOOM_TBTN_MENU) && (i != DOOM_TBTN_PAD) && (i != DOOM_TBTN_HMI))
		{
			continue;
		}
		if ((x >= (unsigned long)b->x) && (x < (unsigned long)(b->x + b->w)) &&
			(y >= (unsigned long)b->y) && (y < (unsigned long)(b->y + b->h)))
		{
			hit_idx = (int)i;
			*out_btn_mask = (1UL << i);
			break;
		}
	}

	if (hit_idx < 0)
	{
		if ((x >= 248UL) && (x <= 775UL) && (y >= 60UL) && (y <= 500UL))
		{
			*out_hold_mask = (1UL << 8);
		}
		return -1;
	}

	switch ((unsigned int)hit_idx)
	{
		case DOOM_TBTN_MENU:  *out_hold_mask = (1UL << 9); break;
		case DOOM_TBTN_FL:    *out_hold_mask = (1UL << 0) | (1UL << 2); break;
		case DOOM_TBTN_FWD:   *out_hold_mask = (1UL << 0); break;
		case DOOM_TBTN_FR:    *out_hold_mask = (1UL << 0) | (1UL << 3); break;
		case DOOM_TBTN_LEFT:  *out_hold_mask = (1UL << 2); break;
		case DOOM_TBTN_RIGHT: *out_hold_mask = (1UL << 3); break;
		case DOOM_TBTN_SL:    *out_hold_mask = (1UL << 4); break;
		case DOOM_TBTN_BACK:  *out_hold_mask = (1UL << 1); break;
		case DOOM_TBTN_SR:    *out_hold_mask = (1UL << 5); break;
		case DOOM_TBTN_OK:    *out_hold_mask = (1UL << 8); break;
		case DOOM_TBTN_USE:   *out_hold_mask = (1UL << 7); break;
		case DOOM_TBTN_FIRE:  *out_hold_mask = (1UL << 6); break;
		default: break;
	}
	return hit_idx;
}

static void poll_hal_touch(void)
{
	const ppc_touch_state_t *t = PpcHalTouch_GetState();
	unsigned long new_btn_mask = 0UL;
	unsigned long new_hold_mask = 0UL;
	unsigned long rising_mask;
	unsigned long old_vis_mask;
	unsigned long new_vis_mask;
	unsigned char old_pad_vis;
	unsigned int i;

	gDoom.TouchX = (unsigned short)t->x;
	gDoom.TouchY = (unsigned short)t->y;
	if (t->down != 0U)
	{
		gDoom.TouchActive = 1;
		(void)hit_test_touch((unsigned long)t->x, (unsigned long)t->y, &new_btn_mask, &new_hold_mask);
	}
	else
	{
		gDoom.TouchActive = 0;
	}

	old_vis_mask = DoomInput_GetTouchVisualMask();
	old_pad_vis = s_pad_visible;
	rising_mask = new_btn_mask & (~s_prev_btn_mask);

	if ((rising_mask & (1UL << DOOM_TBTN_HMI)) != 0UL)
	{
		release_all_touch_keys();
		s_overlay_rev++;
		PpcUiSample_RequestScreen(PPC_SCREEN_MONITOR);
		return;
	}

	if ((rising_mask & (1UL << DOOM_TBTN_PAD)) != 0UL)
	{
		s_pad_visible = (s_pad_visible != 0U) ? 0U : 1U;
		if (s_pad_visible == 0U)
		{
			new_btn_mask &= ((1UL << DOOM_TBTN_MENU) | (1UL << DOOM_TBTN_PAD) | (1UL << DOOM_TBTN_HMI));
			new_hold_mask &= (1UL << 9);
		}
	}

	if ((s_pad_visible != 0U) && ((rising_mask & (1UL << DOOM_TBTN_RUN)) != 0UL))
	{
		s_run_latched = (s_run_latched != 0U) ? 0U : 1U;
		DoomInput_PushKey((s_run_latched != 0U) ? 1 : 0, KEY_RSHIFT);
	}

	if ((s_pad_visible != 0U) && ((rising_mask & (1UL << DOOM_TBTN_WPN)) != 0UL))
	{
		if (s_wpn_active_key != 0U)
		{
			DoomInput_PushKey(0, s_wpn_active_key);
		}
		s_wpn_active_key = s_wpn_keys[s_wpn_idx];
		s_wpn_idx = (unsigned char)((s_wpn_idx + 1U) & 3U);
		DoomInput_PushKey(1, s_wpn_active_key);
	}
	else if (((new_btn_mask & (1UL << DOOM_TBTN_WPN)) == 0UL) && (s_wpn_active_key != 0U))
	{
		DoomInput_PushKey(0, s_wpn_active_key);
		s_wpn_active_key = 0U;
	}

	for (i = 0U; i < (unsigned int)DOOM_HOLD_KEY_COUNT; i++)
	{
		unsigned long bit = (1UL << i);
		unsigned long was = s_prev_hold_key_mask & bit;
		unsigned long now = new_hold_mask & bit;
		if (was != now)
		{
			DoomInput_PushKey((now != 0UL) ? 1 : 0, s_hold_keys[i]);
		}
	}

	s_prev_hold_key_mask = new_hold_mask;
	s_prev_btn_mask = new_btn_mask;
	s_touch_btn_mask = new_btn_mask;

	new_vis_mask = DoomInput_GetTouchVisualMask();
	if ((new_vis_mask != old_vis_mask) || (s_pad_visible != old_pad_vis))
	{
		s_overlay_rev++;
	}
}

void DoomInput_Init(void)
{
	unsigned int i;

	key_head = 0U;
	key_tail = 0U;
	key_count = 0U;
	prev_key_override = 0U;

	s_prev_btn_mask = 0UL;
	s_touch_btn_mask = 0UL;
	s_prev_hold_key_mask = 0UL;
	s_run_latched = 0U;
	s_pad_visible = 1U;
	s_wpn_idx = 0U;
	s_wpn_active_key = 0U;
	s_overlay_rev = 1UL;

	for (i = 0U; i < DOOM_BTN_COUNT; i++)
	{
		btn_states[i].prev = 0U;
		btn_states[i].key = 0U;
	}

	gDoom.TouchActive = 0;
	gDoom.TouchX = 0U;
	gDoom.TouchY = 0U;
	gDoom.LastDoomKey = 0U;
}

void DoomInput_Cyclic(void)
{
	unsigned short ovr;

	sync_button(0U, gDoomInput.bForward ? 1U : 0U, KEY_UPARROW);
	sync_button(1U, gDoomInput.bBack ? 1U : 0U, KEY_DOWNARROW);
	sync_button(2U, gDoomInput.bLeft ? 1U : 0U, KEY_LEFTARROW);
	sync_button(3U, gDoomInput.bRight ? 1U : 0U, KEY_RIGHTARROW);
	sync_button(4U, gDoomInput.bStrafeLeft ? 1U : 0U, KEY_STRAFE_L);
	sync_button(5U, gDoomInput.bStrafeRight ? 1U : 0U, KEY_STRAFE_R);
	sync_button(6U, gDoomInput.bFire ? 1U : 0U, KEY_FIRE);
	sync_button(7U, gDoomInput.bUse ? 1U : 0U, KEY_USE);
	sync_button(8U, gDoomInput.bEnter ? 1U : 0U, KEY_ENTER);
	sync_button(9U, gDoomInput.bEscape ? 1U : 0U, KEY_ESCAPE);
	sync_button(10U, gDoomInput.bWeaponNext ? 1U : 0U, '2');

	ovr = gDoomInput.nKeyOverride;
	if (ovr != prev_key_override)
	{
		if ((prev_key_override != 0U) && (prev_key_override <= 255U))
		{
			DoomInput_PushKey(0, (unsigned char)prev_key_override);
		}
		if ((ovr != 0U) && (ovr <= 255U))
		{
			DoomInput_PushKey(1, (unsigned char)ovr);
		}
		prev_key_override = ovr;
	}

	poll_hal_touch();
}

unsigned int DoomInput_GetTicksMs(void)
{
	return PpcHalTouch_GetTicksMs();
}

unsigned long DoomInput_GetTicksUs(void)
{
	return PpcHalTouch_GetTicksUs();
}

int DoomInput_GetKey(int *pressed, unsigned char *doomKey)
{
	if (key_count == 0U)
	{
		if (pressed != 0)
		{
			*pressed = 0;
		}
		if (doomKey != 0)
		{
			*doomKey = 0U;
		}
		return 0;
	}

	if (pressed != 0)
	{
		*pressed = (int)key_queue[key_tail].pressed;
	}
	if (doomKey != 0)
	{
		*doomKey = key_queue[key_tail].key;
	}
	key_tail = (key_tail + 1U) % DOOM_KEY_QUEUE_SIZE;
	key_count--;
	return 1;
}
