#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <AsIODiag.h>
#include <astime.h>
#include <FileIO.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "quakedef.h"
#include "sys_br.h"

/*
 * B&R Automation Runtime system & async FileIO RAM-preload adapter for Quake 1.
 * Uses base FileRead in 64 KB cyclic chunks to preload USER/Quake/id1/pak0.pak
 * into DRAM (avoids blocking RT cyclic tasks and avoids FileReadEx errors).
 */

enum
{
	QPAK_CHUNK_BYTES = 65536UL,
	QPAK_MAX_BYTES = (24UL * 1024UL * 1024UL),
	QPAK_HEADER_BYTES = 12UL,
	QPRELOAD_IDLE = 0,
	QPRELOAD_LINK = 10,
	QPRELOAD_OPEN = 20,
	QPRELOAD_ALLOC = 25,
	QPRELOAD_READ = 30,
	QPRELOAD_CLOSE = 40,
	QPRELOAD_DONE = 50,
	QPRELOAD_WAIT = 60,
	QPRELOAD_ERR = 255,
	QSYS_MAX_HANDLES = 16
};

typedef struct
{
	unsigned char in_use;
	unsigned long pos;
	unsigned long len;
	const unsigned char *data;
} qsys_handle_t;

jmp_buf g_quake_fatal_jmp;
volatile int g_quake_fatal_code = 0;
qboolean isDedicated = false;
unsigned long bur_heap_size = 0x2000000UL; /* 32 MB: 18.3 MB pak0.pak + 10 MB Quake heap */

static const char s_dev_name[] = "QUAKEDATA";
static const char s_dev_param[] = "/DEVICE=USER_PATH";

static DevLink_typ s_fb_link;
static FileOpen_typ s_fb_open;
static FileRead_typ s_fb_read;
static FileClose_typ s_fb_close;

static unsigned char *s_pak_buf = 0;
static unsigned long s_pak_len = 0UL;
static unsigned long s_open_ident = 0UL;
static unsigned long s_offset = 0UL;
static unsigned long s_chunk = 0UL;
static unsigned long s_retry_tick = 0UL;
static unsigned char s_state = QPRELOAD_IDLE;
static unsigned char s_retry_state = QPRELOAD_OPEN;
static int s_preload_rc = 0;
static unsigned char s_is_arsim = 1U;
static char s_status[128];

static qsys_handle_t s_handles[QSYS_MAX_HANDLES];
static unsigned char s_demo_open = 0U;
static unsigned long s_demo_start = 0UL;
static unsigned long s_demo_len = 0UL;
static unsigned long s_demo_pos = 0UL;

static unsigned long s_prev_ms = 0UL;
static unsigned char s_time_init = 0U;
static double s_accum_sec = 0.0;

static unsigned long read_le32(const unsigned char *p)
{
	return ((unsigned long)p[0]) |
		(((unsigned long)p[1]) << 8) |
		(((unsigned long)p[2]) << 16) |
		(((unsigned long)p[3]) << 24);
}

static int ci_ends_with(const char *s, const char *suffix)
{
	size_t sl;
	size_t xl;
	size_t i;
	if ((s == 0) || (suffix == 0)) return 0;
	sl = strlen(s);
	xl = strlen(suffix);
	if (sl < xl) return 0;
	s += (sl - xl);
	for (i = 0; i < xl; i++)
	{
		char a = s[i];
		char b = suffix[i];
		if ((a >= 'A') && (a <= 'Z')) a = (char)(a + ('a' - 'A'));
		if ((b >= 'A') && (b <= 'Z')) b = (char)(b + ('a' - 'A'));
		if (a != b) return 0;
	}
	return 1;
}

static int ci_equals(const char *a, const char *b)
{
	if ((a == 0) || (b == 0)) return 0;
	while ((*a != '\0') && (*b != '\0'))
	{
		char ca = *a++;
		char cb = *b++;
		if ((ca >= 'A') && (ca <= 'Z')) ca = (char)(ca + ('a' - 'A'));
		if ((cb >= 'A') && (cb <= 'Z')) cb = (char)(cb + ('a' - 'A'));
		if (ca != cb) return 0;
	}
	return (*a == *b) ? 1 : 0;
}

