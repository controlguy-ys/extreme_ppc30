/*
 * PpcAppDos.c — x86 PC XT emulator (FreeDOS + CGA/Hercules graphics) for 4PPC30
 *
 * Adapted from 8086tiny: a tiny, highly functional, highly portable PC emulator/VM
 * Copyright 2013-14, Adrian Cable (adrian.cable@gmail.com) - http://www.megalith.co.uk/8086tiny
 * Revision 1.25 — MIT License
 *
 * Ported to B&R Automation Runtime (ARMv7 Cortex-A8 + x86 ARsim):
 * - Explicit `signed char` on all signed byte casts (ARM EABI `char` is unsigned)
 * - In-RAM async FileIO disk backend (USER/Dos/bios, USER/Dos/fd.img, optional USER/Dos/hd.img)
 * - Synthetic RTC derived from clock_ms() (no <sys/timeb.h> or localtime dependency)
 * - Dual-mode direct framebuffer rendering: 80x25 ANSI/CGA text, CGA 320x200 2x, Hercules 720x348
 * - 64-entry keyboard queue supporting both console ASCII and SDL make/break scancodes
 */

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
#include "PpcAppDos.h"

/* Emulator system constants */
#define IO_PORT_COUNT 0x10000UL
#define RAM_SIZE      0x10FFF0UL
#define RAM_ALLOC_SZ  (RAM_SIZE + 16UL)
#define REGS_BASE     0xF0000UL

#define DOS_BIOS_MAX  65024UL
#define DOS_FD_MAX    2949120UL
#define DOS_HD_MAX    8388608UL
#define DOS_CHUNK_SZ  65536UL

#define KEYBOARD_TIMER_UPDATE_DELAY 12000U
#define DOS_KEY_Q_MASK 63U

/* 16-bit register decodes */
#define REG_AX 0
#define REG_CX 1
#define REG_DX 2
#define REG_BX 3
#define REG_SP 4
#define REG_BP 5
#define REG_SI 6
#define REG_DI 7
#define REG_ES 8
#define REG_CS 9
#define REG_SS 10
#define REG_DS 11
#define REG_ZERO 12
#define REG_SCRATCH 13

/* 8-bit register decodes */
#define REG_AL 0
#define REG_AH 1
#define REG_CL 2
#define REG_CH 3
#define REG_DL 4
#define REG_DH 5
#define REG_BL 6
#define REG_BH 7

/* FLAGS register decodes */
#define FLAG_CF 40
#define FLAG_PF 41
#define FLAG_AF 42
#define FLAG_ZF 43
#define FLAG_SF 44
#define FLAG_TF 45
#define FLAG_IF 46
#define FLAG_DF 47
#define FLAG_OF 48

/* Lookup tables in BIOS binary */
#define TABLE_XLAT_OPCODE     8
#define TABLE_XLAT_SUBFUNCTION 9
#define TABLE_STD_FLAGS       10
#define TABLE_PARITY_FLAG     11
#define TABLE_BASE_INST_SIZE  12
#define TABLE_I_W_SIZE        13
#define TABLE_I_MOD_SIZE      14
#define TABLE_COND_JUMP_DECODE_A 15
#define TABLE_COND_JUMP_DECODE_B 16
#define TABLE_COND_JUMP_DECODE_C 17
#define TABLE_COND_JUMP_DECODE_D 18
#define TABLE_FLAGS_BITFIELDS 19

/* Bitfields for TABLE_STD_FLAGS */
#define FLAGS_UPDATE_SZP      1
#define FLAGS_UPDATE_AO_ARITH 2
#define FLAGS_UPDATE_OC_LOGIC 4

/* Text CRT geometry (80x25 inside (40, 94, 720, 350)) */
enum
{
	DOS_TXT_COLS = 80,
	DOS_TXT_ROWS = 25,
	DOS_TXT_X = 40,
	DOS_TXT_Y = 95,
	DOS_TXT_CW = 9,
	DOS_TXT_CH = 14,

	DOS_GFX_TEXT = 0U,
	DOS_GFX_CGA  = 1U,
	DOS_GFX_HERC = 2U,

	DSTATE_IDLE       = 0U,
	DSTATE_LINK       = 1U,
	DSTATE_OPEN_BIOS  = 2U,
	DSTATE_READ_BIOS  = 3U,
	DSTATE_CLOSE_BIOS = 4U,
	DSTATE_OPEN_FD    = 5U,
	DSTATE_READ_FD    = 6U,
	DSTATE_CLOSE_FD   = 7U,
	DSTATE_OPEN_HD    = 8U,
	DSTATE_READ_HD    = 9U,
	DSTATE_CLOSE_HD   = 10U,
	DSTATE_RUN        = 11U,
	DSTATE_HALT       = 12U,
	DSTATE_ERR        = 255U
};

/* Core emulator state (static to keep stack usage tiny) */
static unsigned char *s_mem = 0;
static unsigned char *s_io_ports = 0;
static unsigned char *s_bios_buf = 0;
static unsigned long s_bios_len = 0UL;
static unsigned char *s_fd_buf = 0;
static unsigned long s_fd_len = 0UL;
static unsigned char *s_hd_buf = 0;
static unsigned long s_hd_len = 0UL;

static unsigned char *s_opcode_stream = 0;
static unsigned char *s_regs8 = 0;
static unsigned short *s_regs16 = 0;
static unsigned char s_i_rm, s_i_w, s_i_reg, s_i_mod, s_i_mod_size, s_i_d, s_i_reg4bit;
static unsigned char s_raw_opcode_id, s_xlat_opcode_id, s_extra, s_rep_mode;
static unsigned char s_seg_override_en, s_rep_override_en, s_trap_flag, s_int8_asap;
static unsigned char s_scratch_uchar, s_io_hi_lo, s_spkr_en;
static unsigned char s_bios_table_lookup[20][256];
static unsigned short s_reg_ip, s_seg_override;
static unsigned int s_op_source, s_op_dest, s_rm_addr, s_op_to_addr, s_op_from_addr;
static unsigned int s_i_data0, s_i_data1, s_i_data2, s_scratch_uint, s_scratch2_uint;
static unsigned int s_inst_counter, s_set_flags_type, s_gfx_x, s_gfx_y;
static unsigned short s_push_tmp = 0U;
static int s_op_result, s_scratch_int;

/* Display / keyboard / telemetry state */
static unsigned char s_gfx_mode = DOS_GFX_TEXT;
static unsigned char s_cga_pal_set = 0U;
static unsigned char s_layout_changed = 0U;
static unsigned char s_term_dirty = 1U;
static unsigned char s_cursor_visible = 1U;
static unsigned char s_cursor_on = 1U;
static unsigned long s_last_blink_ms = 0UL;
static unsigned long s_last_tel_ms = 0UL;
static unsigned long s_last_kips_ms = 0UL;
static unsigned long s_kips_insts = 0UL;
static float s_kips = 0.0f;

static char s_term_ch[DOS_TXT_ROWS][DOS_TXT_COLS];
static unsigned char s_term_attr[DOS_TXT_ROWS][DOS_TXT_COLS]; /* low nibble=fg (0..15), high nibble=bg (0..7) */
static int s_cur_row = 0;
static int s_cur_col = 0;
static unsigned char s_cur_fg_idx = 7U;
static unsigned char s_cur_bg_idx = 0U;
static unsigned char s_cur_bold = 0U;
static unsigned char s_esc_state = 0U;
static int s_csi_params[4];
static int s_csi_count = 0;
static int s_csi_cur = 0;
static unsigned char s_csi_priv = 0U;

/* 64-entry key queue: <0x100 = console ASCII, >=0x400 = SDL make/break code */
static volatile unsigned short s_key_q[64];
static volatile unsigned int s_key_head = 0U;
static volatile unsigned int s_key_tail = 0U;
static unsigned char s_pad_held_mask = 0U; /* bit0=L,1=U,2=D,3=R,4=SPACE,5=ALT */

/* Async FileIO preloader state */
static const char s_dev_name[] = "DOSDATA";
static const char s_dev_param[] = "/DEVICE=USER_PATH";
static DevLink_typ s_fb_link;
static FileOpen_typ s_fb_open;
static FileRead_typ s_fb_read;
static FileClose_typ s_fb_close;
static unsigned long s_open_ident = 0UL;
static unsigned long s_file_len = 0UL;
static unsigned long s_file_off = 0UL;
static unsigned long s_file_chunk = 0UL;
static unsigned short s_state = DSTATE_IDLE;
static unsigned char s_boot_started = 0U;
static char s_err_msg[64];

/* Standard CGA 16-color RGBI palette (ARGB 0xFFRRGGBB) */
static const unsigned long s_cga_pal16[16] =
{
	0xFF0A0E12UL, /* 0 black (subtle CRT tint) */
	0xFF0000AAUL, /* 1 blue */
	0xFF00AA00UL, /* 2 green */
	0xFF00AAAAUL, /* 3 cyan */
	0xFFAA0000UL, /* 4 red */
	0xFFAA00AAUL, /* 5 magenta */
	0xFFAA5500UL, /* 6 brown */
	0xFFCED6E0UL, /* 7 light gray */
	0xFF555E68UL, /* 8 dark gray */
	0xFF5555FFUL, /* 9 light blue */
	0xFF55FF55UL, /* 10 light green */
	0xFF55FFFFUL, /* 11 light cyan */
	0xFFFF5555UL, /* 12 light red */
	0xFFFF55FFUL, /* 13 light magenta */
	0xFFFFFF55UL, /* 14 yellow */
	0xFFFFFFFFUL  /* 15 white */
};

/* Alignment-safe memcpy helpers */
static inline unsigned int rd_u32(const void *p)
{
	unsigned int v;
	memcpy(&v, p, 4);
	return v;
}

static inline void wr_u32(void *p, unsigned int v)
{
	memcpy(p, &v, 4);
}

static inline short rd_i16(const void *p)
{
	short v;
	memcpy(&v, p, 2);
	return v;
}

static inline void wr_i16(void *p, short v)
{
	memcpy(p, &v, 2);
}

/* Terminal helpers */
static unsigned char dos_attr_pack(void)
{
	unsigned char fg = (unsigned char)((s_cur_fg_idx & 7U) | (s_cur_bold ? 8U : 0U));
	unsigned char bg = (unsigned char)(s_cur_bg_idx & 7U);
	return (unsigned char)((bg << 4) | fg);
}

static void dos_term_scroll_up(void)
{
	int r, c;
	unsigned char attr = 0x07U;
	for (r = 0; r < (DOS_TXT_ROWS - 1); r++)
	{
		memcpy(s_term_ch[r], s_term_ch[r + 1], DOS_TXT_COLS);
		memcpy(s_term_attr[r], s_term_attr[r + 1], DOS_TXT_COLS);
	}
	for (c = 0; c < DOS_TXT_COLS; c++)
	{
		s_term_ch[DOS_TXT_ROWS - 1][c] = ' ';
		s_term_attr[DOS_TXT_ROWS - 1][c] = attr;
	}
}

static void dos_term_clear(void)
{
	int r, c;
	for (r = 0; r < DOS_TXT_ROWS; r++)
	{
		for (c = 0; c < DOS_TXT_COLS; c++)
		{
			s_term_ch[r][c] = ' ';
			s_term_attr[r][c] = 0x07U;
		}
	}
	s_cur_row = 0;
	s_cur_col = 0;
	s_cur_fg_idx = 7U;
	s_cur_bg_idx = 0U;
	s_cur_bold = 0U;
	s_esc_state = 0U;
	s_cursor_visible = 1U;
	s_term_dirty = 1U;
}

