#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <AsTCP.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "DoomStream4PPC30.h"
#include "DoomInput4PPC30.h"

/*
 * Non-blocking AsTCP frame streamer and remote key input server (TCP port 5901).
 * Sends 64-byte telemetry header + 1024-byte BGRA palette + 64000-byte 320x200
 * indexed framebuffer per rendered frame.
 */

enum
{
	DOOM_TCP_ERR_BUSY = 65535U,
	DOOM_STREAM_PORT = 5901U,
	DOOM_STREAM_HDR_BYTES = 64U,
	DOOM_STREAM_PAL_BYTES = 1024U,
	DOOM_STREAM_PIX_BYTES = 64000U,
	DOOM_STREAM_TOTAL_BYTES = (DOOM_STREAM_HDR_BYTES + DOOM_STREAM_PAL_BYTES + DOOM_STREAM_PIX_BYTES),
	DOOM_STREAM_MAGIC = 0x314D4F44UL,
	DOOM_STREAM_ST_OPEN = 0,
	DOOM_STREAM_ST_LISTEN = 1,
	DOOM_STREAM_ST_IOCTL_NODELAY = 2,
	DOOM_STREAM_ST_IOCTL_SNDBUF = 3,
	DOOM_STREAM_ST_CONNECTED = 4,
	DOOM_STREAM_ST_CLOSE_CLIENT = 5
};

typedef struct
{
	unsigned long magic;
	unsigned long frame_no;
	unsigned long clock_ms;
	unsigned long last_frame_us;
	unsigned short fps;
	unsigned short width;
	unsigned short height;
	unsigned short flags;
	signed long gamestate;
	signed long gameepisode;
	signed long gamemap;
	signed long player_x;
	signed long player_y;
	unsigned long player_angle;
	signed short health;
	signed short armor;
	signed short ammo;
	signed short killcount;
	unsigned long gametic;
	unsigned long reserved;
} doom_stream_hdr_t;

typedef char doom_hdr_size_chk[(sizeof(doom_stream_hdr_t) == DOOM_STREAM_HDR_BYTES) ? 1 : -1];

static unsigned char s_state = DOOM_STREAM_ST_OPEN;
static unsigned long s_listen_ident = 0UL;
static unsigned long s_client_ident = 0UL;
static unsigned long s_open_wait = 0UL;
static unsigned long s_nodelay_opt = 1UL;
static unsigned long s_sndbuf_opt = 131072UL;
static char s_client_ip[16];

static struct TcpOpen s_open_fb;
static struct TcpServer s_srv_fb;
static struct TcpIoctl s_ioctl_fb;
static struct TcpRecv s_recv_fb;
static struct TcpSend s_send_fb;
static struct TcpClose s_close_fb;

static unsigned char s_tx_buf[DOOM_STREAM_TOTAL_BYTES];
static unsigned long s_tx_total = 0UL;
static unsigned long s_tx_offset = 0UL;
static unsigned char s_tx_busy = 0U;
static unsigned char s_send_inflight = 0U;

static unsigned char s_rx_buf[64];
static unsigned char s_recv_inflight = 0U;
static unsigned char s_rx_have_cmd = 0U;
static unsigned char s_rx_cmd = 0U;
static unsigned char s_remote_held[256];

static void release_all_remote_keys(void)
{
	unsigned int k;
	for (k = 1U; k < 256U; k++)
	{
		if (s_remote_held[k] != 0U)
		{
			s_remote_held[k] = 0U;
			DoomInput_PushKey(0, (unsigned char)k);
		}
	}
	s_remote_held[0] = 0U;
}

static void handle_rx_byte(unsigned char byte)
{
	if (s_rx_have_cmd == 0U)
	{
		s_rx_cmd = byte;
		s_rx_have_cmd = 1U;
		return;
	}
	s_rx_have_cmd = 0U;
	if (s_rx_cmd == 1U)
	{
		if ((byte != 0U) && (s_remote_held[byte] == 0U))
		{
			s_remote_held[byte] = 1U;
			DoomInput_PushKey(1, byte);
		}
	}
	else if (s_rx_cmd == 2U)
	{
		if ((byte != 0U) && (s_remote_held[byte] != 0U))
		{
			s_remote_held[byte] = 0U;
			DoomInput_PushKey(0, byte);
		}
	}
	else if (s_rx_cmd == 3U)
	{
		release_all_remote_keys();
	}
}