void QuakeSys_SetStatusText(const char *msg)
{
	size_t len;
	size_t i = 0;
	if (msg == 0) return;
	while ((msg[i] != '\0') && (i < (sizeof(s_status) - 1)))
	{
		char c = msg[i];
		if ((c == '\r') || (c == '\n')) c = ' ';
		s_status[i] = c;
		i++;
	}
	s_status[i] = '\0';
	len = strlen(s_status);
	while ((len > 0) && (s_status[len - 1] == ' '))
	{
		s_status[--len] = '\0';
	}
	strncpy((char *)gQuake.StatusText, s_status, sizeof(gQuake.StatusText) - 1);
	gQuake.StatusText[sizeof(gQuake.StatusText) - 1] = '\0';
}

const char *QuakeSys_GetStatusText(void)
{
	return s_status;
}

unsigned long QuakeSys_GetTicksMs(void)
{
	return (unsigned long)clock_ms();
}

unsigned long QuakeSys_GetTicksUs(void)
{
	return ((unsigned long)clock_ms()) * 1000UL;
}

unsigned char QuakeSys_IsArsim(void)
{
	return s_is_arsim;
}

void QuakeSys_PreloadInit(void)
{
	s_is_arsim = DiagCpuIsARsim() ? 1U : 0U;
	if (s_pak_buf != 0)
	{
		free(s_pak_buf);
		s_pak_buf = 0;
	}
	memset(&s_fb_link, 0, sizeof(s_fb_link));
	memset(&s_fb_open, 0, sizeof(s_fb_open));
	memset(&s_fb_read, 0, sizeof(s_fb_read));
	memset(&s_fb_close, 0, sizeof(s_fb_close));
	memset(s_handles, 0, sizeof(s_handles));
	s_pak_len = 0UL;
	s_open_ident = 0UL;
	s_offset = 0UL;
	s_chunk = 0UL;
	s_retry_tick = 0UL;
	s_state = QPRELOAD_LINK;
	s_retry_state = QPRELOAD_LINK;
	s_preload_rc = 0;
	s_demo_open = 0U;
	s_demo_start = 0UL;
	s_demo_len = 0UL;
	s_demo_pos = 0UL;
	gQuake.PakLoaded = 0;
	gQuake.PakPreloadBytes = 0UL;
	gQuake.PakFileLength = 0UL;
	QuakeSys_SetStatusText("LINKING QUAKEDATA");
}

void QuakeSys_PreloadExit(void)
{
	if (s_pak_buf != 0)
	{
		free(s_pak_buf);
		s_pak_buf = 0;
	}
	s_pak_len = 0UL;
	s_preload_rc = 0;
	s_state = QPRELOAD_IDLE;
	gQuake.PakLoaded = 0;
}

int QuakeSys_GetPreloadState(void)
{
	return s_preload_rc;
}

unsigned long QuakeSys_GetPreloadBytes(void)
{
	return s_offset;
}

unsigned long QuakeSys_GetFileLength(void)
{
	return s_pak_len;
}