static unsigned char ansi_to_cga_idx(int code_0_7)
{
	/* ANSI: 0=blk,1=red,2=grn,3=yel,4=blu,5=mag,6=cyn,7=wht */
	static const unsigned char map[8] = { 0U, 4U, 2U, 6U, 1U, 5U, 3U, 7U };
	if ((code_0_7 < 0) || (code_0_7 > 7)) return 7U;
	return map[code_0_7];
}

static void dos_term_apply_sgr(int code)
{
	if (code == 0)
	{
		s_cur_fg_idx = 7U;
		s_cur_bg_idx = 0U;
		s_cur_bold = 0U;
	}
	else if (code == 1)
	{
		s_cur_bold = 1U;
	}
	else if ((code >= 30) && (code <= 37))
	{
		s_cur_fg_idx = ansi_to_cga_idx(code - 30);
	}
	else if ((code >= 40) && (code <= 47))
	{
		s_cur_bg_idx = ansi_to_cga_idx(code - 40);
	}
}

static char map_cp437(unsigned char ch)
{
	if ((ch >= 0x20U) && (ch <= 0x7EU)) return (char)ch;
	if ((ch == 0xB0U) || (ch == 0xB1U) || (ch == 0xB2U) || (ch == 0xDBU)) return '#';
	if ((ch == 0xB3U) || (ch == 0xBAU)) return '|';
	if ((ch == 0xC4U) || (ch == 0xCDU) || (ch == 0xDCU) || (ch == 0xDFU)) return '-';
	if ((ch >= 0xB4U) && (ch <= 0xDFU)) return '+';
	if (ch == 0xFAU) return '.';
	if (ch == 0xFEU) return '#';
	return ' ';
}

static void dos_term_putc(unsigned char ch)
{
	if (s_esc_state == 1U)
	{
		if (ch == '[')
		{
			s_esc_state = 2U;
			s_csi_count = 0;
			s_csi_cur = 0;
			s_csi_priv = 0U;
			memset(s_csi_params, 0, sizeof(s_csi_params));
		}
		else
		{
			s_esc_state = 0U;
		}
		return;
	}
	if (s_esc_state == 2U)
	{
		if ((ch == '?') || (ch == '>'))
		{
			s_csi_priv = 1U;
			return;
		}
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
		if (s_csi_count < 4) s_csi_params[s_csi_count++] = s_csi_cur;
		if (ch == 'm')
		{
			int i;
			for (i = 0; i < s_csi_count; i++) dos_term_apply_sgr(s_csi_params[i]);
		}
		else if ((ch == 'H') || (ch == 'f'))
		{
			int nr = (s_csi_params[0] > 0) ? (s_csi_params[0] - 1) : 0;
			int nc = ((s_csi_count > 1) && (s_csi_params[1] > 0)) ? (s_csi_params[1] - 1) : 0;
			if (nr >= DOS_TXT_ROWS) nr = DOS_TXT_ROWS - 1;
			if (nc >= DOS_TXT_COLS) nc = DOS_TXT_COLS - 1;
			s_cur_row = nr;
			s_cur_col = nc;
		}
		else if (ch == 'J')
		{
			if (s_csi_params[0] == 2)
			{
				dos_term_clear();
			}
			else if (s_csi_params[0] == 0)
			{
				int r, c;
				for (c = s_cur_col; c < DOS_TXT_COLS; c++)
				{
					s_term_ch[s_cur_row][c] = ' ';
					s_term_attr[s_cur_row][c] = 0x07U;
				}
				for (r = s_cur_row + 1; r < DOS_TXT_ROWS; r++)
				{
					memset(s_term_ch[r], ' ', DOS_TXT_COLS);
					memset(s_term_attr[r], 0x07U, DOS_TXT_COLS);
				}
			}
		}
		else if (ch == 'K')
		{
			int c;
			for (c = s_cur_col; c < DOS_TXT_COLS; c++)
			{
				s_term_ch[s_cur_row][c] = ' ';
				s_term_attr[s_cur_row][c] = 0x07U;
			}
		}
		else if ((ch == 'l') && (s_csi_priv != 0U) && (s_csi_params[0] == 25))
		{
			s_cursor_visible = 0U;
		}
		else if ((ch == 'h') && (s_csi_priv != 0U) && (s_csi_params[0] == 25))
		{
			s_cursor_visible = 1U;
		}
		s_esc_state = 0U;
		s_term_dirty = 1U;
		return;
	}

	if (ch == 0x1BU) { s_esc_state = 1U; return; }
	if (ch == '\r') { s_cur_col = 0; s_term_dirty = 1U; return; }
	if (ch == '\n')
	{
		s_cur_row++;
		if (s_cur_row >= DOS_TXT_ROWS)
		{
			s_cur_row = DOS_TXT_ROWS - 1;
			dos_term_scroll_up();
		}
		s_term_dirty = 1U;
		return;
	}
	if ((ch == '\b') || (ch == 0x7FU))
	{
		if (s_cur_col > 0)
		{
			s_cur_col--;
		}
		s_term_dirty = 1U;
		return;
	}
	if (ch == '\t')
	{
		int next = (s_cur_col + 8) & ~7;
		if (next >= DOS_TXT_COLS) next = DOS_TXT_COLS - 1;
		s_cur_col = next;
		s_term_dirty = 1U;
		return;
	}
	if (ch == 0x07U) return;

	if (ch >= 0x20U)
	{
		s_term_ch[s_cur_row][s_cur_col] = map_cp437(ch);
		s_term_attr[s_cur_row][s_cur_col] = dos_attr_pack();
		s_cur_col++;
		if (s_cur_col >= DOS_TXT_COLS)
		{
			s_cur_col = 0;
			s_cur_row++;
			if (s_cur_row >= DOS_TXT_ROWS)
			{
				s_cur_row = DOS_TXT_ROWS - 1;
				dos_term_scroll_up();
			}
		}
		s_term_dirty = 1U;
	}
}

static void dos_term_puts(const char *s)
{
	if (s == 0) return;
	while (*s != '\0') dos_term_putc((unsigned char)*s++);
}

/* Keyboard queue helpers */
static void dos_key_push(unsigned short ev)
{
	unsigned int next = (s_key_head + 1U) & DOS_KEY_Q_MASK;
	if (next != s_key_tail)
	{
		s_key_q[s_key_head] = ev;
		s_key_head = next;
	}
}

static void dos_enqueue_sdl_ev(unsigned short sym, unsigned char is_up)
{
	unsigned short ev = (unsigned short)(0x0400U | (is_up ? 0x4000U : 0U) | (sym & 0x01FFU));
	if (sym >= 0x0500U)
	{
		ev = (unsigned short)(sym | (is_up ? 0x4000U : 0U));
	}
	dos_key_push(ev);
}

static void dos_enqueue_sdl_tap(unsigned short sym)
{
	dos_enqueue_sdl_ev(sym, 0U);
	dos_enqueue_sdl_ev(sym, 1U);
}

/* 8086tiny macros mapped to static state (explicit signed char for ARMv7!) */
#define mem               s_mem
#define io_ports          s_io_ports
#define opcode_stream     s_opcode_stream
#define regs8             s_regs8
#define regs16            s_regs16
#define i_rm              s_i_rm
#define i_w               s_i_w
#define i_reg             s_i_reg
#define i_mod             s_i_mod
#define i_mod_size        s_i_mod_size
#define i_d               s_i_d
#define i_reg4bit         s_i_reg4bit
#define raw_opcode_id     s_raw_opcode_id
#define xlat_opcode_id    s_xlat_opcode_id
#define extra             s_extra
#define rep_mode          s_rep_mode
#define seg_override_en   s_seg_override_en
#define rep_override_en   s_rep_override_en
#define trap_flag         s_trap_flag
#define int8_asap         s_int8_asap
#define scratch_uchar     s_scratch_uchar
#define io_hi_lo          s_io_hi_lo
#define spkr_en           s_spkr_en
#define bios_table_lookup s_bios_table_lookup
#define reg_ip            s_reg_ip
#define seg_override      s_seg_override
#define op_source         s_op_source
#define op_dest           s_op_dest
#define rm_addr           s_rm_addr
#define op_to_addr        s_op_to_addr
#define op_from_addr      s_op_from_addr
#define i_data0           s_i_data0
#define i_data1           s_i_data1
#define i_data2           s_i_data2
#define scratch_uint      s_scratch_uint
#define scratch2_uint     s_scratch2_uint
#define inst_counter      s_inst_counter
#define set_flags_type    s_set_flags_type
#define GRAPHICS_X        s_gfx_x
#define GRAPHICS_Y        s_gfx_y
#define op_result         s_op_result
#define scratch_int       s_scratch_int

#define DECODE_RM_REG scratch2_uint = 4U * !i_mod, \
	op_to_addr = rm_addr = i_mod < 3 ? SEGREG(seg_override_en ? seg_override : bios_table_lookup[scratch2_uint + 3][i_rm], bios_table_lookup[scratch2_uint][i_rm], regs16[bios_table_lookup[scratch2_uint + 1][i_rm]] + bios_table_lookup[scratch2_uint + 2][i_rm] * i_data1+) : GET_REG_ADDR(i_rm), \
	op_from_addr = GET_REG_ADDR(i_reg), \
	i_d && (scratch_uint = op_from_addr, op_from_addr = rm_addr, op_to_addr = scratch_uint)

#define GET_REG_ADDR(reg_id) (REGS_BASE + (i_w ? 2U * (reg_id) : ((2U * (reg_id) + (reg_id) / 4U) & 7U)))
#define TOP_BIT (8U * (i_w + 1U))

#define OPCODE ;break; case
#define OPCODE_CHAIN ; case

#define CAST(a) *(a *)&

#define MUL_MACRO(op_data_type, out_regs) (set_opcode(0x10), \
	out_regs[i_w + 1] = (op_result = (CAST(op_data_type)mem[rm_addr]) * (op_data_type)(*out_regs)) >> 16, \
	regs16[REG_AX] = (unsigned short)op_result, \
	set_OF(set_CF(op_result - (op_data_type)op_result)))

#define DIV_MACRO(out_data_type, in_data_type, out_regs) \
	((scratch_int = (CAST(out_data_type)mem[rm_addr])) && \
	 !(scratch2_uint = (unsigned int)(((in_data_type)(scratch_uint = ((unsigned int)out_regs[i_w + 1] << 16) + regs16[REG_AX])) / scratch_int), \
	   (int)scratch2_uint - (out_data_type)scratch2_uint) \
	 ? (out_regs[i_w + 1] = (unsigned short)(scratch_uint - (unsigned int)(scratch_int * (*out_regs = (out_data_type)scratch2_uint)))) \
	 : pc_interrupt(0))

#define DAA_DAS(op1, op2, mask, min) do { \
	op_result = regs8[REG_AL]; \
	if (set_AF((((scratch2_uint = regs8[REG_AL]) & 0x0FU) > 9U) || regs8[FLAG_AF])) { \
		op_result = (regs8[REG_AL] op1 6); \
		set_CF(regs8[FLAG_CF] || (regs8[REG_AL] op2 scratch2_uint)); \
	} \
	if (set_CF((((((mask) & 1) ? scratch2_uint : regs8[REG_AL]) & (mask)) > (min)) || regs8[FLAG_CF])) { \
		op_result = (regs8[REG_AL] op1 0x60); \
	} \
} while (0)

