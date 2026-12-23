#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <astime.h>
#include <FileIO.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"
#include "PpcUiCore.h"
#include "PpcUiFont.h"
#include "PpcUiWidgets.h"
#include "PpcAppLinux.h"
#include "default64mbdtc.h"

/*
 * RISC-V 32-bit (rv32ima) Linux 6.1.14 + BusyBox VM running inside B&R AR6
 * via cnlohr/mini-rv32ima (MIT License).
 * Boots USER/Linux/Image in a 20 MB guest RAM allocation with a built-in
 * VT100/ANSI terminal, quick-command buttons, touch QWERTY keyboard, and
 * :8080 Web keyboard forwarding (/k?c=NN).
 */

enum
{
	LINUX_RAM_BYTES = (20UL * 1024UL * 1024UL),
	LINUX_CHUNK_BYTES = 65536UL,
	LINUX_RX_CAP = 256U,
	TERM_COLS = 69,
	TERM_ROWS = 23,
	TERM_X = 20,
	TERM_Y = 96,
	TERM_CELL_W = 11,
	TERM_CELL_H = 15,
	LSTATE_IDLE = 0U,
	LSTATE_LINK = 1U,
	LSTATE_OPEN = 2U,
	LSTATE_READ = 3U,
	LSTATE_CLOSE = 4U,
	LSTATE_RUN = 5U,
	LSTATE_WFI = 6U,
	LSTATE_HALT = 7U,
	LSTATE_ERR = 255U
};

static uint32_t s_ram_amt = LINUX_RAM_BYTES;
static uint8_t *s_ram_image = 0;
static struct MiniRV32IMAState *s_core = 0;

/* UART RX ring buffer */
static volatile unsigned char s_rx_buf[LINUX_RX_CAP];
static volatile unsigned int s_rx_head = 0U;
static volatile unsigned int s_rx_tail = 0U;

/* VT100 terminal buffer */
static char s_term_ch[TERM_ROWS][TERM_COLS];
static unsigned long s_term_fg[TERM_ROWS][TERM_COLS];
static int s_cur_row = 0;
static int s_cur_col = 0;
static unsigned long s_cur_fg = 0xFF56E39FUL; /* retro phosphor green */
static unsigned char s_esc_state = 0U; /* 0=normal, 1=ESC, 2=CSI */
static int s_csi_params[4];
static int s_csi_count = 0;
static int s_csi_cur = 0;
static unsigned char s_term_dirty = 1U;
static unsigned long s_rx_lines = 0UL;
static unsigned long s_last_blink_ms = 0UL;
static unsigned char s_cursor_on = 1U;

/* FileIO preloader state */
static const char s_dev_name[] = "LINUXDATA";
static const char s_dev_param[] = "/DEVICE=USER_PATH";
static DevLink_typ s_fb_link;
static FileOpen_typ s_fb_open;
static FileRead_typ s_fb_read;
static FileClose_typ s_fb_close;
static unsigned long s_open_ident = 0UL;
static unsigned long s_img_len = 0UL;
static unsigned long s_img_off = 0UL;
static unsigned long s_img_chunk = 0UL;

/* VM state & telemetry */
static unsigned short s_state = LSTATE_IDLE;
static unsigned char s_boot_started = 0U;
static char s_err_msg[64];
static unsigned long s_last_vm_ms = 0UL;
static unsigned long s_last_mips_ms = 0UL;
static unsigned long s_mips_instrs = 0UL;
static float s_mips = 0.0f;
static uint64_t s_total_cycles = 0ULL;
static unsigned long s_last_tel_ms = 0UL;

/* Alignment-safe memcpy-based memory accessors for ARMv7 Cortex-A8 */
static inline uint32_t rv_load4(const uint8_t *img, uint32_t ofs)
{
	uint32_t v;
	memcpy(&v, img + ofs, 4);
	return v;
}
static inline uint16_t rv_load2(const uint8_t *img, uint32_t ofs)
{
	uint16_t v;
	memcpy(&v, img + ofs, 2);
	return v;
}
static inline uint8_t rv_load1(const uint8_t *img, uint32_t ofs)
{
	return img[ofs];
}
static inline int32_t rv_load2s(const uint8_t *img, uint32_t ofs)
{
	int16_t v;
	memcpy(&v, img + ofs, 2);
	return (int32_t)v;
}
static inline int32_t rv_load1s(const uint8_t *img, uint32_t ofs)
{
	return (int32_t)((int8_t)img[ofs]);
}
static inline void rv_store4(uint8_t *img, uint32_t ofs, uint32_t v)
{
	memcpy(img + ofs, &v, 4);
}
static inline void rv_store2(uint8_t *img, uint32_t ofs, uint16_t v)
{
	memcpy(img + ofs, &v, 2);
}
static inline void rv_store1(uint8_t *img, uint32_t ofs, uint8_t v)
{
	img[ofs] = v;
}