int QuakeSys_PreloadStep(unsigned long tick_count)
{
	unsigned long remaining;
	char msg[96];

	switch (s_state)
	{
		case QPRELOAD_LINK:
			s_fb_link.enable = 1;
			s_fb_link.pDevice = (unsigned long)s_dev_name;
			s_fb_link.pParam = (unsigned long)s_dev_param;
			DevLink(&s_fb_link);
			if ((s_fb_link.status == ERR_OK) || (s_fb_link.status == fiERR_DEVICE_ALREADY_EXIST))
			{
				s_fb_link.enable = 0;
				DevLink(&s_fb_link);
				s_state = QPRELOAD_OPEN;
				QuakeSys_SetStatusText("OPENING PAK0.PAK");
			}
			else if (s_fb_link.status != ERR_FUB_BUSY)
			{
				s_fb_link.enable = 0;
				DevLink(&s_fb_link);
				snprintf(msg, sizeof(msg), "DEVLINK ERR %u", (unsigned int)s_fb_link.status);
				QuakeSys_SetStatusText(msg);
				s_retry_state = QPRELOAD_LINK;
				s_state = QPRELOAD_WAIT;
				s_retry_tick = tick_count + 200UL;
				s_preload_rc = -1;
			}
			break;

		case QPRELOAD_OPEN:
			s_fb_open.enable = 1;
			s_fb_open.pDevice = (unsigned long)s_dev_name;
			s_fb_open.pFile = (unsigned long)"Quake/id1/pak0.pak";
			s_fb_open.mode = fiREAD_ONLY;
			FileOpen(&s_fb_open);
			if (s_fb_open.status == ERR_OK)
			{
				unsigned long ident = s_fb_open.ident;
				unsigned long flen = s_fb_open.filelen;
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				s_open_ident = ident;
				s_pak_len = flen;
				gQuake.PakFileLength = flen;
				if ((flen < QPAK_HEADER_BYTES) || (flen > QPAK_MAX_BYTES))
				{
					snprintf(msg, sizeof(msg), "BAD PAK SIZE %lu", flen);
					QuakeSys_SetStatusText(msg);
					s_preload_rc = -2;
					s_state = QPRELOAD_CLOSE;
				}
				else
				{
					s_state = QPRELOAD_ALLOC;
				}
			}
			else if (s_fb_open.status == fiERR_FILE_NOT_FOUND)
			{
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				QuakeSys_SetStatusText("MISSING USER/Quake/id1/pak0.pak");
				s_retry_state = QPRELOAD_OPEN;
				s_retry_tick = tick_count + 200UL;
				s_state = QPRELOAD_WAIT;
				s_preload_rc = -1;
			}
			else if (s_fb_open.status != ERR_FUB_BUSY)
			{
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				snprintf(msg, sizeof(msg), "OPEN ERR %u", (unsigned int)s_fb_open.status);
				QuakeSys_SetStatusText(msg);
				s_retry_state = QPRELOAD_OPEN;
				s_retry_tick = tick_count + 200UL;
				s_state = QPRELOAD_WAIT;
				s_preload_rc = -1;
			}
			break;

		case QPRELOAD_ALLOC:
			if (s_pak_buf != 0)
			{
				free(s_pak_buf);
				s_pak_buf = 0;
			}
			s_pak_buf = (unsigned char *)malloc(s_pak_len);
			if (s_pak_buf == 0)
			{
				snprintf(msg, sizeof(msg), "OOM FOR %lu B PAK0", s_pak_len);
				QuakeSys_SetStatusText(msg);
				s_preload_rc = -2;
				s_state = QPRELOAD_CLOSE;
			}
			else
			{
				s_offset = 0UL;
				s_chunk = 0UL;
				s_preload_rc = 0;
				s_state = QPRELOAD_READ;
				QuakeSys_SetStatusText("PRELOADING PAK0.PAK TO RAM");
			}
			break;

		case QPRELOAD_READ:
			if (!s_fb_read.enable)
			{
				if (s_offset >= s_pak_len)
				{
					s_state = QPRELOAD_CLOSE;
					break;
				}
				remaining = s_pak_len - s_offset;
				s_chunk = (remaining > QPAK_CHUNK_BYTES) ? QPAK_CHUNK_BYTES : remaining;
				s_fb_read.enable = 1;
				s_fb_read.ident = s_open_ident;
				s_fb_read.offset = s_offset;
				s_fb_read.pDest = (unsigned long)(s_pak_buf + s_offset);
				s_fb_read.len = s_chunk;
			}
			FileRead(&s_fb_read);
			if (s_fb_read.status == ERR_OK)
			{
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				s_offset += s_chunk;
				gQuake.PakPreloadBytes = s_offset;
			}
			else if (s_fb_read.status != ERR_FUB_BUSY)
			{
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				snprintf(msg, sizeof(msg), "READ ERR %u AT %lu",
					(unsigned int)s_fb_read.status, s_offset);
				QuakeSys_SetStatusText(msg);
				s_preload_rc = -2;
				s_state = QPRELOAD_CLOSE;
			}
			break;

		case QPRELOAD_CLOSE:
			s_fb_close.enable = 1;
			s_fb_close.ident = s_open_ident;
			FileClose(&s_fb_close);
			if (s_fb_close.status != ERR_FUB_BUSY)
			{
				s_fb_close.enable = 0;
				FileClose(&s_fb_close);
				s_open_ident = 0UL;
				if ((s_preload_rc != -2) && (s_pak_buf != 0) && (s_offset == s_pak_len))
				{
					unsigned long magic = read_le32(s_pak_buf);
					unsigned long dir_off = read_le32(s_pak_buf + 4);
					unsigned long dir_len = read_le32(s_pak_buf + 8);
					if ((magic == 0x4B434150UL) && (dir_off <= s_pak_len) &&
						(dir_len <= (s_pak_len - dir_off)))
					{
						gQuake.PakLoaded = 1;
						s_preload_rc = 1;
						s_state = QPRELOAD_DONE;
						QuakeSys_SetStatusText("PAK0.PAK READY");
					}
					else
					{
						QuakeSys_SetStatusText("INVALID PAK0 HEADER");
						s_preload_rc = -2;
						s_state = QPRELOAD_ERR;
					}
				}
				else
				{
					s_preload_rc = -2;
					s_state = QPRELOAD_ERR;
				}
			}
			break;

		case QPRELOAD_WAIT:
			if (tick_count >= s_retry_tick)
			{
				s_state = s_retry_state;
			}
			break;

		default:
			break;
	}
	return s_preload_rc;
}