#define ADC_SBB_MACRO(a) OP(a##= regs8[FLAG_CF] +), \
	set_CF((regs8[FLAG_CF] && ((unsigned int)op_result == op_dest)) || ((a op_result) < (a (int)op_dest))), \
	set_AF_OF_arith()

#define R_M_OP(dest, op, src) (i_w ? (op_dest = CAST(unsigned short)(dest), op_result = (int)(CAST(unsigned short)(dest) op (op_source = CAST(unsigned short)(src)))) \
	: (op_dest = (dest), op_result = (int)((dest) op (op_source = CAST(unsigned char)(src)))))
#define MEM_OP(dest, op, src) R_M_OP(mem[dest], op, mem[src])
#define OP(op) MEM_OP(op_to_addr, op, op_from_addr)

#define INDEX_INC(reg_id) (regs16[reg_id] = (unsigned short)(regs16[reg_id] - (2 * regs8[FLAG_DF] - 1) * (i_w + 1)))

#define R_M_PUSH(a) (i_w = 1, R_M_OP(mem[SEGREG(REG_SS, REG_SP, --)], =, (a)))
#define R_M_PUSH_VAL(v) (i_w = 1, s_push_tmp = (unsigned short)(v), R_M_OP(mem[SEGREG(REG_SS, REG_SP, --)], =, s_push_tmp))
#define R_M_POP(a)  (i_w = 1, regs16[REG_SP] = (unsigned short)(regs16[REG_SP] + 2U), R_M_OP((a), =, mem[SEGREG(REG_SS, REG_SP, -2+)]))

#define SEGREG(reg_seg, reg_ofs, op) (16U * regs16[reg_seg] + (unsigned short)(op regs16[reg_ofs]))
#define SIGN_OF(a) (1U & ((unsigned int)(i_w ? (int)(CAST(short)(a)) : (int)(a)) >> (TOP_BIT - 1U)))
#define SIGN_OF_VAL(v) (1U & ((unsigned int)(i_w ? (int)(short)(v) : (int)(v)) >> (TOP_BIT - 1U)))

static signed char set_CF(int new_CF)
{
	return (signed char)(regs8[FLAG_CF] = (unsigned char)(!!new_CF));
}

static signed char set_AF(int new_AF)
{
	return (signed char)(regs8[FLAG_AF] = (unsigned char)(!!new_AF));
}

static signed char set_OF(int new_OF)
{
	return (signed char)(regs8[FLAG_OF] = (unsigned char)(!!new_OF));
}

static signed char set_AF_OF_arith(void)
{
	set_AF((int)((op_source ^= op_dest ^ (unsigned int)op_result) & 0x10U));
	if ((unsigned int)op_result == op_dest)
		return set_OF(0);
	else
		return set_OF((int)(1U & (regs8[FLAG_CF] ^ (op_source >> (TOP_BIT - 1U)))));
}

static void make_flags(void)
{
	int i;
	scratch_uint = 0xF002U;
	for (i = 9; i--;)
		scratch_uint += (unsigned int)regs8[FLAG_CF + i] << bios_table_lookup[TABLE_FLAGS_BITFIELDS][i];
}

static void set_flags(int new_flags)
{
	int i;
	for (i = 9; i--;)
		regs8[FLAG_CF + i] = (unsigned char)(!!((1 << bios_table_lookup[TABLE_FLAGS_BITFIELDS][i]) & new_flags));
}

static void set_opcode(unsigned char opcode)
{
	xlat_opcode_id = bios_table_lookup[TABLE_XLAT_OPCODE][raw_opcode_id = opcode];
	extra = bios_table_lookup[TABLE_XLAT_SUBFUNCTION][opcode];
	i_mod_size = bios_table_lookup[TABLE_I_MOD_SIZE][opcode];
	set_flags_type = bios_table_lookup[TABLE_STD_FLAGS][opcode];
}

static signed char pc_interrupt(unsigned char interrupt_num)
{
	set_opcode(0xCD);
	make_flags();
	R_M_PUSH(scratch_uint);
	R_M_PUSH(regs16[REG_CS]);
	R_M_PUSH(reg_ip);
	MEM_OP(REGS_BASE + 2U * REG_CS, =, 4U * interrupt_num + 2U);
	R_M_OP(reg_ip, =, mem[4U * interrupt_num]);
	return (signed char)(regs8[FLAG_TF] = regs8[FLAG_IF] = 0U);
}

static int AAA_AAS(signed char which_operation)
{
	regs16[REG_AX] = (unsigned short)(regs16[REG_AX] + 262 * (int)which_operation * set_AF(set_CF((((regs8[REG_AL] & 0x0FU) > 9U) || regs8[FLAG_AF]))));
	regs8[REG_AL] &= 0x0FU;
	return regs16[REG_AX];
}

static void dos_handle_rtc(unsigned int gaddr)
{
	unsigned long now_ms = (unsigned long)clock_ms();
	unsigned long secs = now_ms / 1000UL;
	int tm_fields[9];
	unsigned short ms = (unsigned short)(now_ms % 1000UL);

	if ((gaddr + 38UL) > RAM_SIZE) return;
	tm_fields[0] = (int)(secs % 60UL);               /* tm_sec */
	tm_fields[1] = (int)((secs / 60UL) % 60UL);      /* tm_min */
	tm_fields[2] = (int)((12UL + secs / 3600UL) % 24UL); /* tm_hour */
	tm_fields[3] = (int)(1UL + ((secs / 86400UL) % 28UL)); /* tm_mday */
	tm_fields[4] = 0;                                /* tm_mon (Jan) */
	tm_fields[5] = 126;                              /* tm_year (2026 - 1900) */
	tm_fields[6] = (int)((4UL + secs / 86400UL) % 7UL); /* tm_wday (Thu) */
	tm_fields[7] = (int)((secs / 86400UL) % 365UL);  /* tm_yday */
	tm_fields[8] = 0;                                /* tm_isdst */
	memcpy(mem + gaddr, tm_fields, 36);
	wr_i16(mem + gaddr + 36, (short)ms);
}

static void dos_handle_disk(int is_write)
{
	unsigned char dl = regs8[REG_DL];
	unsigned char *buf = 0;
	unsigned long buf_len = 0UL;
	unsigned int sector;
	uint64_t off;
	unsigned int len;
	unsigned int gaddr;
	unsigned long actual;

	if (dl == 0U) { buf = s_hd_buf; buf_len = s_hd_len; }
	else if (dl == 1U) { buf = s_fd_buf; buf_len = s_fd_len; }
	else if (dl == 2U) { buf = s_bios_buf; buf_len = s_bios_len; }

	if ((buf == 0) || (buf_len == 0UL) || (is_write && (dl == 2U)))
	{
		regs8[REG_AL] = 0U;
		return;
	}
	sector = rd_u32(&regs16[REG_BP]);
	off = ((uint64_t)sector) << 9;
	len = (unsigned int)regs16[REG_AX];
	gaddr = SEGREG(REG_ES, REG_BX,);
	if ((off > (uint64_t)buf_len) || (gaddr > RAM_SIZE))
	{
		regs8[REG_AL] = 0U;
		return;
	}
	actual = (unsigned long)len;
	if ((uint64_t)actual > ((uint64_t)buf_len - off)) actual = (unsigned long)((uint64_t)buf_len - off);
	if (actual > (RAM_SIZE - gaddr)) actual = RAM_SIZE - gaddr;
	if (actual > 0UL)
	{
		if (is_write)
			memcpy(buf + (unsigned long)off, mem + gaddr, actual);
		else
			memcpy(mem + gaddr, buf + (unsigned long)off, actual);
	}
	regs8[REG_AL] = (unsigned char)actual;
}

static void dos_deliver_one_key(void)
{
	unsigned int t = s_key_tail;
	unsigned short ev;
	if (s_key_head == t) return;
	ev = s_key_q[t];
	s_key_tail = (t + 1U) & DOS_KEY_Q_MASK;

	if (ev < 0x0100U)
	{
		mem[0x4A6] = (unsigned char)(ev & 0xFFU);
		mem[0x4A7] = 0U;
		int8_asap = (unsigned char)((mem[0x4A6] == 0x1BU) ? 1U : 0U);
	}
	else
	{
		wr_i16(mem + 0x4A6, (short)ev);
	}
	(void)pc_interrupt(7U);
}

