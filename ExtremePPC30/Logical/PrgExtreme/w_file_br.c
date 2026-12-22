#include <string.h>
#include <stdlib.h>

#include "DoomGenericBr.h"
#include "w_file.h"
#include "z_zone.h"

#include <bur/plctypes.h>
#include <bur/plc.h>
#include <runtime.h>
#include <FileIO.h>
#include <Globaltyp.h>
#include <Globalvar.h>

/*
 * Memory-mapped WAD backend for B&R Automation Runtime.
 * Preloads doom1.wad asynchronously in 64 KB cyclic chunks using base FileRead
 * (avoids FileReadEx, which triggers RTK error 25205 on 4PPC30).
 */

enum
{
	DOOM_WAD_PRELOAD_CHUNK_BYTES = 65536UL,
	DOOM_WAD_MAX_BYTES = (16UL * 1024UL * 1024UL),
	DOOM_WAD_HEADER_BYTES = 12UL,
	DOOM_WAD_BACKEND_STEP_DEVICE = 10,
	DOOM_WAD_BACKEND_STEP_OPEN = 20,
	DOOM_WAD_BACKEND_STEP_READ = 30,
	DOOM_WAD_BACKEND_STEP_CLOSE = 40,
	DOOM_WAD_BACKEND_STEP_MAPPED = 50,
	DOOM_PRELOAD_IDLE = 0,
	DOOM_PRELOAD_LINK = 10,
	DOOM_PRELOAD_OPEN = 20,
	DOOM_PRELOAD_ALLOC = 25,
	DOOM_PRELOAD_READ = 30,
	DOOM_PRELOAD_CLOSE = 40,
	DOOM_PRELOAD_DONE = 50,
	DOOM_PRELOAD_WAIT_WAD = 60,
	DOOM_PRELOAD_ERROR = 255
};

typedef struct
{
	wad_file_t wad;
} br_wad_file_t;

extern wad_file_class_t stdc_wad_file;

static const char br_wad_device[] = "DOOMDATA";
static const char br_wad_device_param[] = "/DEVICE=USER_PATH/Doom";

static DevLink_typ fb_dev_link;
static FileOpen_typ fb_file_open;
static FileRead_typ fb_file_read;
static FileClose_typ fb_file_close;

static unsigned char *g_ram_wad_buf = 0;
static unsigned long g_ram_wad_len = 0UL;
static unsigned long g_open_ident = 0UL;
static unsigned long g_preload_offset = 0UL;
static unsigned long g_preload_chunk = 0UL;
static unsigned long g_preload_retry_tick = 0UL;
static unsigned char g_preload_state = DOOM_PRELOAD_IDLE;
static unsigned char g_read_complete = 0U;
static unsigned char g_preload_done = 0U;
static unsigned char g_header_valid = 0U;

static unsigned long read_le32(const unsigned char *data)
{
	return ((unsigned long)data[0]) |
		(((unsigned long)data[1]) << 8) |
		(((unsigned long)data[2]) << 16) |
		(((unsigned long)data[3]) << 24);
}

static void record_fileio_status(unsigned short step, unsigned short status)
{
	gDoom.FileIoStep = step;
	gDoom.FileIoStatus = status;
	gDoom.WadBackendStep = step;
	gDoom.WadBackendStatus = status;
	if (status == fiERR_SYSTEM)
	{
		gDoom.ErrorCode = FileIoGetSysError();
	}
	else if ((status != ERR_OK) && (status != ERR_FUB_BUSY))
	{
		gDoom.ErrorCode = status;
	}
}