static void enter_close_client(void)
{
	release_all_remote_keys();
	s_tx_busy = 0U;
	s_tx_offset = 0UL;
	s_tx_total = 0UL;
	s_send_inflight = 0U;
	s_recv_inflight = 0U;
	s_rx_have_cmd = 0U;
	memset(&s_close_fb, 0, sizeof(s_close_fb));
	s_state = DOOM_STREAM_ST_CLOSE_CLIENT;
}

static void pump_tcp_send(void)
{
	unsigned int iter;
	for (iter = 0U; iter < 4U; iter++)
	{
		if ((s_state != DOOM_STREAM_ST_CONNECTED) || (s_tx_busy == 0U))
		{
			break;
		}
		if (s_send_inflight == 0U)
		{
			if (s_tx_offset >= s_tx_total)
			{
				s_tx_busy = 0U;
				break;
			}
			memset(&s_send_fb, 0, sizeof(s_send_fb));
			s_send_fb.enable = 1;
			s_send_fb.ident = s_client_ident;
			s_send_fb.pData = (unsigned long)(s_tx_buf + s_tx_offset);
			s_send_fb.datalen = s_tx_total - s_tx_offset;
			s_send_fb.flags = 0UL;
		}
		TcpSend(&s_send_fb);
		if (s_send_fb.status == DOOM_TCP_ERR_BUSY)
		{
			s_send_inflight = 1U;
			break;
		}
		s_send_inflight = 0U;
		if ((s_send_fb.status == 0U) || (s_send_fb.status == tcpERR_SENTLEN))
		{
			s_tx_offset += s_send_fb.sentlen;
			if (s_tx_offset >= s_tx_total)
			{
				s_tx_busy = 0U;
				break;
			}
			if (s_send_fb.sentlen == 0UL)
			{
				break;
			}
		}
		else if (s_send_fb.status == tcpERR_WOULDBLOCK)
		{
			break;
		}
		else
		{
			enter_close_client();
			break;
		}
	}
}

static void pump_tcp_recv(void)
{
	unsigned long i;
	if (s_recv_inflight == 0U)
	{
		memset(&s_recv_fb, 0, sizeof(s_recv_fb));
		s_recv_fb.enable = 1;
		s_recv_fb.ident = s_client_ident;
		s_recv_fb.pData = (unsigned long)&s_rx_buf[0];
		s_recv_fb.datamax = (unsigned long)sizeof(s_rx_buf);
		s_recv_fb.flags = 0UL;
	}
	TcpRecv(&s_recv_fb);
	if (s_recv_fb.status == DOOM_TCP_ERR_BUSY)
	{
		s_recv_inflight = 1U;
		return;
	}
	s_recv_inflight = 0U;

	if (s_recv_fb.status == 0U)
	{
		if (s_recv_fb.recvlen == 0UL)
		{
			enter_close_client();
			return;
		}
		for (i = 0UL; i < s_recv_fb.recvlen; i++)
		{
			handle_rx_byte(s_rx_buf[i]);
		}
	}
	else if ((s_recv_fb.status != tcpERR_NO_DATA) &&
		(s_recv_fb.status != tcpERR_WOULDBLOCK))
	{
		enter_close_client();
	}
}

void DoomStream_Init(void)
{
	s_state = DOOM_STREAM_ST_OPEN;
	s_listen_ident = 0UL;
	s_client_ident = 0UL;
	s_open_wait = 0UL;
	s_nodelay_opt = 1UL;
	s_sndbuf_opt = 131072UL;
	s_tx_total = 0UL;
	s_tx_offset = 0UL;
	s_tx_busy = 0U;
	s_send_inflight = 0U;
	s_recv_inflight = 0U;
	s_rx_have_cmd = 0U;
	s_rx_cmd = 0U;
	memset(s_client_ip, 0, sizeof(s_client_ip));
	memset(s_remote_held, 0, sizeof(s_remote_held));
	memset(&s_open_fb, 0, sizeof(s_open_fb));
	memset(&s_srv_fb, 0, sizeof(s_srv_fb));
	memset(&s_ioctl_fb, 0, sizeof(s_ioctl_fb));
	memset(&s_recv_fb, 0, sizeof(s_recv_fb));
	memset(&s_send_fb, 0, sizeof(s_send_fb));
	memset(&s_close_fb, 0, sizeof(s_close_fb));
}