static void dos_exec_batch(unsigned int count)
{
	unsigned int n;
	for (n = 0U; n < count; n++)
	{
		opcode_stream = mem + 16U * regs16[REG_CS] + reg_ip;
		if (opcode_stream == mem)
		{
			s_state = DSTATE_HALT;
			dos_term_puts("\r\n[PPC30-8086] Guest halted.\r\n");
			return;
		}

		set_opcode(*opcode_stream);

		i_w = (unsigned char)((i_reg4bit = raw_opcode_id & 7U) & 1U);
		i_d = (unsigned char)((i_reg4bit / 2U) & 1U);

		i_data0 = (unsigned int)(int)rd_i16(opcode_stream + 1);
		i_data1 = (unsigned int)(int)rd_i16(opcode_stream + 2);
		i_data2 = (unsigned int)(int)rd_i16(opcode_stream + 3);

		if (seg_override_en) seg_override_en--;
		if (rep_override_en) rep_override_en--;

		if (i_mod_size)
		{
			i_mod = (unsigned char)((i_data0 & 0xFFU) >> 6);
			i_rm = (unsigned char)(i_data0 & 7U);
			i_reg = (unsigned char)((i_data0 / 8U) & 7U);

			if ((!i_mod && (i_rm == 6U)) || (i_mod == 2U))
				i_data2 = (unsigned int)(int)rd_i16(opcode_stream + 4);
			else if (i_mod != 1U)
				i_data2 = i_data1;
			else
				i_data1 = (unsigned int)(int)(signed char)i_data1;

			DECODE_RM_REG;
		}

		switch (xlat_opcode_id)
		{
			OPCODE_CHAIN 0: /* Conditional jump */
				scratch_uchar = (unsigned char)((raw_opcode_id / 2U) & 7U);
				reg_ip = (unsigned short)(reg_ip + (int)(signed char)i_data0 *
					(i_w ^ (regs8[bios_table_lookup[TABLE_COND_JUMP_DECODE_A][scratch_uchar]] ||
					regs8[bios_table_lookup[TABLE_COND_JUMP_DECODE_B][scratch_uchar]] ||
					(regs8[bios_table_lookup[TABLE_COND_JUMP_DECODE_C][scratch_uchar]] ^
					 regs8[bios_table_lookup[TABLE_COND_JUMP_DECODE_D][scratch_uchar]]))));
			OPCODE 1: /* MOV reg, imm */
				i_w = (unsigned char)(!!(raw_opcode_id & 8U));
				R_M_OP(mem[GET_REG_ADDR(i_reg4bit)], =, i_data0);
			OPCODE 3: /* PUSH regs16 */
				R_M_PUSH(regs16[i_reg4bit]);
			OPCODE 4: /* POP regs16 */
				R_M_POP(regs16[i_reg4bit]);
			OPCODE 2: /* INC|DEC regs16 */
				i_w = 1U;
				i_d = 0U;
				i_reg = i_reg4bit;
				DECODE_RM_REG;
				i_reg = extra;
			OPCODE_CHAIN 5: /* INC|DEC|JMP|CALL|PUSH */
				if (i_reg < 2U)
				{
					MEM_OP(op_from_addr, += 1 - 2 * i_reg +, REGS_BASE + 2U * REG_ZERO);
					op_source = 1U;
					set_AF_OF_arith();
					set_OF((op_dest + 1U - i_reg) == (1U << (TOP_BIT - 1U)));
					if (xlat_opcode_id == 5U) set_opcode(0x10);
				}
				else if (i_reg != 6U)
				{
					if (i_reg == 3U) R_M_PUSH(regs16[REG_CS]);
					if (i_reg & 2U) R_M_PUSH_VAL(reg_ip + 2U + i_mod * (i_mod != 3U) + 2U * (!i_mod && (i_rm == 6U)));
					if (i_reg & 1U) regs16[REG_CS] = (unsigned short)rd_i16(mem + op_from_addr + 2U);
					R_M_OP(reg_ip, =, mem[op_from_addr]);
					set_opcode(0x9A);
				}
				else
				{
					R_M_PUSH(mem[rm_addr]);
				}
			OPCODE 6: /* TEST / NOT / NEG / MUL / IMUL / DIV / IDIV */
				op_to_addr = op_from_addr;
				switch (i_reg)
				{
					OPCODE_CHAIN 0:
						set_opcode(0x20);
						reg_ip = (unsigned short)(reg_ip + i_w + 1U);
						R_M_OP(mem[op_to_addr], &, i_data2);
					OPCODE 2:
						OP(=~);
					OPCODE 3:
						OP(=-);
						op_dest = 0U;
						set_opcode(0x28);
						set_CF((unsigned int)op_result > op_dest);
					OPCODE 4:
						if (i_w) MUL_MACRO(unsigned short, regs16); else MUL_MACRO(unsigned char, regs8);
					OPCODE 5:
						if (i_w) MUL_MACRO(short, regs16); else MUL_MACRO(signed char, regs8);
					OPCODE 6:
						if (i_w) DIV_MACRO(unsigned short, unsigned int, regs16); else DIV_MACRO(unsigned char, unsigned short, regs8);
					OPCODE 7:
						if (i_w) DIV_MACRO(short, int, regs16); else DIV_MACRO(signed char, short, regs8);
				}
			OPCODE 7: /* ALU AL/AX, immed */
				rm_addr = REGS_BASE;
				i_data2 = i_data0;
				i_mod = 3U;
				i_reg = extra;
				reg_ip--;
			OPCODE_CHAIN 8: /* ALU reg, immed */
				op_to_addr = rm_addr;
				i_d = (unsigned char)(i_d | !i_w);
				regs16[REG_SCRATCH] = (unsigned short)(i_d ? (int)(signed char)i_data2 : (int)i_data2);
				op_from_addr = REGS_BASE + 2U * REG_SCRATCH;
				reg_ip = (unsigned short)(reg_ip + (!i_d) + 1U);
				set_opcode((unsigned char)(0x08U * (extra = i_reg)));
			OPCODE_CHAIN 9: /* ALU/MOV reg, r/m */
				switch (extra)
				{
					OPCODE_CHAIN 0:
						OP(+=);
						set_CF((unsigned int)op_result < op_dest);
					OPCODE 1:
						OP(|=);
					OPCODE 2:
						ADC_SBB_MACRO(+);
					OPCODE 3:
						ADC_SBB_MACRO(-);
					OPCODE 4:
						OP(&=);
					OPCODE 5:
						OP(-=);
						set_CF((unsigned int)op_result > op_dest);
					OPCODE 6:
						OP(^=);
					OPCODE 7:
						OP(-);
						set_CF((unsigned int)op_result > op_dest);
					OPCODE 8:
						OP(=);
				}
			OPCODE 10: /* MOV sreg, r/m | POP r/m | LEA reg, r/m */
				if (!i_w)
				{
					i_w = 1U;
					i_reg = (unsigned char)(i_reg + 8U);
					DECODE_RM_REG;
					OP(=);
				}
				else if (!i_d)
				{
					seg_override_en = 1U;
					seg_override = REG_ZERO;
					DECODE_RM_REG;
					R_M_OP(mem[op_from_addr], =, rm_addr);
				}
				else
				{
					R_M_POP(mem[rm_addr]);
				}
			OPCODE 11: /* MOV AL/AX, [loc] */
				i_mod = 0U;
				i_reg = 0U;
				i_rm = 6U;
				i_data1 = i_data0;
				DECODE_RM_REG;
				MEM_OP(op_from_addr, =, op_to_addr);
			OPCODE 12: /* Shifts & rotates */
				scratch2_uint = SIGN_OF(mem[rm_addr]);
				if (extra)
				{
					reg_ip++;
					scratch_uint = (unsigned int)(int)(signed char)i_data1;
				}
				else
				{
					scratch_uint = i_d ? (31U & regs8[REG_CL]) : 1U;
				}
				if (scratch_uint)
				{
					if (i_reg < 4U)
					{
						scratch_uint %= (unsigned int)(i_reg / 2U) + TOP_BIT;
						R_M_OP(scratch2_uint, =, mem[rm_addr]);
					}
					if (i_reg & 1U)
						R_M_OP(mem[rm_addr], >>=, scratch_uint);
					else
						R_M_OP(mem[rm_addr], <<=, scratch_uint);
					if (i_reg > 3U)
						set_opcode(0x10);
					if (i_reg > 4U)
						set_CF((int)((op_dest >> (scratch_uint - 1U)) & 1U));
					switch (i_reg)
					{
						OPCODE_CHAIN 0: /* ROL */
							s_push_tmp = (unsigned short)(scratch2_uint >> (TOP_BIT - scratch_uint));
							R_M_OP(mem[rm_addr], +=, s_push_tmp);
							set_OF((int)(SIGN_OF(op_result) ^ (unsigned int)set_CF(op_result & 1)));
						OPCODE 1: /* ROR */
							scratch2_uint &= (1U << scratch_uint) - 1U;
							s_push_tmp = (unsigned short)(scratch2_uint << (TOP_BIT - scratch_uint));
							R_M_OP(mem[rm_addr], +=, s_push_tmp);
							set_OF((int)(SIGN_OF_VAL(op_result * 2) ^ (unsigned int)set_CF((int)SIGN_OF(op_result))));
						OPCODE 2: /* RCL */
							s_push_tmp = (unsigned short)(((unsigned int)regs8[FLAG_CF] << (scratch_uint - 1U)) + (scratch2_uint >> (1U + TOP_BIT - scratch_uint)));
							R_M_OP(mem[rm_addr], +=, s_push_tmp);
							set_OF((int)(SIGN_OF(op_result) ^ (unsigned int)set_CF((int)(scratch2_uint & (1U << (TOP_BIT - scratch_uint))))));
						OPCODE 3: /* RCR */
							s_push_tmp = (unsigned short)(((unsigned int)regs8[FLAG_CF] << (TOP_BIT - scratch_uint)) + (scratch2_uint << (1U + TOP_BIT - scratch_uint)));
							R_M_OP(mem[rm_addr], +=, s_push_tmp);
							set_CF((int)(scratch2_uint & (1U << (scratch_uint - 1U))));
							set_OF((int)(SIGN_OF(op_result) ^ SIGN_OF_VAL(op_result * 2)));
						OPCODE 4: /* SHL */
							set_OF((int)(SIGN_OF(op_result) ^ (unsigned int)set_CF((int)SIGN_OF_VAL(op_dest << (scratch_uint - 1U)))));
						OPCODE 5: /* SHR */
							set_OF((int)SIGN_OF(op_dest));
						OPCODE 7: /* SAR */
							if (scratch_uint >= TOP_BIT) set_CF((int)scratch2_uint);
							set_OF(0);
							scratch2_uint *= ~(((1U << TOP_BIT) - 1U) >> scratch_uint);
							R_M_OP(mem[rm_addr], +=, scratch2_uint);
					}
				}
			OPCODE 13: /* LOOPxx | JCXZ */
				scratch_uint = (unsigned int)(!!--regs16[REG_CX]);
				switch (i_reg4bit)
				{
					OPCODE_CHAIN 0:
						scratch_uint &= !regs8[FLAG_ZF];
					OPCODE 1:
						scratch_uint &= regs8[FLAG_ZF];
					OPCODE 3:
						scratch_uint = (unsigned int)(!++regs16[REG_CX]);
				}
				reg_ip = (unsigned short)(reg_ip + (int)scratch_uint * (int)(signed char)i_data0);
			OPCODE 14: /* JMP | CALL short/near/far */
				reg_ip = (unsigned short)(reg_ip + 3U - i_d);
				if (!i_w)
				{
					if (i_d)
					{
						reg_ip = 0U;
						regs16[REG_CS] = (unsigned short)i_data2;
					}
					else
					{
						R_M_PUSH(reg_ip);
					}
				}
				reg_ip = (unsigned short)(reg_ip + ((i_d && i_w) ? (int)(signed char)i_data0 : (int)i_data0));
			OPCODE 15: /* TEST reg, r/m */
				MEM_OP(op_from_addr, &, op_to_addr);
			OPCODE 16: /* XCHG AX, regs16 */
				i_w = 1U;
				op_to_addr = REGS_BASE;
				op_from_addr = GET_REG_ADDR(i_reg4bit);
			OPCODE_CHAIN 24: /* NOP | XCHG reg, r/m */
				if (op_to_addr != op_from_addr)
				{
					OP(^=);
					MEM_OP(op_from_addr, ^=, op_to_addr);
					OP(^=);
				}
			OPCODE 17: /* MOVSx | STOSx | LODSx */
				scratch2_uint = seg_override_en ? seg_override : REG_DS;
				for (scratch_uint = rep_override_en ? regs16[REG_CX] : 1U; scratch_uint; scratch_uint--)
				{
					MEM_OP(extra < 2U ? SEGREG(REG_ES, REG_DI,) : REGS_BASE, =, (extra & 1U) ? REGS_BASE : SEGREG(scratch2_uint, REG_SI,));
					if (!(extra & 1U)) INDEX_INC(REG_SI);
					if (!(extra & 2U)) INDEX_INC(REG_DI);
				}
				if (rep_override_en) regs16[REG_CX] = 0U;
			OPCODE 18: /* CMPSx | SCASx */
				scratch2_uint = seg_override_en ? seg_override : REG_DS;
				if ((scratch_uint = rep_override_en ? regs16[REG_CX] : 1U))
				{
					while (scratch_uint)
					{
						MEM_OP(extra ? REGS_BASE : SEGREG(scratch2_uint, REG_SI,), -, SEGREG(REG_ES, REG_DI,));
						if (!extra) INDEX_INC(REG_SI);
						INDEX_INC(REG_DI);
						if (!rep_override_en) scratch_uint--;
						else if (!(--regs16[REG_CX] && ((!op_result) == (int)rep_mode))) scratch_uint = 0U;
					}
					set_flags_type = FLAGS_UPDATE_SZP | FLAGS_UPDATE_AO_ARITH;
					set_CF((unsigned int)op_result > op_dest);
				}
			OPCODE 19: /* RET | RETF | IRET */
				i_d = i_w;
				R_M_POP(reg_ip);
				if (extra) R_M_POP(regs16[REG_CS]);
				if (extra & 2U)
				{
					R_M_POP(scratch_uint);
					set_flags((int)scratch_uint);
				}
				else if (!i_d)
				{
					regs16[REG_SP] = (unsigned short)(regs16[REG_SP] + i_data0);
				}
			OPCODE 20: /* MOV r/m, immed */
				R_M_OP(mem[op_from_addr], =, i_data2);
			OPCODE 21: /* IN AL/AX, DX/imm8 */
				io_ports[0x20] = 0U;
				io_ports[0x42] = --io_ports[0x40];
				io_ports[0x3DA] ^= 9U;
				scratch_uint = extra ? regs16[REG_DX] : (unsigned char)i_data0;
				if (scratch_uint == 0x60U) io_ports[0x64] = 0U;
				if ((scratch_uint == 0x3D5U) && ((io_ports[0x3D4] >> 1) == 7U))
				{
					short start_ofs = rd_i16(mem + 0x4AD);
					unsigned int cur = (unsigned int)(mem[0x49E] * 80 + mem[0x49D] + start_ofs);
					io_ports[0x3D5] = (unsigned char)((cur & ((io_ports[0x3D4] & 1U) ? 0xFFU : 0xFF00U)) >> ((io_ports[0x3D4] & 1U) ? 0U : 8U));
				}
				R_M_OP(regs8[REG_AL], =, io_ports[scratch_uint]);
			OPCODE 22: /* OUT DX/imm8, AL/AX */
				scratch_uint = extra ? regs16[REG_DX] : (unsigned char)i_data0;
				R_M_OP(io_ports[scratch_uint], =, regs8[REG_AL]);
				if (scratch_uint == 0x61U) { io_hi_lo = 0U; spkr_en |= (unsigned char)(regs8[REG_AL] & 3U); }
				if (((scratch_uint == 0x40U) || (scratch_uint == 0x42U)) && (io_ports[0x43] & 6U))
				{
					io_hi_lo ^= 1U;
					mem[0x469U + scratch_uint - io_hi_lo] = regs8[REG_AL];
				}
				if ((scratch_uint == 0x43U) && ((regs8[REG_AL] >> 6) == 2U)) io_hi_lo = 0U;
				if ((scratch_uint == 0x3D5U) && ((io_ports[0x3D4] >> 1) == 6U))
					mem[0x4ADU + !(io_ports[0x3D4] & 1U)] = regs8[REG_AL];
				if ((scratch_uint == 0x3D5U) && ((io_ports[0x3D4] >> 1) == 7U))
				{
					short start_ofs = rd_i16(mem + 0x4AD);
					scratch2_uint = (((unsigned int)(mem[0x49E] * 80 + mem[0x49D] + start_ofs)) & ((io_ports[0x3D4] & 1U) ? 0xFF00U : 0xFFU)) +
						((unsigned int)regs8[REG_AL] << ((io_ports[0x3D4] & 1U) ? 0U : 8U)) - (unsigned int)(int)start_ofs;
					mem[0x49D] = (unsigned char)(scratch2_uint % 80U);
					mem[0x49E] = (unsigned char)(scratch2_uint / 80U);
				}
				if ((scratch_uint == 0x3B5U) && (io_ports[0x3B4] == 1U)) GRAPHICS_X = (unsigned int)regs8[REG_AL] * 16U;
				if ((scratch_uint == 0x3B5U) && (io_ports[0x3B4] == 6U)) GRAPHICS_Y = (unsigned int)regs8[REG_AL] * 4U;
				if (scratch_uint == 0x3D9U) s_cga_pal_set = 1U;
			OPCODE 23: /* REPxx */
				rep_override_en = 2U;
				rep_mode = i_w;
				if (seg_override_en) seg_override_en++;
			OPCODE 25: /* PUSH reg */
				R_M_PUSH(regs16[extra]);
			OPCODE 26: /* POP reg */
				R_M_POP(regs16[extra]);
			OPCODE 27: /* Segment override */
				seg_override_en = 2U;
				seg_override = extra;
				if (rep_override_en) rep_override_en++;
			OPCODE 28: /* DAA / DAS */
				i_w = 0U;
				if (extra) { DAA_DAS(-=, >=, 0xFF, 0x99); } else { DAA_DAS(+=, <, 0xF0, 0x90); }
			OPCODE 29: /* AAA / AAS */
				op_result = AAA_AAS((signed char)(extra - 1));
			OPCODE 30: /* CBW */
				regs8[REG_AH] = (unsigned char)(-(int)SIGN_OF(regs8[REG_AL]));
			OPCODE 31: /* CWD */
				regs16[REG_DX] = (unsigned short)(-(int)SIGN_OF(regs16[REG_AX]));
			OPCODE 32: /* CALL FAR imm16:imm16 */
				R_M_PUSH(regs16[REG_CS]);
				R_M_PUSH_VAL(reg_ip + 5U);
				regs16[REG_CS] = (unsigned short)i_data2;
				reg_ip = (unsigned short)i_data0;
			OPCODE 33: /* PUSHF */
				make_flags();
				R_M_PUSH(scratch_uint);
			OPCODE 34: /* POPF */
				R_M_POP(scratch_uint);
				set_flags((int)scratch_uint);
			OPCODE 35: /* SAHF */
				make_flags();
				set_flags((int)((scratch_uint & 0xFF00U) + regs8[REG_AH]));
			OPCODE 36: /* LAHF */
				make_flags();
				regs8[REG_AH] = (unsigned char)scratch_uint;
			OPCODE 37: /* LES | LDS reg, r/m */
				i_w = 1U;
				i_d = 1U;
				DECODE_RM_REG;
				OP(=);
				MEM_OP(REGS_BASE + extra, =, rm_addr + 2U);
			OPCODE 38: /* INT 3 */
				reg_ip++;
				pc_interrupt(3U);
			OPCODE 39: /* INT imm8 */
				reg_ip = (unsigned short)(reg_ip + 2U);
				pc_interrupt((unsigned char)i_data0);
			OPCODE 40: /* INTO */
				reg_ip++;
				if (regs8[FLAG_OF]) pc_interrupt(4U);
			OPCODE 41: /* AAM */
				if ((i_data0 &= 0xFFU))
				{
					regs8[REG_AH] = (unsigned char)(regs8[REG_AL] / i_data0);
					op_result = (int)(regs8[REG_AL] = (unsigned char)(regs8[REG_AL] % i_data0));
				}
				else
				{
					pc_interrupt(0U);
				}
			OPCODE 42: /* AAD */
				i_w = 0U;
				regs16[REG_AX] = (unsigned short)(op_result = (int)(0xFFU & (regs8[REG_AL] + i_data0 * regs8[REG_AH])));
			OPCODE 43: /* SALC */
				regs8[REG_AL] = (unsigned char)(-(int)regs8[FLAG_CF]);
			OPCODE 44: /* XLAT */
				regs8[REG_AL] = mem[SEGREG(seg_override_en ? seg_override : REG_DS, REG_BX, regs8[REG_AL] +)];
			OPCODE 45: /* CMC */
				regs8[FLAG_CF] ^= 1U;
			OPCODE 46: /* CLC|STC|CLI|STI|CLD|STD */
				regs8[extra / 2U] = (unsigned char)(extra & 1U);
			OPCODE 47: /* TEST AL/AX, immed */
				R_M_OP(regs8[REG_AL], &, i_data0);
			OPCODE 48: /* Emulator-specific 0F xx opcodes */
				switch ((signed char)i_data0)
				{
					OPCODE_CHAIN 0: /* PUTCHAR_AL */
						dos_term_putc(regs8[REG_AL]);
					OPCODE 1: /* GET_RTC */
						dos_handle_rtc(SEGREG(REG_ES, REG_BX,));
					OPCODE 2: /* DISK_READ */
						dos_handle_disk(0);
					OPCODE 3: /* DISK_WRITE */
						dos_handle_disk(1);
				}
		}

		reg_ip = (unsigned short)(reg_ip +
			(i_mod * (i_mod != 3U) + 2U * (!i_mod && (i_rm == 6U))) * i_mod_size +
			bios_table_lookup[TABLE_BASE_INST_SIZE][raw_opcode_id] +
			bios_table_lookup[TABLE_I_W_SIZE][raw_opcode_id] * (i_w + 1U));

		if (set_flags_type & FLAGS_UPDATE_SZP)
		{
			regs8[FLAG_SF] = (unsigned char)SIGN_OF(op_result);
			regs8[FLAG_ZF] = (unsigned char)(!op_result);
			regs8[FLAG_PF] = bios_table_lookup[TABLE_PARITY_FLAG][(unsigned char)op_result];
			if (set_flags_type & FLAGS_UPDATE_AO_ARITH) set_AF_OF_arith();
			if (set_flags_type & FLAGS_UPDATE_OC_LOGIC) { set_CF(0); set_OF(0); }
		}

		if ((++inst_counter % KEYBOARD_TIMER_UPDATE_DELAY) == 0U)
		{
			int8_asap = 1U;
		}

		if (trap_flag) pc_interrupt(1U);
		trap_flag = regs8[FLAG_TF];

		if (int8_asap && !seg_override_en && !rep_override_en && regs8[FLAG_IF] && !regs8[FLAG_TF])
		{
			pc_interrupt(0xAU);
			int8_asap = 0U;
			dos_deliver_one_key();
		}
	}
}