static void term_scroll_up(void)
{
	int r, c;
	for (r = 0; r < (TERM_ROWS - 1); r++)
	{
		memcpy(s_term_ch[r], s_term_ch[r + 1], TERM_COLS);
		memcpy(s_term_fg[r], s_term_fg[r + 1], TERM_COLS * sizeof(unsigned long));
	}
	for (c = 0; c < TERM_COLS; c++)
	{
		s_term_ch[TERM_ROWS - 1][c] = ' ';
		s_term_fg[TERM_ROWS - 1][c] = s_cur_fg;
	}
}

static void term_clear(void)
{
	int r, c;
	for (r = 0; r < TERM_ROWS; r++)
	{
		for (c = 0; c < TERM_COLS; c++)
		{
			s_term_ch[r][c] = ' ';
			s_term_fg[r][c] = 0xFF56E39FUL;
		}
	}
	s_cur_row = 0;
	s_cur_col = 0;
	s_cur_fg = 0xFF56E39FUL;
	s_esc_state = 0U;
	s_term_dirty = 1U;
}

static void term_apply_sgr(int code)
{
	switch (code)
	{
		case 0: s_cur_fg = 0xFF56E39FUL; break;
		case 30: case 90: s_cur_fg = 0xFF7D90A4UL; break;
		case 31: case 91: s_cur_fg = 0xFFFF6B6BUL; break;
		case 32: case 92: s_cur_fg = 0xFF56E39FUL; break;
		case 33: case 93: s_cur_fg = 0xFFF1C40FUL; break;
		case 34: case 94: s_cur_fg = 0xFF5CA8FFUL; break;
		case 35: case 95: s_cur_fg = 0xFFD980FAUL; break;
		case 36: case 96: s_cur_fg = 0xFF00D4FFUL; break;
		case 37: case 97: s_cur_fg = 0xFFE8F0F8UL; break;
		default: break;
	}
}

static void term_putc(unsigned char ch)
{
	if (s_esc_state == 3U)
	{
		s_esc_state = 0U;
		return;
	}
	if (s_esc_state == 1U)
	{
		if (ch == '[')
		{
			s_esc_state = 2U;
			s_csi_count = 0;
			s_csi_cur = 0;
			memset(s_csi_params, 0, sizeof(s_csi_params));
		}
		else if ((ch == '(') || (ch == ')'))
		{
			s_esc_state = 3U;
		}
		else
		{
			s_esc_state = 0U;
		}
		return;
	}
	if (s_esc_state == 2U)
	{
		if ((ch >= '0') && (ch <= '9'))
		{
			s_csi_cur = (s_csi_cur * 10) + (int)(ch - '0');
			return;
		}
		if (ch == ';')
		{
			if (s_csi_count < 4) s_csi_params[s_csi_count++] = s_csi_cur;
			s_csi_cur = 0;
			return;
		}
		if ((ch == '?') || (ch == '>')) return;
		if (s_csi_count < 4) s_csi_params[s_csi_count++] = s_csi_cur;
		if (ch == 'm')
		{
			int i;
			for (i = 0; i < s_csi_count; i++) term_apply_sgr(s_csi_params[i]);
		}
		else if ((ch == 'J') && (s_csi_params[0] == 2))
		{
			term_clear();
		}
		else if ((ch == 'H') || (ch == 'f'))
		{
			int nr = (s_csi_params[0] > 0) ? (s_csi_params[0] - 1) : 0;
			int nc = ((s_csi_count > 1) && (s_csi_params[1] > 0)) ? (s_csi_params[1] - 1) : 0;
			if (nr >= TERM_ROWS) nr = TERM_ROWS - 1;
			if (nc >= TERM_COLS) nc = TERM_COLS - 1;
			s_cur_row = nr;
			s_cur_col = nc;
		}
		else if (ch == 'K')
		{
			int c;
			for (c = s_cur_col; c < TERM_COLS; c++)
			{
				s_term_ch[s_cur_row][c] = ' ';
				s_term_fg[s_cur_row][c] = s_cur_fg;
			}
		}
		s_esc_state = 0U;
		s_term_dirty = 1U;
		return;
	}

	if (ch == 0x1BU) { s_esc_state = 1U; return; }
	if (ch == '\r') { s_cur_col = 0; s_term_dirty = 1U; return; }
	if (ch == '\n')
	{
		s_cur_col = 0;
		s_cur_row++;
		s_rx_lines++;
		if (s_cur_row >= TERM_ROWS)
		{
			s_cur_row = TERM_ROWS - 1;
			term_scroll_up();
		}
		s_term_dirty = 1U;
		return;
	}
	if ((ch == '\b') || (ch == 0x7FU))
	{
		if (s_cur_col > 0)
		{
			s_cur_col--;
			s_term_ch[s_cur_row][s_cur_col] = ' ';
		}
		s_term_dirty = 1U;
		return;
	}
	if (ch == '\t')
	{
		int next = (s_cur_col + 4) & ~3;
		if (next >= TERM_COLS) next = TERM_COLS - 1;
		s_cur_col = next;
		s_term_dirty = 1U;
		return;
	}
	if ((ch >= 0x20U) && (ch <= 0x7EU))
	{
		s_term_ch[s_cur_row][s_cur_col] = (char)ch;
		s_term_fg[s_cur_row][s_cur_col] = s_cur_fg;
		s_cur_col++;
		if (s_cur_col >= TERM_COLS)
		{
			s_cur_col = 0;
			s_cur_row++;
			if (s_cur_row >= TERM_ROWS)
			{
				s_cur_row = TERM_ROWS - 1;
				term_scroll_up();
			}
		}
		s_term_dirty = 1U;
	}
}

