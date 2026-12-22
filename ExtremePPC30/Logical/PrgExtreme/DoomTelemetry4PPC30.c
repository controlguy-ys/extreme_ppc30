#include <string.h>

#include "DoomStream4PPC30.h"
#include "doomdef.h"
#include "doomstat.h"
#include "d_player.h"
#include "p_mobj.h"

void DoomGeneric_FillStreamTelemetry(doom_stream_telem_t *out)
{
	if (out == 0)
	{
		return;
	}
	memset(out, 0, sizeof(*out));

	out->gamestate = (signed long)gamestate;
	out->gameepisode = (signed long)gameepisode;
	out->gamemap = (signed long)gamemap;
	out->gametic = (unsigned long)gametic;
	if (menuactive)
	{
		out->flags |= 2U;
	}
	if (demoplayback)
	{
		out->flags |= 4U;
	}
	if (usergame)
	{
		out->flags |= 8U;
	}
	if ((gamestate == GS_LEVEL) && (consoleplayer >= 0) &&
		(consoleplayer < MAXPLAYERS) && playeringame[consoleplayer])
	{
		const player_t *p = &players[consoleplayer];
		out->health = (signed short)p->health;
		out->armor = (signed short)p->armorpoints;
		out->ammo = (signed short)p->ammo[0];
		out->killcount = (signed short)p->killcount;
		if (p->mo != 0)
		{
			out->player_x = (signed long)p->mo->x;
			out->player_y = (signed long)p->mo->y;
			out->player_angle = (unsigned long)p->mo->angle;
		}
	}
}