#undef mem
#undef io_ports
#undef opcode_stream
#undef regs8
#undef regs16
#undef i_rm
#undef i_w
#undef i_reg
#undef i_mod
#undef i_mod_size
#undef i_d
#undef i_reg4bit
#undef raw_opcode_id
#undef xlat_opcode_id
#undef extra
#undef rep_mode
#undef seg_override_en
#undef rep_override_en
#undef trap_flag
#undef int8_asap
#undef scratch_uchar
#undef io_hi_lo
#undef spkr_en
#undef bios_table_lookup
#undef reg_ip
#undef seg_override
#undef op_source
#undef op_dest
#undef rm_addr
#undef op_to_addr
#undef op_from_addr
#undef i_data0
#undef i_data1
#undef i_data2
#undef scratch_uint
#undef scratch2_uint
#undef inst_counter
#undef set_flags_type
#undef GRAPHICS_X
#undef GRAPHICS_Y
#undef op_result
#undef scratch_int

static void dos_reset_vm(void)
{
	int i, j;
	if ((s_mem == 0) || (s_io_ports == 0) || (s_bios_buf == 0) || (s_fd_buf == 0)) return;

	memset(s_mem, 0, RAM_ALLOC_SZ);
	memset(s_io_ports, 0, IO_PORT_COUNT);

	s_regs8 = s_mem + REGS_BASE;
	s_regs16 = (unsigned short *)s_regs8;
	s_regs16[REG_CS] = 0xF000U;
	s_reg_ip = 0x0100U;
	s_regs8[FLAG_TF] = 0U;
	s_regs8[REG_DL] = 0U; /* boot from floppy (fd.img) */

	if ((s_hd_buf != 0) && (s_hd_len >= 512UL))
		wr_u32(&s_regs16[REG_AX], (unsigned int)(s_hd_len >> 9));
	else
		wr_u32(&s_regs16[REG_AX], 0U);

	memcpy(s_regs8 + 0x0100U, s_bios_buf, s_bios_len);
	for (i = 0; i < 20; i++)
	{
		for (j = 0; j < 256; j++)
		{
			s_bios_table_lookup[i][j] = s_regs8[s_regs16[0x81 + i] + j];
		}
	}

	s_seg_override_en = 0U;
	s_rep_override_en = 0U;
	s_trap_flag = 0U;
	s_int8_asap = 0U;
	s_inst_counter = 0U;
	s_io_hi_lo = 0U;
	s_spkr_en = 0U;
	s_gfx_x = 720U;
	s_gfx_y = 348U;
	s_gfx_mode = DOS_GFX_TEXT;
	s_cga_pal_set = 0U;
	s_layout_changed = 1U;
	s_key_head = 0U;
	s_key_tail = 0U;
	s_pad_held_mask = 0U;
	s_kips_insts = 0UL;
	s_kips = 0.0f;
	s_last_kips_ms = (unsigned long)clock_ms();
	dos_term_clear();
	s_state = DSTATE_RUN;
}