static void term_puts(const char *s)
{
	if (s == 0) return;
	while (*s != '\0') term_putc((unsigned char)*s++);
}

static int rx_has_data(void)
{
	return (s_rx_head != s_rx_tail) ? 1 : 0;
}

static uint32_t rx_pop(void)
{
	unsigned int t = s_rx_tail;
	uint32_t ch;
	if (s_rx_head == t) return 0U;
	ch = (uint32_t)s_rx_buf[t];
	s_rx_tail = (t + 1U) & (LINUX_RX_CAP - 1U);
	return ch;
}

static uint32_t rv_handle_store(uint32_t addy, uint32_t val);
static uint32_t rv_handle_load(uint32_t addy);

static void rv_handle_csr_write(uint8_t *image, uint16_t csrno, uint32_t value)
{
	char tmp[24];
	if (csrno == 0x136U)
	{
		snprintf(tmp, sizeof(tmp), "%d", (int)value);
		term_puts(tmp);
	}
	else if (csrno == 0x137U)
	{
		snprintf(tmp, sizeof(tmp), "%08x", (unsigned int)value);
		term_puts(tmp);
	}
	else if (csrno == 0x138U)
	{
		uint32_t p = value - 0x80000000UL;
		uint32_t lim = 0U;
		while ((p < s_ram_amt) && (image[p] != 0U) && (lim < 256U))
		{
			term_putc(image[p++]);
			lim++;
		}
	}
	else if (csrno == 0x139U)
	{
		term_putc((unsigned char)(value & 0xFFU));
	}
}

static int32_t rv_handle_csr_read(uint16_t csrno)
{
	if (csrno == 0x140U)
	{
		if (rx_has_data() == 0) return -1;
		return (int32_t)rx_pop();
	}
	return 0;
}

#define MINIRV32WARN(...) do { } while (0)
#define MINIRV32_DECORATE static
#define MINI_RV32_RAM_SIZE s_ram_amt
#define MINIRV32_IMPLEMENTATION
#define MINIRV32_CUSTOM_MEMORY_BUS
#define MINIRV32_LOAD4(ofs)        rv_load4(image, (ofs))
#define MINIRV32_LOAD2(ofs)        rv_load2(image, (ofs))
#define MINIRV32_LOAD1(ofs)        rv_load1(image, (ofs))
#define MINIRV32_LOAD2_SIGNED(ofs) rv_load2s(image, (ofs))
#define MINIRV32_LOAD1_SIGNED(ofs) rv_load1s(image, (ofs))
#define MINIRV32_STORE4(ofs, val)  rv_store4(image, (ofs), (uint32_t)(val))
#define MINIRV32_STORE2(ofs, val)  rv_store2(image, (ofs), (uint16_t)(val))
#define MINIRV32_STORE1(ofs, val)  rv_store1(image, (ofs), (uint8_t)(val))
#define MINIRV32_HANDLE_MEM_STORE_CONTROL(addy, val) do { uint32_t _rc = rv_handle_store((addy), (val)); if (_rc != 0U) return (int32_t)_rc; } while (0)
#define MINIRV32_HANDLE_MEM_LOAD_CONTROL(addy, rval) do { (rval) = rv_handle_load((addy)); } while (0)
#define MINIRV32_OTHERCSR_WRITE(csrno, value) rv_handle_csr_write(image, (csrno), (value))
#define MINIRV32_OTHERCSR_READ(csrno, value)  do { (value) = rv_handle_csr_read((csrno)); } while (0)