void DoomWadPreload_Init(void)
{
	if (g_ram_wad_buf != 0)
	{
		free(g_ram_wad_buf);
		g_ram_wad_buf = 0;
	}

	g_ram_wad_len = 0UL;
	g_open_ident = 0UL;
	g_preload_offset = 0UL;
	g_preload_chunk = 0UL;
	g_preload_retry_tick = 0UL;
	g_preload_state = DOOM_PRELOAD_LINK;
	g_read_complete = 0U;
	g_preload_done = 0U;
	g_header_valid = 0U;

	memset(&fb_dev_link, 0, sizeof(fb_dev_link));
	memset(&fb_file_open, 0, sizeof(fb_file_open));
	memset(&fb_file_read, 0, sizeof(fb_file_read));
	memset(&fb_file_close, 0, sizeof(fb_file_close));

	gDoom.WadFileLength = 0UL;
	gDoom.WadBytesRead = 0UL;
	gDoom.WadPreloadBytes = 0UL;
	gDoom.WadPreloadDone = 0;
	gDoom.WadMagic = 0UL;
	gDoom.WadLumpCount = 0UL;
	gDoom.WadDirectoryOffset = 0UL;
	gDoom.WadLoaded = 0;
	gDoom.WadHeaderValid = 0;
	gDoom.WadRequired = 1;
	gDoom.WadBackendStep = 0U;
	gDoom.WadBackendStatus = 0U;
	gDoom.WadBackendBusyLoops = 0UL;
	gDoom.WadBackendTimeouts = 0UL;
	gDoom.WadBackendOpenCount = 0UL;
	gDoom.WadBackendReadCount = 0UL;
	gDoom.HeapAllocOk = 0;
}

void DoomWadPreload_Exit(void)
{
	if (g_ram_wad_buf != 0)
	{
		free(g_ram_wad_buf);
		g_ram_wad_buf = 0;
	}
	g_ram_wad_len = 0UL;
	g_open_ident = 0UL;
	g_read_complete = 0U;
	g_preload_done = 0U;
	g_header_valid = 0U;
}

unsigned char DoomWadPreload_IsDone(void)
{
	return (g_preload_done != 0U && g_header_valid != 0U && g_ram_wad_buf != 0) ? 1U : 0U;
}

unsigned char DoomWadPreload_IsHeaderValid(void)
{
	return g_header_valid;
}

unsigned char DoomWadPreload_HasError(void)
{
	return (g_preload_state == DOOM_PRELOAD_ERROR) ? 1U : 0U;
}