void DoomStream_Cyclic(void)
{
	switch (s_state)
	{
		case DOOM_STREAM_ST_OPEN:
			if (s_open_wait > 0UL)
			{
				s_open_wait--;
				break;
			}
			s_open_fb.enable = 1;
			s_open_fb.pIfAddr = 0UL;
			s_open_fb.port = DOOM_STREAM_PORT;
			s_open_fb.options = tcpOPT_REUSEADDR;
			TcpOpen(&s_open_fb);
			if (s_open_fb.status == DOOM_TCP_ERR_BUSY) break;
			if ((s_open_fb.status == 0U) && (s_open_fb.ident != 0UL))
			{
				s_listen_ident = s_open_fb.ident;
				memset(&s_srv_fb, 0, sizeof(s_srv_fb));
				s_state = DOOM_STREAM_ST_LISTEN;
			}
			else
			{
				memset(&s_open_fb, 0, sizeof(s_open_fb));
				s_open_wait = 100UL;
			}
			break;

		case DOOM_STREAM_ST_LISTEN:
			s_srv_fb.enable = 1;
			s_srv_fb.ident = s_listen_ident;
			s_srv_fb.backlog = 1UL;
			s_srv_fb.pIpAddr = (unsigned long)&s_client_ip[0];
			TcpServer(&s_srv_fb);
			if (s_srv_fb.status == DOOM_TCP_ERR_BUSY) break;
			if ((s_srv_fb.status == 0U) && (s_srv_fb.identclnt != 0UL))
			{
				s_client_ident = s_srv_fb.identclnt;
				s_tx_busy = 0U;
				s_tx_offset = 0UL;
				s_tx_total = 0UL;
				s_send_inflight = 0U;
				s_recv_inflight = 0U;
				s_rx_have_cmd = 0U;
				s_nodelay_opt = 1UL;
				memset(&s_ioctl_fb, 0, sizeof(s_ioctl_fb));
				s_state = DOOM_STREAM_ST_IOCTL_NODELAY;
			}
			else if (s_srv_fb.status != tcpERR_NOCLIENT)
			{
				memset(&s_srv_fb, 0, sizeof(s_srv_fb));
			}
			break;

		case DOOM_STREAM_ST_IOCTL_NODELAY:
			s_ioctl_fb.enable = 1;
			s_ioctl_fb.ident = s_client_ident;
			s_ioctl_fb.ioctl = tcpTCP_NODELAY_SET;
			s_ioctl_fb.pData = (unsigned long)&s_nodelay_opt;
			s_ioctl_fb.datalen = (unsigned long)sizeof(s_nodelay_opt);
			TcpIoctl(&s_ioctl_fb);
			if (s_ioctl_fb.status == DOOM_TCP_ERR_BUSY) break;
			s_sndbuf_opt = 131072UL;
			memset(&s_ioctl_fb, 0, sizeof(s_ioctl_fb));
			s_state = DOOM_STREAM_ST_IOCTL_SNDBUF;
			break;

		case DOOM_STREAM_ST_IOCTL_SNDBUF:
			s_ioctl_fb.enable = 1;
			s_ioctl_fb.ident = s_client_ident;
			s_ioctl_fb.ioctl = tcpSO_SNDBUF_SET;
			s_ioctl_fb.pData = (unsigned long)&s_sndbuf_opt;
			s_ioctl_fb.datalen = (unsigned long)sizeof(s_sndbuf_opt);
			TcpIoctl(&s_ioctl_fb);
			if (s_ioctl_fb.status == DOOM_TCP_ERR_BUSY) break;
			memset(&s_recv_fb, 0, sizeof(s_recv_fb));
			memset(&s_send_fb, 0, sizeof(s_send_fb));
			s_state = DOOM_STREAM_ST_CONNECTED;
			break;

		case DOOM_STREAM_ST_CONNECTED:
			pump_tcp_recv();
			if ((s_state == DOOM_STREAM_ST_CONNECTED) && (s_tx_busy != 0U))
			{
				pump_tcp_send();
			}
			break;

		case DOOM_STREAM_ST_CLOSE_CLIENT:
			if (s_client_ident == 0UL)
			{
				memset(&s_srv_fb, 0, sizeof(s_srv_fb));
				s_state = DOOM_STREAM_ST_LISTEN;
				break;
			}
			s_close_fb.enable = 1;
			s_close_fb.ident = s_client_ident;
			s_close_fb.how = 0UL;
			TcpClose(&s_close_fb);
			if (s_close_fb.status == DOOM_TCP_ERR_BUSY) break;
			s_client_ident = 0UL;
			s_tx_busy = 0U;
			s_tx_offset = 0UL;
			s_tx_total = 0UL;
			s_send_inflight = 0U;
			s_recv_inflight = 0U;
			s_rx_have_cmd = 0U;
			memset(&s_srv_fb, 0, sizeof(s_srv_fb));
			s_state = DOOM_STREAM_ST_LISTEN;
			break;

		default:
			s_state = DOOM_STREAM_ST_OPEN;
			break;
	}
}