int QuakeSys_PakDemoOpen(const char *name)
{
	unsigned long dir_off;
	unsigned long dir_len;
	unsigned long count;
	unsigned long i;

	s_demo_open = 0U;
	if ((s_pak_buf == 0) || (s_pak_len < QPAK_HEADER_BYTES) || (name == 0))
	{
		return 0;
	}
	if (read_le32(s_pak_buf) != 0x4B434150UL) return 0;
	dir_off = read_le32(s_pak_buf + 4);
	dir_len = read_le32(s_pak_buf + 8);
	if ((dir_off > s_pak_len) || (dir_len > (s_pak_len - dir_off))) return 0;
	count = dir_len / 64UL;
	for (i = 0UL; i < count; i++)
	{
		const unsigned char *ent = s_pak_buf + dir_off + (i * 64UL);
		char ename[57];
		unsigned long fpos;
		unsigned long flen;
		memcpy(ename, ent, 56);
		ename[56] = '\0';
		if (ci_equals(ename, name) != 0)
		{
			fpos = read_le32(ent + 56);
			flen = read_le32(ent + 60);
			if ((fpos > s_pak_len) || (flen > (s_pak_len - fpos))) return 0;
			s_demo_start = fpos;
			s_demo_len = flen;
			s_demo_pos = 0UL;
			s_demo_open = 1U;
			return 1;
		}
	}
	return 0;
}

int QuakeSys_PakDemoRead(void *dest, int count)
{
	unsigned long avail;
	unsigned long n;
	if ((s_demo_open == 0U) || (dest == 0) || (count <= 0)) return 0;
	if (s_demo_pos >= s_demo_len) return 0;
	avail = s_demo_len - s_demo_pos;
	n = ((unsigned long)count < avail) ? (unsigned long)count : avail;
	memcpy(dest, s_pak_buf + s_demo_start + s_demo_pos, n);
	s_demo_pos += n;
	return (int)n;
}

int QuakeSys_PakDemoGetc(void)
{
	unsigned char c;
	if ((s_demo_open == 0U) || (s_demo_pos >= s_demo_len)) return EOF;
	c = s_pak_buf[s_demo_start + s_demo_pos++];
	return (int)c;
}

void QuakeSys_PakDemoClose(void)
{
	s_demo_open = 0U;
	s_demo_start = 0UL;
	s_demo_len = 0UL;
	s_demo_pos = 0UL;
}

int QuakeSys_PakDemoIsOpen(void)
{
	return (s_demo_open != 0U) ? 1 : 0;
}

/* ================= WinQuake sys.h implementation ================= */