static void dos_set_error(const char *msg)
{
	strncpy(s_err_msg, msg, sizeof(s_err_msg) - 1);
	s_err_msg[sizeof(s_err_msg) - 1] = '\0';
	dos_term_puts("[ERR] ");
	dos_term_puts(s_err_msg);
	dos_term_puts("\r\n");
	s_state = DSTATE_ERR;
}

static void dos_start_preload(void)
{
	dos_term_clear();
	dos_term_puts("[PPC30-8086] Mounting USER/Dos/{bios,fd.img}...\r\n");
	memset(&s_fb_link, 0, sizeof(s_fb_link));
	memset(&s_fb_open, 0, sizeof(s_fb_open));
	memset(&s_fb_read, 0, sizeof(s_fb_read));
	memset(&s_fb_close, 0, sizeof(s_fb_close));
	s_open_ident = 0UL;
	s_file_len = 0UL;
	s_file_off = 0UL;
	s_file_chunk = 0UL;
	s_err_msg[0] = '\0';
	s_gfx_mode = DOS_GFX_TEXT;
	s_cga_pal_set = 0U;
	s_layout_changed = 1U;
	s_key_head = 0U;
	s_key_tail = 0U;
	s_pad_held_mask = 0U;
	s_boot_started = 1U;

	if (s_mem == 0) s_mem = (unsigned char *)malloc(RAM_ALLOC_SZ);
	if (s_io_ports == 0) s_io_ports = (unsigned char *)malloc(IO_PORT_COUNT);
	if ((s_mem == 0) || (s_io_ports == 0))
	{
		dos_set_error("MALLOC VM RAM FAILED");
		return;
	}
	s_state = DSTATE_LINK;
}

static void dos_step_preload(void)
{
	char msg[64];
	switch (s_state)
	{
		case DSTATE_LINK:
			s_fb_link.enable = 1;
			s_fb_link.pDevice = (unsigned long)s_dev_name;
			s_fb_link.pParam = (unsigned long)s_dev_param;
			DevLink(&s_fb_link);
			if ((s_fb_link.status == ERR_OK) || (s_fb_link.status == fiERR_DEVICE_ALREADY_EXIST))
			{
				s_fb_link.enable = 0;
				DevLink(&s_fb_link);
				s_state = DSTATE_OPEN_BIOS;
			}
			else if (s_fb_link.status != ERR_FUB_BUSY)
			{
				s_fb_link.enable = 0;
				DevLink(&s_fb_link);
				snprintf(msg, sizeof(msg), "DEVLINK ERR %u", (unsigned int)s_fb_link.status);
				dos_set_error(msg);
			}
			break;

		case DSTATE_OPEN_BIOS:
			s_fb_open.enable = 1;
			s_fb_open.pDevice = (unsigned long)s_dev_name;
			s_fb_open.pFile = (unsigned long)"Dos/bios";
			s_fb_open.mode = fiREAD_ONLY;
			FileOpen(&s_fb_open);
			if (s_fb_open.status == ERR_OK)
			{
				s_open_ident = s_fb_open.ident;
				s_file_len = s_fb_open.filelen;
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				if ((s_file_len == 0UL) || (s_file_len > DOS_BIOS_MAX))
				{
					dos_set_error("INVALID BIOS SIZE");
					break;
				}
				if (s_bios_buf != 0) free(s_bios_buf);
				s_bios_buf = (unsigned char *)malloc(s_file_len);
				if (s_bios_buf == 0) { dos_set_error("MALLOC BIOS FAILED"); break; }
				s_bios_len = s_file_len;
				s_file_off = 0UL;
				s_state = DSTATE_READ_BIOS;
			}
			else if (s_fb_open.status != ERR_FUB_BUSY)
			{
				unsigned short st = s_fb_open.status;
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				if (st == fiERR_FILE_NOT_FOUND) dos_set_error("MISSING USER/Dos/bios");
				else { snprintf(msg, sizeof(msg), "BIOS OPEN ERR %u", (unsigned int)st); dos_set_error(msg); }
			}
			break;

		case DSTATE_READ_BIOS:
			if (s_file_off >= s_file_len) { s_state = DSTATE_CLOSE_BIOS; break; }
			if (s_fb_read.enable == 0)
			{
				unsigned long rem = s_file_len - s_file_off;
				s_file_chunk = (rem > DOS_CHUNK_SZ) ? DOS_CHUNK_SZ : rem;
				s_fb_read.enable = 1;
				s_fb_read.ident = s_open_ident;
				s_fb_read.offset = s_file_off;
				s_fb_read.pDest = (unsigned long)(s_bios_buf + s_file_off);
				s_fb_read.len = s_file_chunk;
			}
			FileRead(&s_fb_read);
			if (s_fb_read.status == ERR_OK)
			{
				s_file_off += s_file_chunk;
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				if (s_file_off >= s_file_len) s_state = DSTATE_CLOSE_BIOS;
			}
			else if (s_fb_read.status != ERR_FUB_BUSY)
			{
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				dos_set_error("BIOS READ ERR");
			}
			break;

		case DSTATE_CLOSE_BIOS:
			s_fb_close.enable = 1;
			s_fb_close.ident = s_open_ident;
			FileClose(&s_fb_close);
			if (s_fb_close.status != ERR_FUB_BUSY)
			{
				s_fb_close.enable = 0;
				FileClose(&s_fb_close);
				s_open_ident = 0UL;
				s_state = DSTATE_OPEN_FD;
			}
			break;

		case DSTATE_OPEN_FD:
			s_fb_open.enable = 1;
			s_fb_open.pDevice = (unsigned long)s_dev_name;
			s_fb_open.pFile = (unsigned long)"Dos/fd.img";
			s_fb_open.mode = fiREAD_ONLY;
			FileOpen(&s_fb_open);
			if (s_fb_open.status == ERR_OK)
			{
				s_open_ident = s_fb_open.ident;
				s_file_len = s_fb_open.filelen;
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				if ((s_file_len < 512UL) || (s_file_len > DOS_FD_MAX))
				{
					dos_set_error("INVALID FD.IMG SIZE");
					break;
				}
				if (s_fd_buf != 0) free(s_fd_buf);
				s_fd_buf = (unsigned char *)malloc(s_file_len);
				if (s_fd_buf == 0) { dos_set_error("MALLOC FD FAILED"); break; }
				s_fd_len = s_file_len;
				s_file_off = 0UL;
				snprintf(msg, sizeof(msg), "[PPC30-8086] Loading fd.img (%lu B)...\r\n", s_file_len);
				dos_term_puts(msg);
				s_state = DSTATE_READ_FD;
			}
			else if (s_fb_open.status != ERR_FUB_BUSY)
			{
				unsigned short st = s_fb_open.status;
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				if (st == fiERR_FILE_NOT_FOUND) dos_set_error("MISSING USER/Dos/fd.img");
				else { snprintf(msg, sizeof(msg), "FD OPEN ERR %u", (unsigned int)st); dos_set_error(msg); }
			}
			break;

		case DSTATE_READ_FD:
			if (s_file_off >= s_file_len) { s_state = DSTATE_CLOSE_FD; break; }
			if (s_fb_read.enable == 0)
			{
				unsigned long rem = s_file_len - s_file_off;
				s_file_chunk = (rem > DOS_CHUNK_SZ) ? DOS_CHUNK_SZ : rem;
				s_fb_read.enable = 1;
				s_fb_read.ident = s_open_ident;
				s_fb_read.offset = s_file_off;
				s_fb_read.pDest = (unsigned long)(s_fd_buf + s_file_off);
				s_fb_read.len = s_file_chunk;
			}
			FileRead(&s_fb_read);
			if (s_fb_read.status == ERR_OK)
			{
				s_file_off += s_file_chunk;
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				if (s_file_off >= s_file_len) s_state = DSTATE_CLOSE_FD;
			}
			else if (s_fb_read.status != ERR_FUB_BUSY)
			{
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				dos_set_error("FD READ ERR");
			}
			break;

		case DSTATE_CLOSE_FD:
			s_fb_close.enable = 1;
			s_fb_close.ident = s_open_ident;
			FileClose(&s_fb_close);
			if (s_fb_close.status != ERR_FUB_BUSY)
			{
				s_fb_close.enable = 0;
				FileClose(&s_fb_close);
				s_open_ident = 0UL;
				s_state = DSTATE_OPEN_HD;
			}
			break;

		case DSTATE_OPEN_HD:
			s_fb_open.enable = 1;
			s_fb_open.pDevice = (unsigned long)s_dev_name;
			s_fb_open.pFile = (unsigned long)"Dos/hd.img";
			s_fb_open.mode = fiREAD_ONLY;
			FileOpen(&s_fb_open);
			if (s_fb_open.status == ERR_OK)
			{
				s_open_ident = s_fb_open.ident;
				s_file_len = s_fb_open.filelen;
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				if ((s_file_len >= 512UL) && (s_file_len <= DOS_HD_MAX))
				{
					if (s_hd_buf != 0) free(s_hd_buf);
					s_hd_buf = (unsigned char *)malloc(s_file_len);
					if (s_hd_buf != 0)
					{
						s_hd_len = s_file_len;
						s_file_off = 0UL;
						s_state = DSTATE_READ_HD;
						break;
					}
				}
				s_state = DSTATE_CLOSE_HD;
			}
			else if (s_fb_open.status != ERR_FUB_BUSY)
			{
				s_fb_open.enable = 0;
				FileOpen(&s_fb_open);
				/* Optional hd.img missing: boot floppy cleanly */
				dos_reset_vm();
			}
			break;

		case DSTATE_READ_HD:
			if (s_file_off >= s_file_len) { s_state = DSTATE_CLOSE_HD; break; }
			if (s_fb_read.enable == 0)
			{
				unsigned long rem = s_file_len - s_file_off;
				s_file_chunk = (rem > DOS_CHUNK_SZ) ? DOS_CHUNK_SZ : rem;
				s_fb_read.enable = 1;
				s_fb_read.ident = s_open_ident;
				s_fb_read.offset = s_file_off;
				s_fb_read.pDest = (unsigned long)(s_hd_buf + s_file_off);
				s_fb_read.len = s_file_chunk;
			}
			FileRead(&s_fb_read);
			if (s_fb_read.status == ERR_OK)
			{
				s_file_off += s_file_chunk;
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				if (s_file_off >= s_file_len) s_state = DSTATE_CLOSE_HD;
			}
			else if (s_fb_read.status != ERR_FUB_BUSY)
			{
				s_fb_read.enable = 0;
				FileRead(&s_fb_read);
				if (s_hd_buf != 0) { free(s_hd_buf); s_hd_buf = 0; s_hd_len = 0UL; }
				s_state = DSTATE_CLOSE_HD;
			}
			break;

		case DSTATE_CLOSE_HD:
			s_fb_close.enable = 1;
			s_fb_close.ident = s_open_ident;
			FileClose(&s_fb_close);
			if (s_fb_close.status != ERR_FUB_BUSY)
			{
				s_fb_close.enable = 0;
				FileClose(&s_fb_close);
				s_open_ident = 0UL;
				dos_reset_vm();
			}
			break;

		default:
			break;
	}
}