void DoomWadPreload_Cyclic(unsigned long tick_count)
{
	unsigned long remaining;

	switch (g_preload_state)
	{
		case DOOM_PRELOAD_LINK:
			fb_dev_link.enable = 1;
			fb_dev_link.pDevice = (unsigned long)br_wad_device;
			fb_dev_link.pParam = (unsigned long)br_wad_device_param;
			DevLink(&fb_dev_link);
			record_fileio_status(DOOM_WAD_BACKEND_STEP_DEVICE, fb_dev_link.status);

			if ((fb_dev_link.status == ERR_OK) || (fb_dev_link.status == fiERR_DEVICE_ALREADY_EXIST))
			{
				fb_dev_link.enable = 0;
				DevLink(&fb_dev_link);
				g_preload_state = DOOM_PRELOAD_OPEN;
			}
			else if (fb_dev_link.status == ERR_FUB_BUSY)
			{
				gDoom.WadBackendBusyLoops++;
			}
			else
			{
				fb_dev_link.enable = 0;
				g_preload_state = DOOM_PRELOAD_ERROR;
				gDoom.State = 65535U;
			}
			break;

		case DOOM_PRELOAD_OPEN:
			fb_file_open.enable = 1;
			fb_file_open.pDevice = (unsigned long)br_wad_device;
			fb_file_open.pFile = (unsigned long)"doom1.wad";
			fb_file_open.mode = fiREAD_ONLY;
			FileOpen(&fb_file_open);
			record_fileio_status(DOOM_WAD_BACKEND_STEP_OPEN, fb_file_open.status);
			gDoom.WadFileLength = fb_file_open.filelen;

			if (fb_file_open.status == ERR_OK)
			{
				unsigned long open_ident = fb_file_open.ident;
				unsigned long open_len = fb_file_open.filelen;
				fb_file_open.enable = 0;
				FileOpen(&fb_file_open);
				g_open_ident = open_ident;
				gDoom.WadFileLength = open_len;
				gDoom.WadBackendOpenCount++;
				if ((open_len < DOOM_WAD_HEADER_BYTES) ||
					(open_len > DOOM_WAD_MAX_BYTES))
				{
					gDoom.ErrorCode = fiERR_DATA;
					g_preload_state = DOOM_PRELOAD_CLOSE;
				}
				else
				{
					g_ram_wad_len = open_len;
					g_preload_state = DOOM_PRELOAD_ALLOC;
				}
			}
			else if (fb_file_open.status == fiERR_FILE_NOT_FOUND)
			{
				fb_file_open.enable = 0;
				FileOpen(&fb_file_open);
				g_preload_retry_tick = tick_count + 200UL;
				g_preload_state = DOOM_PRELOAD_WAIT_WAD;
				gDoom.State = 3U;
			}
			else if (fb_file_open.status == ERR_FUB_BUSY)
			{
				gDoom.WadBackendBusyLoops++;
			}
			else
			{
				fb_file_open.enable = 0;
				FileOpen(&fb_file_open);
				g_preload_state = DOOM_PRELOAD_ERROR;
				gDoom.State = 65535U;
			}
			break;

		case DOOM_PRELOAD_ALLOC:
			if (g_ram_wad_buf != 0)
			{
				free(g_ram_wad_buf);
				g_ram_wad_buf = 0;
			}
			g_ram_wad_buf = (unsigned char *)malloc(g_ram_wad_len);
			if (g_ram_wad_buf == 0)
			{
				gDoom.HeapAllocOk = 0;
				gDoom.ErrorCode = 65534U;
				g_preload_state = DOOM_PRELOAD_CLOSE;
			}
			else
			{
				gDoom.HeapAllocOk = 1;
				g_preload_offset = 0UL;
				g_preload_chunk = 0UL;
				g_preload_state = DOOM_PRELOAD_READ;
				gDoom.State = 5U;
			}
			break;

		case DOOM_PRELOAD_READ:
			if (!fb_file_read.enable)
			{
				if (g_preload_offset >= g_ram_wad_len)
				{
					g_preload_state = DOOM_PRELOAD_CLOSE;
					break;
				}
				remaining = g_ram_wad_len - g_preload_offset;
				g_preload_chunk = (remaining > DOOM_WAD_PRELOAD_CHUNK_BYTES) ?
					DOOM_WAD_PRELOAD_CHUNK_BYTES : remaining;
				fb_file_read.enable = 1;
				fb_file_read.ident = g_open_ident;
				fb_file_read.offset = g_preload_offset;
				fb_file_read.pDest = (unsigned long)(g_ram_wad_buf + g_preload_offset);
				fb_file_read.len = g_preload_chunk;
			}

			FileRead(&fb_file_read);
			record_fileio_status(DOOM_WAD_BACKEND_STEP_READ, fb_file_read.status);

			if (fb_file_read.status == ERR_OK)
			{
				fb_file_read.enable = 0;
				FileRead(&fb_file_read);
				g_preload_offset += g_preload_chunk;
				gDoom.WadBytesRead = g_preload_offset;
				gDoom.WadPreloadBytes = g_preload_offset;
				gDoom.WadBackendReadCount++;

				if ((g_header_valid == 0U) && (g_preload_offset >= DOOM_WAD_HEADER_BYTES))
				{
					gDoom.WadMagic = read_le32(g_ram_wad_buf);
					gDoom.WadLumpCount = read_le32(g_ram_wad_buf + 4);
					gDoom.WadDirectoryOffset = read_le32(g_ram_wad_buf + 8);
					g_header_valid = (gDoom.WadMagic == 0x44415749UL) ? 1U : 0U;
					gDoom.WadHeaderValid = g_header_valid;
					if (g_header_valid == 0U)
					{
						gDoom.ErrorCode = fiERR_DATA;
						g_preload_state = DOOM_PRELOAD_CLOSE;
						break;
					}
				}

				if (g_preload_offset >= g_ram_wad_len)
				{
					g_read_complete = 1U;
					g_preload_state = DOOM_PRELOAD_CLOSE;
				}
			}
			else if (fb_file_read.status == ERR_FUB_BUSY)
			{
				gDoom.WadBackendBusyLoops++;
			}
			else
			{
				fb_file_read.enable = 0;
				FileRead(&fb_file_read);
				g_preload_state = DOOM_PRELOAD_CLOSE;
			}
			break;

		case DOOM_PRELOAD_CLOSE:
			fb_file_close.enable = 1;
			fb_file_close.ident = g_open_ident;
			FileClose(&fb_file_close);
			record_fileio_status(DOOM_WAD_BACKEND_STEP_CLOSE, fb_file_close.status);

			if (fb_file_close.status == ERR_OK)
			{
				fb_file_close.enable = 0;
				FileClose(&fb_file_close);
				g_open_ident = 0UL;
				if ((g_read_complete != 0U) && (g_header_valid != 0U) &&
					(gDoom.WadLumpCount > 0UL) &&
					(gDoom.WadDirectoryOffset >= DOOM_WAD_HEADER_BYTES) &&
					(gDoom.WadDirectoryOffset <= g_ram_wad_len) &&
					((gDoom.WadLumpCount * 16UL) <= (g_ram_wad_len - gDoom.WadDirectoryOffset)))
				{
					g_preload_done = 1U;
					gDoom.WadPreloadDone = 1;
					gDoom.WadLoaded = 1;
					g_preload_state = DOOM_PRELOAD_DONE;
					gDoom.State = 4U;
					gDoom.WadBackendStep = DOOM_WAD_BACKEND_STEP_MAPPED;
					gDoom.WadBackendStatus = 0U;
				}
				else
				{
					gDoom.ErrorCode = (gDoom.ErrorCode != 0U) ? gDoom.ErrorCode : fiERR_DATA;
					g_preload_state = DOOM_PRELOAD_ERROR;
					gDoom.State = 65535U;
				}
			}
			else if (fb_file_close.status == ERR_FUB_BUSY)
			{
				gDoom.WadBackendBusyLoops++;
			}
			else
			{
				fb_file_close.enable = 0;
				FileClose(&fb_file_close);
				g_open_ident = 0UL;
				g_preload_state = DOOM_PRELOAD_ERROR;
				gDoom.State = 65535U;
			}
			break;

		case DOOM_PRELOAD_DONE:
			gDoom.State = 4U;
			gDoom.WadPreloadDone = 1;
			gDoom.WadLoaded = 1;
			gDoom.WadHeaderValid = 1;
			break;

		case DOOM_PRELOAD_WAIT_WAD:
			gDoom.State = 3U;
			if (tick_count >= g_preload_retry_tick)
			{
				g_preload_state = DOOM_PRELOAD_OPEN;
			}
			break;

		default:
			gDoom.State = 65535U;
			break;
	}
}