#include "mini-rv32ima.h"

static uint32_t rv_handle_store(uint32_t addy, uint32_t val)
{
	if (addy == 0x10000000UL)
	{
		term_putc((unsigned char)(val & 0xFFU));
	}
	else if (addy == 0x11004004UL)
	{
		s_core->timermatchh = val;
	}
	else if (addy == 0x11004000UL)
	{
		s_core->timermatchl = val;
	}
	else if (addy == 0x11100000UL)
	{
		s_core->pc += 4U;
		return val;
	}
	return 0U;
}

static uint32_t rv_handle_load(uint32_t addy)
{
	if (addy == 0x10000005UL)
	{
		return 0x60U | (uint32_t)rx_has_data();
	}
	else if ((addy == 0x10000000UL) && (rx_has_data() != 0))
	{
		return rx_pop();
	}
	else if (addy == 0x1100bffcUL)
	{
		return s_core->timerh;
	}
	else if (addy == 0x1100bff8UL)
	{
		return s_core->timerl;
	}
	return 0U;
}

static void setup_dtb_and_core(void)
{
	uint32_t dtb_ptr = (uint32_t)((s_ram_amt - sizeof(default64mbdtb) - sizeof(struct MiniRV32IMAState)) & ~15UL);
	uint32_t magic_ram;
	memcpy(s_ram_image + dtb_ptr, default64mbdtb, sizeof(default64mbdtb));
	memcpy(&magic_ram, s_ram_image + dtb_ptr + 0x13cU, 4);
	if (magic_ram == 0x00c0ff03U)
	{
		uint32_t validram = dtb_ptr;
		uint32_t be_ram = (validram >> 24) |
			(((validram >> 16) & 0xFFU) << 8) |
			(((validram >> 8) & 0xFFU) << 16) |
			((validram & 0xFFU) << 24);
		memcpy(s_ram_image + dtb_ptr + 0x13cU, &be_ram, 4);
	}
	s_core = (struct MiniRV32IMAState *)(s_ram_image + s_ram_amt - sizeof(struct MiniRV32IMAState));
	memset(s_core, 0, sizeof(*s_core));
	s_core->pc = MINIRV32_RAM_IMAGE_OFFSET;
	s_core->regs[10] = 0x00U;
	s_core->regs[11] = dtb_ptr + MINIRV32_RAM_IMAGE_OFFSET;
	s_core->extraflags = 3U; /* Machine mode */
	s_last_vm_ms = (unsigned long)clock_ms();
	s_last_mips_ms = s_last_vm_ms;
	s_mips_instrs = 0UL;
	s_total_cycles = 0ULL;
	s_mips = 0.0f;
}

static void start_boot_preload(void)
{
	term_clear();
	term_puts("[PPC30-RV32] Mounting USER/Linux/Image...\r\n");
	memset(&s_fb_link, 0, sizeof(s_fb_link));
	memset(&s_fb_open, 0, sizeof(s_fb_open));
	memset(&s_fb_read, 0, sizeof(s_fb_read));
	memset(&s_fb_close, 0, sizeof(s_fb_close));
	s_open_ident = 0UL;
	s_img_len = 0UL;
	s_img_off = 0UL;
	s_img_chunk = 0UL;
	s_err_msg[0] = '\0';
	s_rx_head = 0U;
	s_rx_tail = 0U;
	s_rx_lines = 0UL;
	s_boot_started = 1U;
	s_state = LSTATE_LINK;
}

static void set_error(const char *msg)
{
	strncpy(s_err_msg, msg, sizeof(s_err_msg) - 1);
	s_err_msg[sizeof(s_err_msg) - 1] = '\0';
	term_puts("[ERR] ");
	term_puts(s_err_msg);
	term_puts("\r\n");
	s_state = LSTATE_ERR;
}

