#ifndef DOOM_STREAM_4PPC30_H
#define DOOM_STREAM_4PPC30_H

typedef struct
{
	signed long gamestate;
	signed long gameepisode;
	signed long gamemap;
	signed long player_x;
	signed long player_y;
	unsigned long player_angle;
	unsigned long gametic;
	signed short health;
	signed short armor;
	signed short ammo;
	signed short killcount;
	unsigned short flags;
} doom_stream_telem_t;

void DoomStream_Init(void);
void DoomStream_Cyclic(void);
void DoomStream_OnFrame(const unsigned char *indexed_pixels,
	const unsigned long *pal32, unsigned long frame_no, unsigned long clock_ms);
void DoomStream_Exit(void);

void DoomGeneric_FillStreamTelemetry(doom_stream_telem_t *out);

#endif