int Sys_FileOpenRead(char *path, int *hndl)
{
	int i;
	if (hndl != 0) *hndl = -1;
	if ((path != 0) && (s_pak_buf != 0) && (s_pak_len > 0UL) &&
		(ci_ends_with(path, "pak0.pak") != 0))
	{
		for (i = 1; i < QSYS_MAX_HANDLES; i++)
		{
			if (s_handles[i].in_use == 0U)
			{
				s_handles[i].in_use = 1U;
				s_handles[i].pos = 0UL;
				s_handles[i].len = s_pak_len;
				s_handles[i].data = s_pak_buf;
				if (hndl != 0) *hndl = i;
				return (int)s_pak_len;
			}
		}
	}
	return -1;
}

int Sys_FileOpenWrite(char *path)
{
	(void)path;
	return -1;
}

void Sys_FileClose(int handle)
{
	if ((handle > 0) && (handle < QSYS_MAX_HANDLES))
	{
		s_handles[handle].in_use = 0U;
		s_handles[handle].data = 0;
		s_handles[handle].pos = 0UL;
		s_handles[handle].len = 0UL;
	}
}

void Sys_FileSeek(int handle, int position)
{
	if ((handle > 0) && (handle < QSYS_MAX_HANDLES) && (s_handles[handle].in_use != 0U))
	{
		if (position < 0) position = 0;
		if ((unsigned long)position > s_handles[handle].len)
		{
			s_handles[handle].pos = s_handles[handle].len;
		}
		else
		{
			s_handles[handle].pos = (unsigned long)position;
		}
	}
}

int Sys_FileRead(int handle, void *dest, int count)
{
	unsigned long avail;
	unsigned long n;
	if ((handle <= 0) || (handle >= QSYS_MAX_HANDLES) || (s_handles[handle].in_use == 0U) ||
		(dest == 0) || (count <= 0))
	{
		return 0;
	}
	if (s_handles[handle].pos >= s_handles[handle].len) return 0;
	avail = s_handles[handle].len - s_handles[handle].pos;
	n = ((unsigned long)count < avail) ? (unsigned long)count : avail;
	memcpy(dest, s_handles[handle].data + s_handles[handle].pos, n);
	s_handles[handle].pos += n;
	return (int)n;
}

int Sys_FileWrite(int handle, void *data, int count)
{
	(void)handle;
	(void)data;
	(void)count;
	return 0;
}

int Sys_FileTime(char *path)
{
	if ((path != 0) && (s_pak_buf != 0) && (ci_ends_with(path, "pak0.pak") != 0))
	{
		return 1;
	}
	return -1;
}

void Sys_mkdir(char *path)
{
	(void)path;
}

void Sys_MakeCodeWriteable(unsigned long startaddr, unsigned long length)
{
	(void)startaddr;
	(void)length;
}

void Sys_DebugLog(char *file, char *fmt, ...)
{
	(void)file;
	(void)fmt;
}

void Sys_Error(char *error, ...)
{
	va_list ap;
	char buf[256];
	va_start(ap, error);
	vsnprintf(buf, sizeof(buf), error, ap);
	va_end(ap);
	QuakeSys_SetStatusText(buf);
	g_quake_fatal_code = 1;
	longjmp(g_quake_fatal_jmp, 1);
}

void Sys_Printf(char *fmt, ...)
{
	va_list ap;
	char buf[160];
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (buf[0] != '\0')
	{
		QuakeSys_SetStatusText(buf);
	}
}

void Sys_Quit(void)
{
	gPpcUi.RequestScreen = 0U;
	g_quake_fatal_code = 2;
	longjmp(g_quake_fatal_jmp, 2);
}

double Sys_FloatTime(void)
{
	unsigned long now_ms = (unsigned long)clock_ms();
	if (s_time_init == 0U)
	{
		s_prev_ms = now_ms;
		s_time_init = 1U;
		return s_accum_sec;
	}
	{
		unsigned long delta = now_ms - s_prev_ms;
		s_prev_ms = now_ms;
		s_accum_sec += (double)delta * 0.001;
	}
	return s_accum_sec;
}

char *Sys_ConsoleInput(void)
{
	return 0;
}

void Sys_Sleep(void)
{
}

void Sys_SendKeyEvents(void)
{
	QuakeIn_PollTouch();
}

void Sys_LowFPPrecision(void)
{
}

void Sys_HighFPPrecision(void)
{
}

void Sys_SetFPCW(void)
{
}