static void step_preload(void)
{
	char msg[64];
	switch (s_state)
	{
		case LSTATE_LINK:
			s_fb_link.enable = 1;
			s_fb_link.pDevice = (unsigned long)s_dev_name;
			s_fb_link.pParam = (unsigned long)s_dev_param;
			DevLink(&s_fb_link);
			if ((s_fb_link.status == ERR_OK) || (s_fb_link.status == fiERR_DEVICE_ALREADY_EXIST))
			{
				s_fb_link.enable = 0;
				DevLink(&s_fb_link);
				s_state = LSTATE_OPEN;
			}
			else if (s_fb_link.status != ERR_FUB_BUSY)
			{
				s_fb_link.enable = 0;
				DevLink(&s_fb_link);
				snprintf(msg, sizeof(msg), "DEVLINK ERR %u", (unsigned int)s_fb_link.status);
				set_error(msg);
			}
			break;

		case LSTATE_OPEN:
			s_fb_open.enable = 1;
			s_fb_open.pDevice = (unsigned long)s_dev_name;
			s_fb_open.pFile = (unsigned long)"Linux/Image";
			s_fb_open.mode = fiREAD_ONLY;
			FileOpen(&s_fb_open);
			if (s_fb_open.status == ERR_OK)
			{
				s_open_ident = s_fb_open.ident;
				s_img_len = s_fb_open.filelen;
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				if ((s_img_len == 0UL) || (s_img_len > (s_ram_amt - 65536UL)))
				{
					set_error("INVALID IMAGE SIZE");
					break;
				}
				if (s_ram_image == 0)
				{
					s_ram_image = (uint8_t *)malloc((size_t)s_ram_amt);
				}
				if (s_ram_image == 0)
				{
					set_error("MALLOC 20 MB FAILED");
					break;
				}
				memset(s_ram_image, 0, (size_t)s_ram_amt);
				s_img_off = 0UL;
				snprintf(msg, sizeof(msg), "[PPC30-RV32] Loading %lu B into 20 MB RAM...\r\n", s_img_len);
				term_puts(msg);
				s_state = LSTATE_READ;
			}
			else if (s_fb_open.status != ERR_FUB_BUSY)
			{
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				if (s_fb_open.status == fiERR_FILE_NOT_FOUND)
				{
					set_error("MISSING USER/Linux/Image");
				}
				else
				{
					snprintf(msg, sizeof(msg), "OPEN ERR %u", (unsigned int)s_fb_open.status);
					set_error(msg);
				}
			}
			break;

		case LSTATE_READ:
			if (s_img_off >= s_img_len)
			{
				s_state = LSTATE_CLOSE;
				break;
			}
			if (s_fb_read.enable == 0)
			{
				unsigned long rem = s_img_len - s_img_off;
				s_img_chunk = (rem > LINUX_CHUNK_BYTES) ? LINUX_CHUNK_BYTES : rem;
				s_fb_read.enable = 1;
				s_fb_read.ident = s_open_ident;
				s_fb_read.offset = s_img_off;
				s_fb_read.pDest = (unsigned long)(s_ram_image + s_img_off);
				s_fb_read.len = s_img_chunk;
			}
			FileRead(&s_fb_read);
			if (s_fb_read.status == ERR_OK)
			{
				s_img_off += s_img_chunk;
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				if (s_img_off >= s_img_len)
				{
					s_state = LSTATE_CLOSE;
				}
			}
			else if (s_fb_read.status != ERR_FUB_BUSY)
			{
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				snprintf(msg, sizeof(msg), "READ ERR %u", (unsigned int)s_fb_read.status);
				set_error(msg);
			}
			break;

		case LSTATE_CLOSE:
			s_fb_close.enable = 1;
			s_fb_close.ident = s_open_ident;
			FileClose(&s_fb_close);
			if (s_fb_close.status != ERR_FUB_BUSY)
			{
				s_fb_close.enable = 0;
				FileClose(&s_fb_close);
				s_open_ident = 0UL;
				setup_dtb_and_core();
				term_puts("[PPC30-RV32] Booting RV32IMA Linux 6.1.14...\r\n");
				s_state = LSTATE_RUN;
			}
			break;

		default:
			break;
	}
}