static wad_file_t *W_Br_OpenFile(char *path)
{
	br_wad_file_t *result;
	(void)path;

	if ((g_preload_done == 0U) || (g_ram_wad_buf == 0) || (g_ram_wad_len == 0UL))
	{
		gDoom.RuntimeError = fiERR_FILE_NOT_FOUND;
		gDoom.WadBackendStatus = fiERR_FILE_NOT_FOUND;
		return 0;
	}

	result = (br_wad_file_t *)Z_Malloc(sizeof(br_wad_file_t), PU_STATIC, 0);
	result->wad.file_class = &stdc_wad_file;
	result->wad.mapped = g_ram_wad_buf;
	result->wad.length = (unsigned int)g_ram_wad_len;
	gDoom.WadBackendStep = DOOM_WAD_BACKEND_STEP_MAPPED;
	gDoom.WadBackendStatus = 0U;
	return &result->wad;
}

static void W_Br_CloseFile(wad_file_t *wad)
{
	if (wad != 0)
	{
		Z_Free(wad);
	}
}

static size_t W_Br_Read(wad_file_t *wad, unsigned int offset, void *buffer, size_t buffer_len)
{
	if ((wad == 0) || (wad->mapped == 0) || (buffer == 0))
	{
		gDoom.RuntimeError = fiERR_DATA;
		return 0;
	}
	if ((offset > wad->length) || (buffer_len > (size_t)(wad->length - offset)))
	{
		gDoom.RuntimeError = fiERR_DATA;
		gDoom.WadBackendStatus = fiERR_DATA;
		return 0;
	}

	memcpy(buffer, wad->mapped + offset, buffer_len);
	gDoom.WadBackendReadCount++;
	return buffer_len;
}

wad_file_class_t stdc_wad_file =
{
	W_Br_OpenFile,
	W_Br_CloseFile,
	W_Br_Read
};