void PpcAppDos_Init(void)
{
	s_mem = 0;
	s_io_ports = 0;
	s_bios_buf = 0;
	s_bios_len = 0UL;
	s_fd_buf = 0;
	s_fd_len = 0UL;
	s_hd_buf = 0;
	s_hd_len = 0UL;
	s_state = DSTATE_IDLE;
	s_boot_started = 0U;
	s_gfx_mode = DOS_GFX_TEXT;
	s_layout_changed = 0U;
	s_err_msg[0] = '\0';
	s_key_head = 0U;
	s_key_tail = 0U;
	s_pad_held_mask = 0U;
	s_kips = 0.0f;
	s_kips_insts = 0UL;
	s_last_kips_ms = 0UL;
	s_last_tel_ms = 0UL;
	s_last_blink_ms = 0UL;
	s_cursor_on = 1U;
	dos_term_clear();
	dos_term_puts("[PPC30-8086] Ready.\r\n");
}

void PpcAppDos_InjectAscii(unsigned char ch)
{
	if (ch == '\n') ch = '\r';
	if (ch == 0x7FU) ch = 0x08U;
	if ((ch == 0x1BU) || (s_gfx_mode != DOS_GFX_TEXT))
	{
		dos_enqueue_sdl_tap((unsigned short)ch);
	}
	else
	{
		dos_key_push((unsigned short)ch);
	}
}

void PpcAppDos_InjectString(const char *s)
{
	if (s == 0) return;
	while (*s != '\0') PpcAppDos_InjectAscii((unsigned char)*s++);
}

void PpcAppDos_InjectWebKey(unsigned int code)
{
	if (code == 128U) dos_enqueue_sdl_tap(0x0111U);      /* UP */
	else if (code == 129U) dos_enqueue_sdl_tap(0x0112U); /* DOWN */
	else if (code == 130U) dos_enqueue_sdl_tap(0x0113U); /* RIGHT */
	else if (code == 131U) dos_enqueue_sdl_tap(0x0114U); /* LEFT */
	else if (code == 27U) dos_enqueue_sdl_tap(0x001BU);  /* ESC */
	else if ((code >= 1U) && (code <= 127U)) PpcAppDos_InjectAscii((unsigned char)code);
}

unsigned char PpcAppDos_NeedsFullRedraw(void)
{
	unsigned char f = s_layout_changed;
	s_layout_changed = 0U;
	return f;
}

void PpcAppDos_Step(unsigned char is_active)
{
	unsigned long t0_ms;
	unsigned long now_ms;
	unsigned int b;
	unsigned char new_gfx;

	if (is_active == 0U) return;

	if ((s_state == DSTATE_IDLE) && (s_boot_started == 0U))
	{
		dos_start_preload();
		return;
	}
	if ((s_state >= DSTATE_LINK) && (s_state <= DSTATE_CLOSE_HD))
	{
		dos_step_preload();
		return;
	}
	if ((s_state != DSTATE_RUN) || (s_mem == 0) || (s_io_ports == 0)) return;

	t0_ms = (unsigned long)clock_ms();
	for (b = 0U; b < 16U; b++)
	{
		dos_exec_batch(2000U);
		s_kips_insts += 2000UL;
		if (s_state != DSTATE_RUN) break;
		if (((unsigned long)clock_ms() - t0_ms) >= 5UL) break;
	}

	now_ms = (unsigned long)clock_ms();
	if ((now_ms - s_last_kips_ms) >= 500UL)
	{
		unsigned long el = now_ms - s_last_kips_ms;
		s_kips = (float)s_kips_insts / (float)el;
		s_kips_insts = 0UL;
		s_last_kips_ms = now_ms;
	}

	new_gfx = (s_io_ports[0x3B8] & 2U) ? ((s_mem[0x4AC] != 0U) ? DOS_GFX_CGA : DOS_GFX_HERC) : DOS_GFX_TEXT;
	if (new_gfx != s_gfx_mode)
	{
		s_gfx_mode = new_gfx;
		s_layout_changed = 1U;
		s_term_dirty = 1U;
		s_pad_held_mask = 0U;
	}
}

/* Text 80x25 renderer with symmetric 9x14 cells (glyph col widths 2,1,2,1,2 + 1 px gap) */
static void draw_dos_text(unsigned long *fb)
{
	static const unsigned char cw_tbl[5] = { 2U, 1U, 2U, 1U, 2U };
	int r, c, gy, gx, k;

	for (r = 0; r < DOS_TXT_ROWS; r++)
	{
		int py = DOS_TXT_Y + (r * DOS_TXT_CH);
		for (c = 0; c < DOS_TXT_COLS; c++)
		{
			unsigned char attr = s_term_attr[r][c];
			unsigned long fg = s_cga_pal16[attr & 0x0FU];
			unsigned long bg = s_cga_pal16[(attr >> 4) & 0x07U];
			int px = DOS_TXT_X + (c * DOS_TXT_CW);
			char ch = s_term_ch[r][c];

			for (gy = 0; gy < DOS_TXT_CH; gy++)
			{
				unsigned long *dst = fb + ((py + gy) * PPC_LCD_W) + px;
				for (gx = 0; gx < DOS_TXT_CW; gx++) dst[gx] = bg;
			}
			if ((ch > 0x20) && (ch <= 0x7E))
			{
				const unsigned char *glyph = PpcUiFont_GetGlyph(ch);
				for (gy = 0; gy < 7; gy++)
				{
					unsigned char bits = glyph[gy];
					unsigned long *d0, *d1;
					int ox = 0;
					if (bits == 0U) continue;
					d0 = fb + ((py + gy * 2) * PPC_LCD_W) + px;
					d1 = d0 + PPC_LCD_W;
					for (gx = 0; gx < 5; gx++)
					{
						unsigned char w = cw_tbl[gx];
						if ((bits & (0x10U >> gx)) != 0U)
						{
							for (k = 0; k < (int)w; k++)
							{
								d0[ox + k] = fg;
								d1[ox + k] = fg;
							}
						}
						ox += (int)w;
					}
				}
			}
		}
	}

	if ((s_cursor_visible != 0U) && (s_cursor_on != 0U))
	{
		int cx = DOS_TXT_X + (s_cur_col * DOS_TXT_CW);
		int cy = DOS_TXT_Y + (s_cur_row * DOS_TXT_CH) + 11;
		for (gy = 0; gy < 3; gy++)
		{
			unsigned long *d = fb + ((cy + gy) * PPC_LCD_W) + cx;
			for (gx = 0; gx < 8; gx++) d[gx] = 0xFFFFFFFFUL;
		}
	}
}

/* CGA 320x200 4-color -> exact 2x upscale (640x400) at (80, 94) */
static void draw_dos_cga(unsigned long *fb)
{
	unsigned long pal[4];
	unsigned char reg = s_io_ports[0x3D9];
	int y, xbyte, p;

	if (s_cga_pal_set == 0U)
	{
		pal[0] = s_cga_pal16[0];
		pal[1] = s_cga_pal16[11];
		pal[2] = s_cga_pal16[13];
		pal[3] = s_cga_pal16[15];
	}
	else
	{
		unsigned int bright = (reg & 0x10U) ? 8U : 0U;
		pal[0] = s_cga_pal16[reg & 0x0FU];
		if (reg & 0x20U)
		{
			pal[1] = s_cga_pal16[3U + bright];
			pal[2] = s_cga_pal16[5U + bright];
			pal[3] = s_cga_pal16[7U + bright];
		}
		else
		{
			pal[1] = s_cga_pal16[2U + bright];
			pal[2] = s_cga_pal16[4U + bright];
			pal[3] = s_cga_pal16[6U + bright];
		}
	}

	for (y = 0; y < 200; y++)
	{
		const unsigned char *src = s_mem + 0xB8000UL + ((y & 1) ? 0x2000UL : 0UL) + ((y >> 1) * 80UL);
		unsigned long *d0 = fb + ((94 + y * 2) * PPC_LCD_W) + 80;
		unsigned long *d1 = d0 + PPC_LCD_W;
		for (xbyte = 0; xbyte < 80; xbyte++)
		{
			unsigned char b = src[xbyte];
			int ox = xbyte * 8;
			for (p = 0; p < 4; p++)
			{
				unsigned long c = pal[(b >> (6 - p * 2)) & 3U];
				d0[ox + p * 2] = c;
				d0[ox + p * 2 + 1] = c;
				d1[ox + p * 2] = c;
				d1[ox + p * 2 + 1] = c;
			}
		}
	}
}

/* Hercules 720x348 monochrome -> 1:1 pixel-exact at (40, 95) */
static void draw_dos_herc(unsigned long *fb)
{
	const unsigned char *base = s_mem + 0xB0000UL + ((s_io_ports[0x3B8] & 0x80U) ? 0x8000UL : 0UL);
	unsigned long fg = 0xFFFFB84DUL; /* crisp amber phosphor */
	unsigned long bg = 0xFF0A0E12UL;
	int y, xbyte, bit;

	for (y = 0; y < 348; y++)
	{
		const unsigned char *src = base + ((y & 3) * 0x2000UL) + ((y >> 2) * 90UL);
		unsigned long *dst = fb + ((95 + y) * PPC_LCD_W) + 40;
		for (xbyte = 0; xbyte < 90; xbyte++)
		{
			unsigned char b = src[xbyte];
			int ox = xbyte * 8;
			for (bit = 0; bit < 8; bit++)
			{
				dst[ox + bit] = ((b & (0x80U >> bit)) != 0U) ? fg : bg;
			}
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
			PpcAppDos_InjectAscii(ch);
		}
	}
}

static void draw_hold_btn(ppc_ui_ctx_t *ctx, signed long x, signed long y, signed long w, signed long h,
	const char *label, unsigned long accent, unsigned char bit_idx, unsigned short sdl_sym)
{
	unsigned char down = 0U;
	unsigned char mask = (unsigned char)(1U << bit_idx);
	unsigned char was_down = (unsigned char)((s_pad_held_mask & mask) ? 1U : 0U);
	unsigned long bg = PPC_COL_SURFACE2;
	unsigned long fg = PPC_COL_TEXT;

	if ((ctx->touch != 0) && (ctx->touch->down != 0U) &&
		(PpcUi_HitTest(ctx->touch, x, y, w, h) != 0U))
	{
		down = 1U;
		bg = accent;
		fg = PPC_COL_BLACK;
	}
	if (down != was_down)
	{
		if (down != 0U) s_pad_held_mask |= mask;
		else s_pad_held_mask &= (unsigned char)(~mask);
		dos_enqueue_sdl_ev(sdl_sym, down ? 0U : 1U);
	}
	PpcUi_FillRoundRect(ctx, x, y, w, h, 6, bg);
	PpcUi_DrawRoundRect(ctx, x, y, w, h, 6, down ? PPC_COL_WHITE : accent);
	PpcUiFont_DrawTextCentered(ctx->fb, ctx->w, ctx->h, x, y, w, h, label, 2UL, fg);
}