void PpcAppLinux_Init(void)
{
	s_ram_image = 0;
	s_core = 0;
	s_state = LSTATE_IDLE;
	s_boot_started = 0U;
	s_err_msg[0] = '\0';
	s_rx_head = 0U;
	s_rx_tail = 0U;
	s_rx_lines = 0UL;
	s_mips = 0.0f;
	s_total_cycles = 0ULL;
	s_last_tel_ms = 0UL;
	s_last_blink_ms = 0UL;
	s_cursor_on = 1U;
	term_clear();
	term_puts("[PPC30-RV32] Ready.\r\n");
}

void PpcAppLinux_InjectKey(unsigned char ch)
{
	unsigned int next = (s_rx_head + 1U) & (LINUX_RX_CAP - 1U);
	if (next != s_rx_tail)
	{
		s_rx_buf[s_rx_head] = ch;
		s_rx_head = next;
	}
	if ((s_core != 0) && ((s_state == LSTATE_RUN) || (s_state == LSTATE_WFI)))
	{
		s_core->extraflags &= ~4U; /* Wake immediately from WFI */
		if (s_state == LSTATE_WFI) s_state = LSTATE_RUN;
	}
}

void PpcAppLinux_InjectString(const char *s)
{
	if (s == 0) return;
	while (*s != '\0')
	{
		PpcAppLinux_InjectKey((unsigned char)*s++);
	}
}

void PpcAppLinux_Step(unsigned char is_active)
{
	unsigned long now_ms;
	unsigned long delta_ms;
	unsigned long t0_ms;
	unsigned int b;

	if (is_active == 0U) return;

	if ((s_state == LSTATE_IDLE) && (s_boot_started == 0U))
	{
		start_boot_preload();
		return;
	}

	if ((s_state >= LSTATE_LINK) && (s_state <= LSTATE_CLOSE))
	{
		step_preload();
		return;
	}

	if (((s_state != LSTATE_RUN) && (s_state != LSTATE_WFI)) || (s_core == 0) || (s_ram_image == 0))
	{
		return;
	}

	now_ms = (unsigned long)clock_ms();
	delta_ms = now_ms - s_last_vm_ms;
	if (delta_ms > 50UL) delta_ms = 50UL;
	if (delta_ms == 0UL) delta_ms = 1UL;
	s_last_vm_ms = now_ms;
	t0_ms = now_ms;

	for (b = 0U; b < 64U; b++)
	{
		uint32_t elapsed_us = (b == 0U) ? (uint32_t)(delta_ms * 1000UL) : 0U;
		int32_t ret = MiniRV32IMAStep(s_core, s_ram_image, 0U, elapsed_us, 2048);
		if (ret == 0)
		{
			s_state = LSTATE_RUN;
			s_mips_instrs += 2048UL;
			s_total_cycles += 2048ULL;
		}
		else if (ret == 1)
		{
			s_state = LSTATE_WFI;
			s_core->cyclel += 2048U;
			if (s_core->cyclel < 2048U) s_core->cycleh++;
			break;
		}
		else if (ret == 0x7777)
		{
			start_boot_preload();
			break;
		}
		else if (ret == 0x5555)
		{
			term_puts("\r\n[PPC30-RV32] Guest powered off.\r\n");
			s_state = LSTATE_HALT;
			break;
		}
		else
		{
			set_error("VM FAULT");
			break;
		}

		if (((unsigned long)clock_ms() - t0_ms) >= 5UL)
		{
			break;
		}
	}

	if ((now_ms - s_last_mips_ms) >= 500UL)
	{
		unsigned long el = now_ms - s_last_mips_ms;
		s_mips = ((float)s_mips_instrs) / ((float)el * 1000.0f);
		s_mips_instrs = 0UL;
		s_last_mips_ms = now_ms;
	}
}

