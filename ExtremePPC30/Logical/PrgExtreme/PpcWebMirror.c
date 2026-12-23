#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <AsTCP.h>
#include <astime.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"
#include "PpcAppLinux.h"
#include "PpcAppDos.h"
#include "PpcUiSampleApp.h"
#include "PpcWebMirror.h"

/*
 * Embedded zero-VNC HTTP/1.1 frame mirror & remote touch server (TCP port 8080).
 * Routes:
 *   GET /                 -> Minimal HTML5 canvas client (no banners/filler)
 *   GET /f                -> 512x300 RGB565 PackBits-RLE frame from backbuffer
 *   GET /t?x=N&y=N&d=0|1  -> Inject remote touch into PpcHalTouch
 *   GET /api              -> Compact live telemetry JSON
 */

enum
{
	WEB_PORT = 8080U,
	WEB_SLOTS = 4U,
	WEB_ERR_BUSY = 65535U,
	WEB_W = 512U,
	WEB_H = 300U,
	WEB_RX_CAP = 512U,
	WEB_TX_CAP = 316000U,
	WST_IDLE = 0U,
	WST_NODELAY = 1U,
	WST_SNDBUF = 2U,
	WST_RECV = 3U,
	WST_SEND = 4U,
	WST_CLOSE = 5U
};

typedef struct
{
	unsigned char state;
	unsigned long ident;
	unsigned long opt;
	unsigned char inflight;
	unsigned char rx[WEB_RX_CAP];
	unsigned long rx_len;
	unsigned char tx_small[1600];
	const unsigned char *tx_ptr;
	unsigned long tx_len;
	unsigned long tx_off;
	unsigned long age_ticks;
	struct TcpIoctl ioctl_fb;
	struct TcpRecv recv_fb;
	struct TcpSend send_fb;
	struct TcpClose close_fb;
} web_slot_t;

static unsigned char s_srv_ready = 0U;
static unsigned long s_listen_ident = 0UL;
static unsigned long s_open_wait = 0UL;
static char s_client_ip[16];
static struct TcpOpen s_open_fb;
static struct TcpServer s_srv_fb;
static web_slot_t s_slots[WEB_SLOTS];

/* Shared large TX buffer for /f RLE frames (at most one active /f encoder at a time) */
static unsigned char s_frame_tx[WEB_TX_CAP];
static unsigned char s_frame_tx_owner = 255U;

static unsigned int s_last_seen_ms = 0U;
static unsigned char s_seen_ever = 0U;
static unsigned long s_web_frames = 0UL;

