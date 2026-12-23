#ifndef PPC_HAL_TOUCH_H
#define PPC_HAL_TOUCH_H

typedef struct
{
	unsigned char down;
	unsigned char just_pressed;
	unsigned char just_released;
	signed short x;
	signed short y;
	signed short prev_x;
	signed short prev_y;
	signed short press_x;
	signed short press_y;
} ppc_touch_state_t;

void PpcHalTouch_Init(void);
void PpcHalTouch_Poll(void);
void PpcHalTouch_ResetEdges(void);
void PpcHalTouch_InjectRemote(signed short x, signed short y, unsigned char down);

const ppc_touch_state_t *PpcHalTouch_GetState(void);
unsigned int PpcHalTouch_GetTicksMs(void);
unsigned long PpcHalTouch_GetTicksUs(void);

#endif