static void draw_kv_small(ppc_ui_ctx_t *ctx, signed long x, signed long y,
	signed long w, const char *k, const char *v, unsigned long vcol)
{
	unsigned long vw = PpcUiFont_MeasureWidth(v, 2UL);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x, y, k, 2UL, PPC_COL_MUTED);
	PpcUiFont_DrawText(ctx->fb, ctx->w, ctx->h, x + w - (signed long)vw, y, v, 2UL, vcol);
}

void PpcAppDos_Render(ppc_ui_ctx_t *ctx, unsigned char full_redraw)
{
	unsigned long now_ms = (unsigned long)PpcHalTouch_GetTicksMs();
	const char *st_txt;
	unsigned long st_col;
	const char *mode_txt;
	char buf[32];

	if ((now_ms - s_last_blink_ms) >= 500UL)
	{
		s_last_blink_ms = now_ms;
		s_cursor_on = s_cursor_on ? 0U : 1U;
		if (s_gfx_mode == DOS_GFX_TEXT) s_term_dirty = 1U;
	}

	if (full_redraw != 0U)
	{
		if (s_gfx_mode == DOS_GFX_CGA)
			PpcUi_Card(ctx, 12, 62, 776, 438, "8086TINY PC XT - CGA 320x200 (2X)");
		else if (s_gfx_mode == DOS_GFX_HERC)
			PpcUi_Card(ctx, 12, 62, 776, 384, "8086TINY PC XT - HERCULES 720x348");
		else
			PpcUi_Card(ctx, 12, 62, 776, 384, "8086TINY PC XT - FREEDOS (80x25 TEXT)");

		PpcUi_Card(ctx, 796, 62, 216, 384, "CMDS & VM");

		if (PpcUi_Button(ctx, 808, 102, 192, 32, "VER", PPC_COL_CYAN) != 0U)
			PpcAppDos_InjectString("ver\r");
		if (PpcUi_Button(ctx, 808, 138, 192, 32, "DIR", PPC_COL_CYAN) != 0U)
			PpcAppDos_InjectString("dir\r");
		if (PpcUi_Button(ctx, 808, 174, 192, 32, "MEM", PPC_COL_CYAN) != 0U)
			PpcAppDos_InjectString("mem\r");
		if (PpcUi_Button(ctx, 808, 210, 192, 32, "ALLEYCAT", PPC_COL_GREEN) != 0U)
			PpcAppDos_InjectString("alleycat\r");
		if (PpcUi_Button(ctx, 808, 246, 192, 32, "CLS", PPC_COL_CYAN) != 0U)
			PpcAppDos_InjectString("cls\r");
		if (PpcUi_Button(ctx, 808, 282, 192, 32, "ESC", PPC_COL_YELLOW) != 0U)
			dos_enqueue_sdl_tap(0x001BU);

		if (PpcUi_Button(ctx, 808, 318, 60, 32, "RET", PPC_COL_GREEN) != 0U)
			PpcAppDos_InjectAscii('\r');
		if (PpcUi_Button(ctx, 872, 318, 56, 32, "^C", PPC_COL_YELLOW) != 0U)
			PpcAppDos_InjectAscii(0x03U);
		if (PpcUi_Button(ctx, 932, 318, 68, 32, (s_state == DSTATE_ERR) ? "RETRY" : "BOOT", PPC_COL_RED) != 0U)
			dos_start_preload();

		if (s_gfx_mode == DOS_GFX_CGA)
		{
			/* Compact touch game bar below 640x400 CGA viewport */
			PpcUi_FillRoundRect(ctx, 12, 508, 1000, 84, 8, PPC_COL_SURFACE);
			PpcUi_DrawRoundRect(ctx, 12, 508, 1000, 84, 8, PPC_COL_BORDER);
			draw_hold_btn(ctx, 24,  522, 82, 56, "LEFT",  PPC_COL_CYAN,   0U, 0x0114U);
			draw_hold_btn(ctx, 114, 522, 82, 56, "UP",    PPC_COL_CYAN,   1U, 0x0111U);
			draw_hold_btn(ctx, 204, 522, 82, 56, "DOWN",  PPC_COL_CYAN,   2U, 0x0112U);
			draw_hold_btn(ctx, 294, 522, 82, 56, "RIGHT", PPC_COL_CYAN,   3U, 0x0113U);

			draw_hold_btn(ctx, 412, 522, 110, 56, "SPACE", PPC_COL_ORANGE, 4U, 0x0020U);
			draw_hold_btn(ctx, 530, 522, 86,  56, "ALT",   PPC_COL_YELLOW, 5U, 0x0533U);
			if (PpcUi_Button(ctx, 632, 522, 104, 56, "ENTER", PPC_COL_GREEN) != 0U)
				dos_enqueue_sdl_tap(0x000DU);
			if (PpcUi_Button(ctx, 744, 522, 84, 56, "ESC", PPC_COL_RED) != 0U)
				dos_enqueue_sdl_tap(0x001BU);
			if (PpcUi_Button(ctx, 836, 522, 76, 56, "Y", PPC_COL_BORDER_HI) != 0U)
				dos_enqueue_sdl_tap('y');
			if (PpcUi_Button(ctx, 920, 522, 76, 56, "N", PPC_COL_BORDER_HI) != 0U)
				dos_enqueue_sdl_tap('n');
		}
		else
		{
			PpcUi_FillRoundRect(ctx, 12, 452, 1000, 140, 8, PPC_COL_SURFACE);
			PpcUi_DrawRoundRect(ctx, 12, 452, 1000, 140, 8, PPC_COL_BORDER);
			draw_kbd_row(ctx, 46, 460, "1234567890:\\", 12, 74);
			draw_kbd_row(ctx, 84, 493, "QWERTYUIOP", 10, 82);
			draw_kbd_row(ctx, 84, 526, "ASDFGHJKL-", 10, 82);
			draw_kbd_row(ctx, 20, 559, "ZXCVBNM.", 8, 68);
			if (PpcUi_Button(ctx, 602, 559, 108, 29, "SPACE", PPC_COL_BORDER_HI) != 0U)
				PpcAppDos_InjectAscii(' ');
			if (PpcUi_Button(ctx, 714, 559, 68, 29, "BS", PPC_COL_ORANGE) != 0U)
				PpcAppDos_InjectAscii(0x08U);
			if (PpcUi_Button(ctx, 786, 559, 72, 29, "TAB", PPC_COL_CYAN) != 0U)
				PpcAppDos_InjectAscii('\t');
			if (PpcUi_Button(ctx, 862, 559, 138, 29, "ENTER", PPC_COL_GREEN) != 0U)
				PpcAppDos_InjectAscii('\r');
		}

		s_term_dirty = 1U;
	}
	else if (s_gfx_mode == DOS_GFX_CGA)
	{
		/* Keep D-pad hold state updated on non-full-redraw frames too */
		draw_hold_btn(ctx, 24,  522, 82, 56, "LEFT",  PPC_COL_CYAN,   0U, 0x0114U);
		draw_hold_btn(ctx, 114, 522, 82, 56, "UP",    PPC_COL_CYAN,   1U, 0x0111U);
		draw_hold_btn(ctx, 204, 522, 82, 56, "DOWN",  PPC_COL_CYAN,   2U, 0x0112U);
		draw_hold_btn(ctx, 294, 522, 82, 56, "RIGHT", PPC_COL_CYAN,   3U, 0x0113U);
		draw_hold_btn(ctx, 412, 522, 110, 56, "SPACE", PPC_COL_ORANGE, 4U, 0x0020U);
		draw_hold_btn(ctx, 530, 522, 86,  56, "ALT",   PPC_COL_YELLOW, 5U, 0x0533U);
	}

	if ((s_gfx_mode == DOS_GFX_CGA) && (s_mem != 0))
	{
		draw_dos_cga(ctx->fb);
		PpcHalDisp_AddDirtyRect(80, 94, 640, 400);
	}
	else if ((s_gfx_mode == DOS_GFX_HERC) && (s_mem != 0))
	{
		draw_dos_herc(ctx->fb);
		PpcHalDisp_AddDirtyRect(40, 95, 720, 348);
	}
	else if (s_term_dirty != 0U)
	{
		draw_dos_text(ctx->fb);
		PpcHalDisp_AddDirtyRect(DOS_TXT_X, DOS_TXT_Y, DOS_TXT_COLS * DOS_TXT_CW, DOS_TXT_ROWS * DOS_TXT_CH);
		s_term_dirty = 0U;
	}

	if ((full_redraw != 0U) || (s_last_tel_ms == 0UL) || ((now_ms - s_last_tel_ms) >= 250UL))
	{
		s_last_tel_ms = now_ms;
		PpcUi_FillRect(ctx, 804, 356, 200, 82, PPC_COL_SURFACE);
		if ((s_state >= DSTATE_LINK) && (s_state <= DSTATE_CLOSE_HD))
		{
			st_txt = "LOAD"; st_col = PPC_COL_YELLOW;
		}
		else if (s_state == DSTATE_RUN)
		{
			st_txt = "RUN"; st_col = PPC_COL_GREEN;
		}
		else if (s_state == DSTATE_ERR)
		{
			st_txt = "ERR"; st_col = PPC_COL_RED;
		}
		else
		{
			st_txt = "HALT"; st_col = PPC_COL_MUTED;
		}
		mode_txt = (s_gfx_mode == DOS_GFX_CGA) ? "CGA" : ((s_gfx_mode == DOS_GFX_HERC) ? "HERC" : "TXT80");
		draw_kv_small(ctx, 808, 358, 192, "STATE", st_txt, st_col);
		draw_kv_small(ctx, 808, 378, 192, "MODE", mode_txt, PPC_COL_CYAN);
		snprintf(buf, sizeof(buf), "%lu", (unsigned long)(s_kips + 0.5f));
		draw_kv_small(ctx, 808, 398, 192, "KIPS", buf, PPC_COL_ORANGE);
		draw_kv_small(ctx, 808, 418, 192, "RAM", (s_hd_buf != 0) ? "1.1M+HD" : "1.1M", PPC_COL_TEXT);
		PpcHalDisp_AddDirtyRect(804, 356, 200, 82);
	}
}

void PpcAppDos_PublishTelemetry(void)
{
	gPpcUi.DosState = s_state;
	gPpcUi.DosGfxMode = s_gfx_mode;
	gPpcUi.DosKips = s_kips;
}

void PpcAppDos_Exit(void)
{
	if (s_mem != 0) { free(s_mem); s_mem = 0; }
	if (s_io_ports != 0) { free(s_io_ports); s_io_ports = 0; }
	if (s_bios_buf != 0) { free(s_bios_buf); s_bios_buf = 0; }
	if (s_fd_buf != 0) { free(s_fd_buf); s_fd_buf = 0; }
	if (s_hd_buf != 0) { free(s_hd_buf); s_hd_buf = 0; }
	s_regs8 = 0;
	s_regs16 = 0;
	s_bios_len = 0UL;
	s_fd_len = 0UL;
	s_hd_len = 0UL;
	s_state = DSTATE_IDLE;
}