static const char s_index_html[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<meta name=viewport content='width=device-width,initial-scale=1,user-scalable=no'>"
	"<title>PPC30</title>"
	"<style>html,body{margin:0;height:100%;background:#0d1117;overflow:hidden;touch-action:none;"
	"display:flex;align-items:center;justify-content:center}"
	"canvas{width:100vw;height:100vh;object-fit:contain;image-rendering:auto;cursor:pointer}"
	"#b{position:fixed;bottom:8px;right:8px;display:flex;gap:6px;font:600 12px monospace}"
	"#s,#fs{background:rgba(22,28,36,.82);color:#e8f0f8;border:1px solid #2d3846;border-radius:6px;padding:4px 8px}"
	"#fs{cursor:pointer}</style></head><body>"
	"<canvas id=c width=1024 height=600></canvas>"
	"<div id=b><span id=s>--</span><button id=fs aria-label=Fullscreen>&#x26F6;</button></div>"
	"<script>"
	"const c=document.getElementById('c'),g=c.getContext('2d');"
	"const o=document.createElement('canvas');o.width=512;o.height=300;"
	"const og=o.getContext('2d'),im=og.createImageData(512,300),p=im.data;"
	"const st=document.getElementById('s');let fc=0,t0=performance.now(),down=0,lt=0;"
	"document.getElementById('fs').onclick=()=>document.fullscreenElement?document.exitFullscreen():document.documentElement.requestFullscreen();"
	"function xy(e){const r=c.getBoundingClientRect(),ar=1024/600;"
	"let w=r.width,h=r.height,ox=0,oy=0;if(w/h>ar){w=h*ar;ox=(r.width-w)/2}else{h=w/ar;oy=(r.height-h)/2}"
	"const x=Math.max(0,Math.min(1023,Math.round((e.clientX-r.left-ox)*1024/w)));"
	"const y=Math.max(0,Math.min(599,Math.round((e.clientY-r.top-oy)*600/h)));return [x,y];}"
	"function snd(e,d){const [x,y]=xy(e);fetch(`/t?x=${x}&y=${y}&d=${d}`).catch(()=>{});}"
	"c.onpointerdown=e=>{down=1;c.setPointerCapture(e.pointerId);snd(e,1);};"
	"c.onpointermove=e=>{if(!down)return;const n=performance.now();if(n-lt>35){lt=n;snd(e,1);}};"
	"c.onpointerup=e=>{down=0;snd(e,0);};c.onpointercancel=e=>{down=0;snd(e,0);};"
	"const kq=[];let kb=0;async function kf(){if(kb)return;kb=1;while(kq.length){try{await fetch('/k?c='+kq.shift(),{cache:'no-store'});}catch(e){}}kb=0;}"
	"function ek(k){kq.push(k);kf();}"
	"window.addEventListener('keydown',e=>{let k=-1;"
	"if(e.ctrlKey&&(e.key==='c'||e.key==='C')){k=3;}"
	"else if(e.key==='Enter'){k=10;}"
	"else if(e.key==='Backspace'){k=127;}"
	"else if(e.key==='Tab'){k=9;}"
	"else if(e.key==='Escape'){k=27;}"
	"else if(e.key==='ArrowUp'){k=128;}"
	"else if(e.key==='ArrowDown'){k=129;}"
	"else if(e.key==='ArrowRight'){k=130;}"
	"else if(e.key==='ArrowLeft'){k=131;}"
	"else if(e.key.length===1){const q=e.key.charCodeAt(0);if(q>=32&&q<=126)k=q;}"
	"if(k>=0){e.preventDefault();ek(k);}});"
	"async function loop(){for(;;){try{const r=await fetch('/f',{cache:'no-store'});"
	"if(!r.ok){await new Promise(z=>setTimeout(z,100));continue;}"
	"const b=new Uint8Array(await r.arrayBuffer());"
	"if(b.length<8||b[0]!==80||b[1]!==87){continue;}"
	"let i=8,q=0;const lim=512*300*4;"
	"while(i<b.length&&q<lim){const h=b[i++];"
	"if(h&128){const cnt=(h&127)+1,lo=b[i++],hi=b[i++],v=lo|(hi<<8);"
	"const R=(v>>11)<<3,G=((v>>5)&63)<<2,B=(v&31)<<3;"
	"for(let k=0;k<cnt&&q<lim;k++){p[q++]=R;p[q++]=G;p[q++]=B;p[q++]=255;}}"
	"else{const cnt=h+1;for(let k=0;k<cnt&&q<lim;k++){const lo=b[i++],hi=b[i++],v=lo|(hi<<8);"
	"p[q++]=(v>>11)<<3;p[q++]=((v>>5)&63)<<2;p[q++]=(v&31)<<3;p[q++]=255;}}}"
	"og.putImageData(im,0,0);g.drawImage(o,0,0,1024,600);fc++;"
	"const n=performance.now();if(n-t0>=1000){st.textContent=Math.round(fc*1000/(n-t0))+' FPS';fc=0;t0=n;}}"
	"catch(e){await new Promise(z=>setTimeout(z,200));}}}"
	"loop();</script></body></html>";

static unsigned short bgra_to_565(unsigned long px)
{
	unsigned short r = (unsigned short)((px >> 19) & 0x1FUL);
	unsigned short g = (unsigned short)((px >> 10) & 0x3FUL);
	unsigned short b = (unsigned short)((px >> 3) & 0x1FUL);
	return (unsigned short)((r << 11) | (g << 5) | b);
}

static unsigned long encode_frame_rle(unsigned char *out, unsigned long cap)
{
	const unsigned long *fb = PpcHalDisp_GetBackBuffer();
	unsigned short row[WEB_W];
	unsigned long y, x, pos = 8UL;

	if ((fb == 0) || (cap < 16UL)) return 0UL;
	out[0] = 'P'; out[1] = 'W'; out[2] = '5'; out[3] = '6';
	out[4] = (unsigned char)(WEB_W & 0xFFU);
	out[5] = (unsigned char)(WEB_W >> 8);
	out[6] = (unsigned char)(WEB_H & 0xFFU);
	out[7] = (unsigned char)(WEB_H >> 8);

	for (y = 0UL; y < WEB_H; y++)
	{
		const unsigned long *src = fb + ((y * 2UL) * PPC_LCD_W);
		for (x = 0UL; x < WEB_W; x++)
		{
			row[x] = bgra_to_565(src[x * 2UL]);
		}
		x = 0UL;
		while (x < WEB_W)
		{
			unsigned short val = row[x];
			unsigned long run = 1UL;
			while ((x + run < WEB_W) && (run < 128UL) && (row[x + run] == val))
			{
				run++;
			}
			if (run >= 2UL)
			{
				if ((pos + 3UL) > cap) return pos;
				out[pos++] = (unsigned char)(0x80U | (unsigned char)(run - 1UL));
				out[pos++] = (unsigned char)(val & 0xFFU);
				out[pos++] = (unsigned char)(val >> 8);
				x += run;
			}
			else
			{
				unsigned long lit_start = x;
				unsigned long lit_len = 0UL;
				while ((x < WEB_W) && (lit_len < 128UL))
				{
					if ((x + 1UL < WEB_W) && (row[x + 1UL] == row[x])) break;
					x++;
					lit_len++;
				}
				if ((pos + 1UL + (lit_len * 2UL)) > cap) return pos;
				out[pos++] = (unsigned char)(lit_len - 1UL);
				{
					unsigned long k;
					for (k = 0UL; k < lit_len; k++)
					{
						unsigned short v = row[lit_start + k];
						out[pos++] = (unsigned char)(v & 0xFFU);
						out[pos++] = (unsigned char)(v >> 8);
					}
				}
			}
		}
	}
	return pos;
}

static int parse_query_int(const char *q, const char *key, int def_val)
{
	const char *p = strstr(q, key);
	if (p == 0) return def_val;
	p += strlen(key);
	return atoi(p);
}

static void start_close(web_slot_t *sl, unsigned char slot_idx)
{
	if (s_frame_tx_owner == slot_idx)
	{
		s_frame_tx_owner = 255U;
	}
	sl->inflight = 0U;
	memset(&sl->close_fb, 0, sizeof(sl->close_fb));
	sl->state = WST_CLOSE;
}

static void build_response(web_slot_t *sl, unsigned char slot_idx)
{
	char *req = (char *)sl->rx;
	char *sp1, *sp2;
	char path[96];
	unsigned long plen;

	s_last_seen_ms = (unsigned int)clock_ms();
	s_seen_ever = 1U;

	sl->rx[sl->rx_len < (WEB_RX_CAP - 1UL) ? sl->rx_len : (WEB_RX_CAP - 1UL)] = 0U;
	sp1 = strchr(req, ' ');
	if (sp1 == 0)
	{
		start_close(sl, slot_idx);
		return;
	}
	sp1++;
	sp2 = strchr(sp1, ' ');
	if (sp2 == 0)
	{
		start_close(sl, slot_idx);
		return;
	}
	plen = (unsigned long)(sp2 - sp1);
	if (plen >= sizeof(path)) plen = sizeof(path) - 1UL;
	memcpy(path, sp1, plen);
	path[plen] = 0;

	if ((strcmp(path, "/") == 0) || (strcmp(path, "/index.html") == 0))
	{
		if (s_frame_tx_owner == 255U)
		{
			unsigned long body_len = (unsigned long)strlen(s_index_html);
			int hdr_len = snprintf((char *)s_frame_tx, 256,
				"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
				"Content-Length: %lu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
				body_len);
			if ((hdr_len > 0) && (((unsigned long)hdr_len + body_len) < WEB_TX_CAP))
			{
				memcpy(s_frame_tx + hdr_len, s_index_html, body_len);
				s_frame_tx_owner = slot_idx;
				sl->tx_ptr = s_frame_tx;
				sl->tx_len = (unsigned long)hdr_len + body_len;
				sl->tx_off = 0UL;
				sl->inflight = 0U;
				sl->state = WST_SEND;
				return;
			}
		}
		{
			static const char busy[] = "HTTP/1.1 503 Busy\r\nContent-Length: 4\r\nConnection: close\r\n\r\nbusy";
			unsigned long n = (unsigned long)strlen(busy);
			memcpy(sl->tx_small, busy, n);
			sl->tx_ptr = sl->tx_small; sl->tx_len = n; sl->tx_off = 0UL;
			sl->inflight = 0U; sl->state = WST_SEND;
		}
	}
	else if (strncmp(path, "/f", 2) == 0)
	{
		if (s_frame_tx_owner == 255U)
		{
			unsigned long hdr_reserve = 128UL;
			unsigned long rle_len = encode_frame_rle(s_frame_tx + hdr_reserve, WEB_TX_CAP - hdr_reserve);
			char hdr[128];
			int hdr_len = snprintf(hdr, sizeof(hdr),
				"HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
				"Content-Length: %lu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
				rle_len);
			if ((hdr_len > 0) && ((unsigned long)hdr_len <= hdr_reserve))
			{
				unsigned long start_off = hdr_reserve - (unsigned long)hdr_len;
				memcpy(s_frame_tx + start_off, hdr, (unsigned long)hdr_len);
				s_frame_tx_owner = slot_idx;
				sl->tx_ptr = s_frame_tx + start_off;
				sl->tx_len = (unsigned long)hdr_len + rle_len;
				sl->tx_off = 0UL;
				sl->inflight = 0U;
				sl->state = WST_SEND;
				s_web_frames++;
				return;
			}
		}
		{
			static const char busy[] = "HTTP/1.1 503 Busy\r\nContent-Length: 4\r\nConnection: close\r\n\r\nbusy";
			unsigned long n = (unsigned long)strlen(busy);
			memcpy(sl->tx_small, busy, n);
			sl->tx_ptr = sl->tx_small; sl->tx_len = n; sl->tx_off = 0UL;
			sl->inflight = 0U; sl->state = WST_SEND;
		}
	}
	else if (strncmp(path, "/t", 2) == 0)
	{
		int tx = parse_query_int(path, "x=", -1);
		int ty = parse_query_int(path, "y=", -1);
		int td = parse_query_int(path, "d=", 0);
		if ((tx >= 0) && (ty >= 0))
		{
			PpcHalTouch_InjectRemote((signed short)tx, (signed short)ty, (unsigned char)(td != 0 ? 1U : 0U));
		}
		{
			static const char ok[] = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 2\r\nCache-Control: no-store\r\nConnection: close\r\n\r\nok";
			unsigned long n = (unsigned long)strlen(ok);
			memcpy(sl->tx_small, ok, n);
			sl->tx_ptr = sl->tx_small; sl->tx_len = n; sl->tx_off = 0UL;
			sl->inflight = 0U; sl->state = WST_SEND;
		}
	}
	else if (strncmp(path, "/k", 2) == 0)
	{
		int kc = parse_query_int(path, "c=", -1);
		if (PpcUiSample_GetActiveScreen() == PPC_SCREEN_DOS)
		{
			if ((kc >= 1) && (kc <= 131))
			{
				PpcAppDos_InjectWebKey((unsigned int)kc);
			}
		}
		else if ((kc >= 1) && (kc <= 127))
		{
			PpcAppLinux_InjectKey((unsigned char)kc);
		}
		{
			static const char ok[] = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 2\r\nCache-Control: no-store\r\nConnection: close\r\n\r\nok";
			unsigned long n = (unsigned long)strlen(ok);
			memcpy(sl->tx_small, ok, n);
			sl->tx_ptr = sl->tx_small; sl->tx_len = n; sl->tx_off = 0UL;
			sl->inflight = 0U; sl->state = WST_SEND;
		}
	}
	else if (strncmp(path, "/api", 4) == 0)
	{
		char body[256];
		int blen = snprintf(body, sizeof(body),
			"{\"fps\":%u,\"screen\":%u,\"dirty\":%u,\"hw\":%u,\"ai_cls\":%u,\"ai_anom\":%u,\"web_frames\":%lu}",
			(unsigned int)gPpcUi.Fps, (unsigned int)gPpcUi.ActiveScreen,
			(unsigned int)gPpcUi.DirtyPct, (unsigned int)(gPpcUi.DirectFbActive ? 1U : 0U),
			(unsigned int)gPpcUi.AiClass, (unsigned int)gPpcUi.AiAnomalyPct, s_web_frames);
		int tlen = snprintf((char *)sl->tx_small, sizeof(sl->tx_small),
			"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
			"Content-Length: %d\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n%s",
			blen, body);
		if (tlen > 0)
		{
			sl->tx_ptr = sl->tx_small; sl->tx_len = (unsigned long)tlen; sl->tx_off = 0UL;
			sl->inflight = 0U; sl->state = WST_SEND;
		}
		else
		{
			start_close(sl, slot_idx);
		}
	}
	else
	{
		static const char nf[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nnot found";
		unsigned long n = (unsigned long)strlen(nf);
		memcpy(sl->tx_small, nf, n);
		sl->tx_ptr = sl->tx_small; sl->tx_len = n; sl->tx_off = 0UL;
		sl->inflight = 0U; sl->state = WST_SEND;
	}
}

static void step_slot(unsigned char idx)
{
	web_slot_t *sl = &s_slots[idx];
	unsigned int iter;

	if (sl->state != WST_IDLE)
	{
		sl->age_ticks++;
		if ((sl->age_ticks > 400UL) && (sl->state != WST_CLOSE))
		{
			start_close(sl, idx);
		}
	}

	switch (sl->state)
	{
		case WST_IDLE:
			break;

		case WST_NODELAY:
			sl->opt = 1UL;
			sl->ioctl_fb.enable = 1;
			sl->ioctl_fb.ident = sl->ident;
			sl->ioctl_fb.ioctl = tcpTCP_NODELAY_SET;
			sl->ioctl_fb.pData = (unsigned long)&sl->opt;
			sl->ioctl_fb.datalen = (unsigned long)sizeof(sl->opt);
			TcpIoctl(&sl->ioctl_fb);
			if (sl->ioctl_fb.status == WEB_ERR_BUSY) break;
			memset(&sl->ioctl_fb, 0, sizeof(sl->ioctl_fb));
			sl->state = WST_SNDBUF;
			break;

		case WST_SNDBUF:
			sl->opt = 131072UL;
			sl->ioctl_fb.enable = 1;
			sl->ioctl_fb.ident = sl->ident;
			sl->ioctl_fb.ioctl = tcpSO_SNDBUF_SET;
			sl->ioctl_fb.pData = (unsigned long)&sl->opt;
			sl->ioctl_fb.datalen = (unsigned long)sizeof(sl->opt);
			TcpIoctl(&sl->ioctl_fb);
			if (sl->ioctl_fb.status == WEB_ERR_BUSY) break;
			sl->rx_len = 0UL;
			sl->inflight = 0U;
			memset(&sl->recv_fb, 0, sizeof(sl->recv_fb));
			sl->state = WST_RECV;
			break;

		case WST_RECV:
			if (sl->inflight == 0U)
			{
				memset(&sl->recv_fb, 0, sizeof(sl->recv_fb));
				sl->recv_fb.enable = 1;
				sl->recv_fb.ident = sl->ident;
				sl->recv_fb.pData = (unsigned long)(sl->rx + sl->rx_len);
				sl->recv_fb.datamax = (WEB_RX_CAP - 1UL) - sl->rx_len;
			}
			TcpRecv(&sl->recv_fb);
			if (sl->recv_fb.status == WEB_ERR_BUSY) { sl->inflight = 1U; break; }
			sl->inflight = 0U;
			if (sl->recv_fb.status == 0U)
			{
				if (sl->recv_fb.recvlen == 0UL) { start_close(sl, idx); break; }
				sl->rx_len += sl->recv_fb.recvlen;
				sl->rx[sl->rx_len] = 0U;
				if ((strstr((const char *)sl->rx, "\r\n\r\n") != 0) ||
					(strstr((const char *)sl->rx, "\n") != 0) ||
					(sl->rx_len >= (WEB_RX_CAP - 2UL)))
				{
					build_response(sl, idx);
				}
			}
			else if ((sl->recv_fb.status != tcpERR_NO_DATA) && (sl->recv_fb.status != tcpERR_WOULDBLOCK))
			{
				start_close(sl, idx);
			}
			break;

		case WST_SEND:
			for (iter = 0U; iter < 6U; iter++)
			{
				unsigned long remain = sl->tx_len - sl->tx_off;
				if (remain == 0UL) { start_close(sl, idx); break; }
				if (sl->inflight == 0U)
				{
					unsigned long chunk = (remain > 65536UL) ? 65536UL : remain;
					memset(&sl->send_fb, 0, sizeof(sl->send_fb));
					sl->send_fb.enable = 1;
					sl->send_fb.ident = sl->ident;
					sl->send_fb.pData = (unsigned long)(sl->tx_ptr + sl->tx_off);
					sl->send_fb.datalen = chunk;
				}
				TcpSend(&sl->send_fb);
				if (sl->send_fb.status == WEB_ERR_BUSY) { sl->inflight = 1U; break; }
				sl->inflight = 0U;
				if ((sl->send_fb.status == 0U) || (sl->send_fb.status == tcpERR_SENTLEN))
				{
					sl->tx_off += sl->send_fb.sentlen;
					if (sl->tx_off >= sl->tx_len) { start_close(sl, idx); break; }
					if (sl->send_fb.sentlen == 0UL) break;
				}
				else if (sl->send_fb.status == tcpERR_WOULDBLOCK)
				{
					break;
				}
				else
				{
					start_close(sl, idx);
					break;
				}
			}
			break;

		case WST_CLOSE:
			if (sl->ident == 0UL) { sl->state = WST_IDLE; break; }
			sl->close_fb.enable = 1;
			sl->close_fb.ident = sl->ident;
			sl->close_fb.how = 0UL;
			TcpClose(&sl->close_fb);
			if (sl->close_fb.status == WEB_ERR_BUSY) break;
			sl->ident = 0UL;
			sl->age_ticks = 0UL;
			sl->state = WST_IDLE;
			break;
	}
}

void PpcWebMirror_Init(void)
{
	s_srv_ready = 0U;
	s_listen_ident = 0UL;
	s_open_wait = 0UL;
	s_frame_tx_owner = 255U;
	s_seen_ever = 0U;
	s_last_seen_ms = 0U;
	s_web_frames = 0UL;
	memset(&s_open_fb, 0, sizeof(s_open_fb));
	memset(&s_srv_fb, 0, sizeof(s_srv_fb));
	memset(s_slots, 0, sizeof(s_slots));
}

void PpcWebMirror_Cyclic(void)
{
	unsigned char i;

	if (s_srv_ready == 0U)
	{
		if (s_open_wait > 0UL) { s_open_wait--; return; }
		s_open_fb.enable = 1;
		s_open_fb.pIfAddr = 0UL;
		s_open_fb.port = WEB_PORT;
		s_open_fb.options = tcpOPT_REUSEADDR;
		TcpOpen(&s_open_fb);
		if (s_open_fb.status == WEB_ERR_BUSY) return;
		if ((s_open_fb.status == 0U) && (s_open_fb.ident != 0UL))
		{
			s_listen_ident = s_open_fb.ident;
			s_srv_ready = 1U;
			memset(&s_srv_fb, 0, sizeof(s_srv_fb));
		}
		else
		{
			memset(&s_open_fb, 0, sizeof(s_open_fb));
			s_open_wait = 100UL;
		}
		return;
	}

	/* Accept new clients into any idle slot */
	for (i = 0U; i < WEB_SLOTS; i++)
	{
		if (s_slots[i].state == WST_IDLE)
		{
			s_srv_fb.enable = 1;
			s_srv_fb.ident = s_listen_ident;
			s_srv_fb.backlog = 4UL;
			s_srv_fb.pIpAddr = (unsigned long)s_client_ip;
			TcpServer(&s_srv_fb);
			if (s_srv_fb.status == WEB_ERR_BUSY) break;
			if ((s_srv_fb.status == 0U) && (s_srv_fb.identclnt != 0UL))
			{
				s_slots[i].ident = s_srv_fb.identclnt;
				s_slots[i].state = WST_NODELAY;
				s_slots[i].age_ticks = 0UL;
				s_slots[i].inflight = 0U;
				memset(&s_slots[i].ioctl_fb, 0, sizeof(s_slots[i].ioctl_fb));
				memset(&s_srv_fb, 0, sizeof(s_srv_fb));
			}
			else if (s_srv_fb.status != tcpERR_NOCLIENT)
			{
				memset(&s_srv_fb, 0, sizeof(s_srv_fb));
			}
			break;
		}
	}

	for (i = 0U; i < WEB_SLOTS; i++)
	{
		step_slot(i);
	}
}

static void close_ident_sync(unsigned long ident)
{
	struct TcpClose fb;
	unsigned int tries = 0U;
	if (ident == 0UL) return;
	memset(&fb, 0, sizeof(fb));
	while (tries < 100U)
	{
		fb.enable = 1;
		fb.ident = ident;
		fb.how = 0UL;
		TcpClose(&fb);
		if (fb.status != WEB_ERR_BUSY) break;
		tries++;
	}
}

void PpcWebMirror_Exit(void)
{
	unsigned char i;
	for (i = 0U; i < WEB_SLOTS; i++)
	{
		if (s_slots[i].ident != 0UL)
		{
			close_ident_sync(s_slots[i].ident);
			s_slots[i].ident = 0UL;
		}
	}
	if (s_listen_ident != 0UL)
	{
		close_ident_sync(s_listen_ident);
		s_listen_ident = 0UL;
	}
	s_srv_ready = 0U;
	s_frame_tx_owner = 255U;
	memset(s_slots, 0, sizeof(s_slots));
}

unsigned char PpcWebMirror_IsClientActive(void)
{
	if (s_seen_ever == 0U) return 0U;
	return (((unsigned int)clock_ms() - s_last_seen_ms) < 3000U) ? 1U : 0U;
}

unsigned long PpcWebMirror_GetFrameCount(void)
{
	return s_web_frames;
}
