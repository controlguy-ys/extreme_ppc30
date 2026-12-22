#ifndef DOOM_TOUCH_4PPC30_H
#define DOOM_TOUCH_4PPC30_H

enum
{
	DOOM_TBTN_MENU = 0,
	DOOM_TBTN_PAD = 1,
	DOOM_TBTN_HMI = 2,
	DOOM_TBTN_FL = 3,
	DOOM_TBTN_FWD = 4,
	DOOM_TBTN_FR = 5,
	DOOM_TBTN_LEFT = 6,
	DOOM_TBTN_RIGHT = 7,
	DOOM_TBTN_SL = 8,
	DOOM_TBTN_BACK = 9,
	DOOM_TBTN_SR = 10,
	DOOM_TBTN_RUN = 11,
	DOOM_TBTN_OK = 12,
	DOOM_TBTN_WPN = 13,
	DOOM_TBTN_USE = 14,
	DOOM_TBTN_FIRE = 15,
	DOOM_TBTN_COUNT = 16
};

typedef struct
{
	unsigned short x;
	unsigned short y;
	unsigned short w;
	unsigned short h;
	const char *label;
	unsigned char style;
} doom_touch_btn_t;

const doom_touch_btn_t *DoomTouch_GetButtons(unsigned int *count_out);

#endif