static void draw_term_cells(unsigned long *fb)
{
	int r, c, gy, gx;
	unsigned long bg = 0xFF070C09UL;
	unsigned long cursor_col = 0xFF56E39FUL;

	for (r = 0; r < TERM_ROWS; r++)
	{
		int py = TERM_Y + (r * TERM_CELL_H);
		for (gy = 0; gy < TERM_CELL_H; gy++)
		{
			unsigned long *dst = fb + ((py + gy) * PPC_LCD_W) + TERM_X;
			int px;
			for (px = 0; px < (TERM_COLS * TERM_CELL_W); px++) dst[px] = bg;
		}
		for (c = 0; c < TERM_COLS; c++)
		{
			char ch = s_term_ch[r][c];
			if ((ch > 0x20) && (ch <= 0x7E))
			{
				const unsigned char *glyph = PpcUiFont_GetGlyph(ch);
				unsigned long fg = s_term_fg[r][c];
				int px = TERM_X + (c * TERM_CELL_W);
				for (gy = 0; gy < 7; gy++)
				{
					unsigned char bits = glyph[gy];
					if (bits == 0U) continue;
					{
						unsigned long *d0 = fb + ((py + gy * 2) * PPC_LCD_W) + px;
						unsigned long *d1 = d0 + PPC_LCD_W;
						for (gx = 0; gx < 5; gx++)
						{
							if ((bits & (0x10U >> gx)) != 0U)
							{
								int ox = gx * 2;
								d0[ox] = fg; d0[ox + 1] = fg;
								d1[ox] = fg; d1[ox + 1] = fg;
							}
						}
					}
				}
			}
		}
	}

	/* Blinking phosphor block cursor */
	if (s_cursor_on != 0U)
	{
		int cx = TERM_X + (s_cur_col * TERM_CELL_W);
		int cy = TERM_Y + (s_cur_row * TERM_CELL_H);
		for (gy = 0; gy < 13; gy++)
		{
			unsigned long *d = fb + ((cy + gy) * PPC_LCD_W) + cx;
			for (gx = 0; gx < 9; gx++) d[gx] = cursor_col;
		}
	}
}

static void draw_kbd_row(ppc_ui_ctx_t *ctx, signed long x0, signed long y, const char *keys, int count, signed long kw)
{
	int i;
	signed long gap = 4;
	char lbl[2] = { 0, 0 };

	for (i = 0; i < count; i++)
	{
		signed long x = x0 + (i * (kw + gap));
		unsigned char ch = (unsigned char)keys[i];
		lbl[0] = (char)ch;
		if (PpcUi_Button(ctx, x, y, kw, 29, lbl, PPC_COL_BORDER_HI) != 0U)
		{
			if ((ch >= 'A') && (ch <= 'Z')) ch = (unsigned char)(ch + ('a' - 'A'));
			PpcAppLinux_InjectKey(ch);
		}
	}
}

static void draw_kv_small(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, const char *k, const char *v, unsigned long vcol)
{
	unsigned long vw = PpcUiFont_MeasureWidth(v, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y, k, 2UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y, v, 2UL, vcol);
}