void DoomStream_OnFrame(const unsigned char *indexed_pixels,
	const unsigned long *pal32, unsigned long frame_no, unsigned long clock_ms)
{
	doom_stream_telem_t telem;
	doom_stream_hdr_t hdr;

	if ((s_state != DOOM_STREAM_ST_CONNECTED) || (s_tx_busy != 0U))
	{
		return;
	}
	if ((indexed_pixels == 0) || (pal32 == 0))
	{
		return;
	}

	DoomGeneric_FillStreamTelemetry(&telem);

	memset(&hdr, 0, sizeof(hdr));
	hdr.magic = DOOM_STREAM_MAGIC;
	hdr.frame_no = frame_no;
	hdr.clock_ms = clock_ms;
	hdr.last_frame_us = gDoom.LastFrameUs;
	hdr.fps = gDoom.Fps;
	hdr.width = 320U;
	hdr.height = 200U;
	hdr.flags = (unsigned short)(telem.flags | (gDoom.DirectFbActive ? 1U : 0U));
	hdr.gamestate = telem.gamestate;
	hdr.gameepisode = telem.gameepisode;
	hdr.gamemap = telem.gamemap;
	hdr.player_x = telem.player_x;
	hdr.player_y = telem.player_y;
	hdr.player_angle = telem.player_angle;
	hdr.health = telem.health;
	hdr.armor = telem.armor;
	hdr.ammo = telem.ammo;
	hdr.killcount = telem.killcount;
	hdr.gametic = telem.gametic;
	hdr.reserved = 0UL;

	memcpy(s_tx_buf, &hdr, DOOM_STREAM_HDR_BYTES);
	memcpy(s_tx_buf + DOOM_STREAM_HDR_BYTES, pal32, DOOM_STREAM_PAL_BYTES);
	memcpy(s_tx_buf + DOOM_STREAM_HDR_BYTES + DOOM_STREAM_PAL_BYTES,
		indexed_pixels, DOOM_STREAM_PIX_BYTES);

	s_tx_total = DOOM_STREAM_TOTAL_BYTES;
	s_tx_offset = 0UL;
	s_send_inflight = 0U;
	s_tx_busy = 1U;
	pump_tcp_send();
}

void DoomStream_Exit(void)
{
	release_all_remote_keys();
	if (s_client_ident != 0UL)
	{
		memset(&s_close_fb, 0, sizeof(s_close_fb));
		s_close_fb.enable = 1;
		s_close_fb.ident = s_client_ident;
		s_close_fb.how = 0UL;
		TcpClose(&s_close_fb);
		s_client_ident = 0UL;
	}
	if (s_listen_ident != 0UL)
	{
		memset(&s_close_fb, 0, sizeof(s_close_fb));
		s_close_fb.enable = 1;
		s_close_fb.ident = s_listen_ident;
		s_close_fb.how = 0UL;
		TcpClose(&s_close_fb);
		s_listen_ident = 0UL;
	}
	s_tx_busy = 0U;
	s_send_inflight = 0U;
	s_recv_inflight = 0U;
	s_state = DOOM_STREAM_ST_OPEN;
}