void PpcAppLinux_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	unsigned long now_ms = (unsigned long)PpcHalTouch_GetTicksMs();
	const char *st_txt;
	unsigned long st_col;
	char buf[32];

	if ((now_ms - s_last_blink_ms) >= 500UL)
	{
		s_last_blink_ms = now_ms;
		s_cursor_on = s_cursor_on ? 0U : 1U;
		s_term_dirty = 1U;
	}

	if (full_redraw != 0U)
	{
		PpcUi_Card(ctx, 12, 62, 776, 384, "RISC-V RV32IMA LINUX 6.1.14 (BUSYBOX CONSOLE)");
		PpcUi_Card(ctx, 796, 62, 216, 384, "CMDS & VM");
		PpcUi_FillRoundRect(ctx, 12, 452, 1000, 140, 8, PPC_COL_SURFACE);
		PpcUi_DrawRoundRect(ctx, 12, 452, 1000, 140, 8, PPC_COL_BORDER);

		/* Quick command buttons */
		if (PpcUi_Button(ctx, 808, 102, 192, 32, "uname -a", PPC_COL_CYAN) != 0U)
			PpcAppLinux_InjectString("uname -a\n");
		if (PpcUi_Button(ctx, 808, 138, 192, 32, "cpuinfo", PPC_COL_CYAN) != 0U)
			PpcAppLinux_InjectString("cat /proc/cpuinfo\n");
		if (PpcUi_Button(ctx, 808, 174, 192, 32, "free", PPC_COL_CYAN) != 0U)
			PpcAppLinux_InjectString("free\n");
		if (PpcUi_Button(ctx, 808, 210, 192, 32, "ls -la /", PPC_COL_CYAN) != 0U)
			PpcAppLinux_InjectString("ls -la /\n");
		if (PpcUi_Button(ctx, 808, 246, 192, 32, "ps", PPC_COL_CYAN) != 0U)
			PpcAppLinux_InjectString("ps\n");
		if (PpcUi_Button(ctx, 808, 282, 192, 32, "dmesg", PPC_COL_CYAN) != 0U)
			PpcAppLinux_InjectString("dmesg | tail -n 12\n");

		if (PpcUi_Button(ctx, 808, 318, 60, 32, "ROOT", PPC_COL_GREEN) != 0U)
			PpcAppLinux_InjectString("root\n");
		if (PpcUi_Button(ctx, 872, 318, 56, 32, "^C", PPC_COL_YELLOW) != 0U)
			PpcAppLinux_InjectKey(0x03U);
		if (PpcUi_Button(ctx, 932, 318, 68, 32, (s_state == LSTATE_ERR) ? "RETRY" : "BOOT", PPC_COL_RED) != 0U)
			start_boot_preload();

		/* Touch QWERTY keyboard (4 rows) */
		draw_kbd_row(ctx, 46, 460, "1234567890-/", 12, 74);
		draw_kbd_row(ctx, 84, 493, "QWERTYUIOP", 10, 82);
		draw_kbd_row(ctx, 84, 526, "ASDFGHJKL|", 10, 82);
		draw_kbd_row(ctx, 20, 559, "ZXCVBNM.", 8, 68);
		if (PpcUi_Button(ctx, 602, 559, 108, 29, "SPACE", PPC_COL_BORDER_HI) != 0U)
			PpcAppLinux_InjectKey(' ');
		if (PpcUi_Button(ctx, 714, 559, 68, 29, "BS", PPC_COL_ORANGE) != 0U)
			PpcAppLinux_InjectKey(0x7FU);
		if (PpcUi_Button(ctx, 786, 559, 72, 29, "TAB", PPC_COL_CYAN) != 0U)
			PpcAppLinux_InjectKey('\t');
		if (PpcUi_Button(ctx, 862, 559, 138, 29, "ENTER", PPC_COL_GREEN) != 0U)
			PpcAppLinux_InjectKey('\n');

		s_term_dirty = 1U;
	}

	if (s_term_dirty != 0U)
	{
		draw_term_cells(ctx->fb);
		PpcHalDisp_AddDirtyRect(TERM_X, TERM_Y, TERM_COLS * TERM_CELL_W, TERM_ROWS * TERM_CELL_H);
		s_term_dirty = 0U;
	}

	if ((full_redraw != 0U) || (s_last_tel_ms == 0UL) || ((now_ms - s_last_tel_ms) >= 250UL))
	{
		s_last_tel_ms = now_ms;
		PpcUi_FillRect(ctx, 804, 356, 200, 82, PPC_COL_SURFACE);
		if ((s_state >= LSTATE_LINK) && (s_state <= LSTATE_CLOSE))
		{
			st_txt = "LOAD"; st_col = PPC_COL_YELLOW;
		}
		else if (s_state == LSTATE_RUN)
		{
			st_txt = "RUN"; st_col = PPC_COL_GREEN;
		}
		else if (s_state == LSTATE_WFI)
		{
			st_txt = "WFI"; st_col = PPC_COL_CYAN;
		}
		else if (s_state == LSTATE_ERR)
		{
			st_txt = "ERR"; st_col = PPC_COL_RED;
		}
		else
		{
			st_txt = "HALT"; st_col = PPC_COL_MUTED;
		}
		draw_kv_small(ctx, 808, 358, 192, "STATE", st_txt, st_col);
		snprintf(buf, sizeof(buf), "%.2f", s_mips);
		draw_kv_small(ctx, 808, 378, 192, "MIPS", buf, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%lu M", (unsigned long)(s_total_cycles / 1000000ULL));
		draw_kv_small(ctx, 808, 398, 192, "CYCLES", buf, PPC_COL_ORANGE);
		draw_kv_small(ctx, 808, 418, 192, "RAM", "20 MB", PPC_COL_TEXT);
		PpcHalDisp_AddDirtyRect(804, 356, 200, 82);
	}
}

void PpcAppLinux_PublishTelemetry(void)
{
	gPpcUi.LinuxState = s_state;
	gPpcUi.LinuxMips = s_mips;
	gPpcUi.LinuxCyclesM = (unsigned long)(s_total_cycles / 1000000ULL);
	gPpcUi.LinuxRxLines = s_rx_lines;
}

void PpcAppLinux_Exit(void)
{
	if (s_ram_image != 0)
	{
		free(s_ram_image);
		s_ram_image = 0;
	}
	s_core = 0;
	s_state = LSTATE_IDLE;
}
