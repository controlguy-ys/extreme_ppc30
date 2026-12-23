/*
 * PPC30-BareOS v1.0 - Standalone bare-metal ARMv7-A demo OS for TI AM335x.
 * MIT License. Runs 100% in DDR3 RAM with zero RTOS, zero flash writes,
 * live DMTimer2 1000 Hz IRQs, 1024x600 LCDC DMA output, AM335x CPSW CPDMA
 * UDP broadcast telemetry beacon (:4444), and automatic PRM_RSTCTRL warm
 * reset back to stock runtime.
 */

typedef unsigned char uint8_t;
typedef signed char int8_t;
typedef unsigned short uint16_t;
typedef signed short int16_t;
typedef unsigned long uint32_t;
typedef signed long int32_t;

#define LCD_W 1024U
#define LCD_H 600U
#define LCD_FB_BYTES (LCD_W * LCD_H * 4U)

#define BARE_L1_PA 0x8E100000UL
#define BARE_BACK_FB_PA 0x8E200000UL
#define BARE_TX_BUF_PA 0x8E500000UL
#define BARE_TX_DESC_PA 0x8E501000UL

#define BARE_MAGIC_BOOT 0xB4AE0501UL
#define BARE_MAGIC_EARLY 0xB4AE0006UL
#define BARE_MAGIC_DONE 0xB4AE0501UL

/* TI AM335x physical register addresses */
#define CM_PER_CPGMAC0_CLKCTRL 0x44E00014UL
#define CM_PER_TIMER2_CLKCTRL 0x44E00080UL
#define CM_WKUP_WDT1_CLKCTRL 0x44E004D4UL
#define CLKSEL_TIMER2_CLK 0x44E00508UL
#define CM_RTC_RTC_CLKCTRL 0x44E00800UL
#define CM_RTC_CLKSTCTRL 0x44E00804UL
#define PRM_RSTCTRL 0x44E00F00UL

#define WDT1_BASE 0x44E35000UL
#define WDT1_WWPS (WDT1_BASE + 0x34UL)
#define WDT1_WSPR (WDT1_BASE + 0x48UL)

#define RTC_BASE 0x44E3E000UL
#define RTC_SCRATCH0 (RTC_BASE + 0x60UL)
#define RTC_SCRATCH1 (RTC_BASE + 0x64UL)
#define RTC_SCRATCH2 (RTC_BASE + 0x68UL)
#define RTC_KICK0R (RTC_BASE + 0x6CUL)
#define RTC_KICK1R (RTC_BASE + 0x70UL)

#define DMTIMER2_BASE 0x48040000UL
#define DMTIMER2_IRQSTATUS (DMTIMER2_BASE + 0x28UL)
#define DMTIMER2_IRQENABLE_SET (DMTIMER2_BASE + 0x2CUL)
#define DMTIMER2_TCLR (DMTIMER2_BASE + 0x38UL)
#define DMTIMER2_TCRR (DMTIMER2_BASE + 0x3CUL)
#define DMTIMER2_TLDR (DMTIMER2_BASE + 0x40UL)
#define DMTIMER2_TSICR (DMTIMER2_BASE + 0x54UL)

#define INTC_BASE 0x48200000UL
#define INTC_SIR_IRQ (INTC_BASE + 0x40UL)
#define INTC_CONTROL (INTC_BASE + 0x48UL)
#define INTC_MIR_SET0 (INTC_BASE + 0x8CUL)
#define INTC_MIR_SET1 (INTC_BASE + 0xACUL)
#define INTC_MIR_SET2 (INTC_BASE + 0xCCUL)
#define INTC_MIR_SET3 (INTC_BASE + 0xECUL)
#define INTC_MIR_CLEAR2 (INTC_BASE + 0xC8UL)
#define INTC_ILR68 (INTC_BASE + 0x210UL)

#define LCDC_BASE 0x4830E000UL
#define LCDC_PID (LCDC_BASE + 0x00UL)
#define LCDC_FB0_BASE (LCDC_BASE + 0x44UL)

#define CPSW_CPDMA_TX_CTRL 0x4A100804UL
#define CPSW_CPDMA_TX_TEARDOWN 0x4A100808UL
#define CPSW_CPDMA_RX_CTRL 0x4A100814UL
#define CPSW_CPDMA_TX_INTMASK_CLR 0x4A10088CUL
#define CPSW_CPDMA_RX_INTMASK_CLR 0x4A1008ACUL
#define CPSW_CPDMA_DMA_INTMASK_CLR 0x4A1008BCUL
#define CPSW_TX0_HDP 0x4A100A00UL
#define CPSW_TX0_CP 0x4A100A40UL
#define CTRL_MAC_ID0_LO 0x44E10630UL
#define CTRL_MAC_ID0_HI 0x44E10634UL

#define BARE_UDP_PORT 4444U

/* Colors: 32-bpp BGRA (0xFFRRGGBB in LE memory) */
#define COL_BG 0xFF070B14UL
#define COL_CARD 0xFF0E1626UL
#define COL_CARD2 0xFF132038UL
#define COL_BORDER 0xFF233859UL
#define COL_TEXT 0xFFE6EEF8UL
#define COL_MUTED 0xFF7B93B3UL
#define COL_CYAN 0xFF00E5FFUL
#define COL_GREEN 0xFF22E58BUL
#define COL_ORANGE 0xFFFF9830UL
#define COL_RED 0xFFFF4D5AUL
#define COL_YELLOW 0xFFFFD84DUL

typedef struct
{
	uint32_t magic;
	uint32_t fb_pa;
	uint32_t orig_cpsr;
	uint32_t orig_sctlr;
	uint32_t orig_auxcr;
	uint32_t orig_ttbr0;
	uint32_t orig_vbar;
	uint32_t orig_midr;
	uint32_t hold_seconds;
	uint32_t reserved[7];
} bare_boot_info_t;

extern void bare_burst_copy64(void *dst, const void *src, uint32_t n_bytes);

static volatile uint32_t g_irq_ms = 0UL;
static volatile uint32_t g_rtc_ready = 0UL;
static uint32_t g_cpsw_ready = 0UL;
static uint32_t g_udp_sent = 0UL;

static inline uint32_t mmio_read(uint32_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline void mmio_write(uint32_t addr, uint32_t val)
{
	*(volatile uint32_t *)addr = val;
}

static inline uint32_t read_cpsr(void)
{
	uint32_t v;
	__asm__ volatile ("mrs %0, cpsr" : "=r" (v));
	return v;
}

static inline uint32_t read_midr(void)
{
	uint32_t v;
	__asm__ volatile ("mrc p15, 0, %0, c0, c0, 0" : "=r" (v));
	return v;
}

static inline uint32_t read_sctlr(void)
{
	uint32_t v;
	__asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (v));
	return v;
}

static inline uint32_t read_ttbr0(void)
{
	uint32_t v;
	__asm__ volatile ("mrc p15, 0, %0, c2, c0, 0" : "=r" (v));
	return v;
}

static inline uint32_t read_vbar(void)
{
	uint32_t v;
	__asm__ volatile ("mrc p15, 0, %0, c12, c0, 0" : "=r" (v));
	return v;
}

static void rtc_enable_and_stamp(uint32_t s0, uint32_t s1, uint32_t s2)
{
	uint32_t tries;
	mmio_write(CM_RTC_CLKSTCTRL, 0x2UL);
	mmio_write(CM_RTC_RTC_CLKCTRL, 0x2UL);
	for (tries = 0UL; tries < 100000UL; tries++)
	{
		if ((mmio_read(CM_RTC_RTC_CLKCTRL) & 0x30000UL) == 0UL)
		{
			g_rtc_ready = 1UL;
			break;
		}
	}
	if (g_rtc_ready != 0UL)
	{
		mmio_write(RTC_KICK0R, 0x83E70B13UL);
		mmio_write(RTC_KICK1R, 0x95A4F1E0UL);
		mmio_write(RTC_SCRATCH0, s0);
		mmio_write(RTC_SCRATCH1, s1);
		mmio_write(RTC_SCRATCH2, s2);
		__asm__ volatile ("dsb; isb" : : : "memory");
	}
}

static void trigger_warm_reset(void)
{
	__asm__ volatile ("cpsid aif; dsb; isb" : : : "memory");
	mmio_write(PRM_RSTCTRL, 0x00000001UL);
	__asm__ volatile ("dsb; isb" : : : "memory");
	for (;;)
	{
		__asm__ volatile ("wfi");
	}
}

void bare_fault_reboot(uint32_t code, uint32_t lr_val)
{
	rtc_enable_and_stamp(0xDEAD0000UL | (code & 0xFFFFUL), lr_val, g_irq_ms);
	trigger_warm_reset();
}

void bare_irq_dispatch(void)
{
	uint32_t irq_num = mmio_read(INTC_SIR_IRQ) & 0x7FUL;
	if (irq_num == 68UL)
	{
		mmio_write(DMTIMER2_IRQSTATUS, 0x2UL);
		g_irq_ms++;
	}
	mmio_write(INTC_CONTROL, 0x1UL);
	__asm__ volatile ("dsb" : : : "memory");
}

static void wdt1_disable_safe(void)
{
	uint32_t clk = mmio_read(CM_WKUP_WDT1_CLKCTRL);
	uint32_t i;
	if (((clk & 0x3UL) != 0UL) && ((clk & 0x30000UL) == 0UL))
	{
		mmio_write(WDT1_WSPR, 0xAAAAUL);
		for (i = 0UL; i < 100000UL; i++)
		{
			if ((mmio_read(WDT1_WWPS) & 0x10UL) == 0UL)
			{
				break;
			}
		}
		mmio_write(WDT1_WSPR, 0x5555UL);
		for (i = 0UL; i < 100000UL; i++)
		{
			if ((mmio_read(WDT1_WWPS) & 0x10UL) == 0UL)
			{
				break;
			}
		}
	}
}

static void cpsw_quiesce_safe(void)
{
	uint32_t clk = mmio_read(CM_PER_CPGMAC0_CLKCTRL);
	g_cpsw_ready = 0UL;
	if ((clk & 0x30003UL) == 0x2UL)
	{
		volatile uint32_t *desc = (volatile uint32_t *)BARE_TX_DESC_PA;
		uint32_t cp;
		uint32_t i;

		mmio_write(CPSW_CPDMA_RX_CTRL, 0UL);
		mmio_write(CPSW_CPDMA_TX_INTMASK_CLR, 0xFFUL);
		mmio_write(CPSW_CPDMA_RX_INTMASK_CLR, 0xFFUL);
		mmio_write(CPSW_CPDMA_DMA_INTMASK_CLR, 0x3UL);
		mmio_write(CPSW_CPDMA_TX_CTRL, 1UL);

		for (i = 0UL; i < 200000UL; i++)
		{
			cp = mmio_read(CPSW_TX0_CP);
			if (cp != 0UL)
			{
				mmio_write(CPSW_TX0_CP, cp);
			}
			if (mmio_read(CPSW_TX0_HDP) == 0UL)
			{
				break;
			}
		}
		if (mmio_read(CPSW_TX0_HDP) != 0UL)
		{
			mmio_write(CPSW_CPDMA_TX_TEARDOWN, 0UL);
			for (i = 0UL; i < 200000UL; i++)
			{
				if (mmio_read(CPSW_TX0_CP) == 0xFFFFFFFCUL)
				{
					mmio_write(CPSW_TX0_CP, 0xFFFFFFFCUL);
					break;
				}
			}
		}
		cp = mmio_read(CPSW_TX0_CP);
		if (cp != 0UL)
		{
			mmio_write(CPSW_TX0_CP, cp);
		}
		desc[0] = 0UL;
		desc[1] = 0UL;
		desc[2] = 0UL;
		desc[3] = 0UL;
		__asm__ volatile ("dsb; isb" : : : "memory");
		g_cpsw_ready = 1UL;
	}
}

static uint16_t ipv4_checksum(const uint8_t *hdr)
{
	uint32_t sum = 0UL;
	uint32_t i;
	for (i = 0UL; i < 20UL; i += 2UL)
	{
		sum += ((uint32_t)hdr[i] << 8) | (uint32_t)hdr[i + 1UL];
	}
	while ((sum >> 16) != 0UL)
	{
		sum = (sum & 0xFFFFUL) + (sum >> 16);
	}
	return (uint16_t)(~sum & 0xFFFFUL);
}

static uint32_t cpsw_wait_tx_idle(uint32_t max_loops)
{
	volatile uint32_t *desc = (volatile uint32_t *)BARE_TX_DESC_PA;
	uint32_t i;
	for (i = 0UL; i < max_loops; i++)
	{
		uint32_t cp = mmio_read(CPSW_TX0_CP);
		if (cp != 0UL)
		{
			mmio_write(CPSW_TX0_CP, cp);
		}
		if ((mmio_read(CPSW_TX0_HDP) == 0UL) && ((desc[3] & 0x20000000UL) == 0UL))
		{
			return 1UL;
		}
	}
	return 0UL;
}

static void cpsw_send_udp_beacon(const char *msg, uint32_t msg_len)
{
	volatile uint8_t *pkt = (volatile uint8_t *)BARE_TX_BUF_PA;
	volatile uint32_t *desc = (volatile uint32_t *)BARE_TX_DESC_PA;
	uint8_t ip_hdr[20];
	uint8_t mac[6];
	uint32_t mac_lo;
	uint32_t mac_hi;
	uint32_t ip_total_len;
	uint32_t udp_len;
	uint32_t frame_len;
	uint32_t i;
	uint16_t csum;
	uint32_t all_zero = 1UL;
	uint32_t all_ff = 1UL;
	static uint16_t s_ip_id = 1U;

	if (g_cpsw_ready == 0UL)
	{
		return;
	}
	if (msg_len > 220UL)
	{
		msg_len = 220UL;
	}
	if (cpsw_wait_tx_idle(50000UL) == 0UL)
	{
		return;
	}

	udp_len = 8UL + msg_len;
	ip_total_len = 20UL + udp_len;
	frame_len = 14UL + ip_total_len;
	if (frame_len < 60UL)
	{
		frame_len = 60UL;
	}

	/* Read source MAC from AM335x Control Module MAC_ID0_LO/HI */
	mac_lo = mmio_read(CTRL_MAC_ID0_LO);
	mac_hi = mmio_read(CTRL_MAC_ID0_HI);
	mac[0] = (uint8_t)((mac_hi >> 0) & 0xFFUL);
	mac[1] = (uint8_t)((mac_hi >> 8) & 0xFFUL);
	mac[2] = (uint8_t)((mac_hi >> 16) & 0xFFUL);
	mac[3] = (uint8_t)((mac_hi >> 24) & 0xFFUL);
	mac[4] = (uint8_t)((mac_lo >> 0) & 0xFFUL);
	mac[5] = (uint8_t)((mac_lo >> 8) & 0xFFUL);
	for (i = 0UL; i < 6UL; i++)
	{
		if (mac[i] != 0x00U) all_zero = 0UL;
		if (mac[i] != 0xFFU) all_ff = 0UL;
	}
	if ((all_zero != 0UL) || (all_ff != 0UL))
	{
		mac[0] = 0x02U; mac[1] = 0x42U; mac[2] = 0x50U;
		mac[3] = 0x50U; mac[4] = 0x43U; mac[5] = 0x30U;
	}

	/* Ethernet header: dst broadcast, src device MAC */
	pkt[0] = 0xFFU; pkt[1] = 0xFFU; pkt[2] = 0xFFU;
	pkt[3] = 0xFFU; pkt[4] = 0xFFU; pkt[5] = 0xFFU;
	pkt[6] = mac[0]; pkt[7] = mac[1]; pkt[8] = mac[2];
	pkt[9] = mac[3]; pkt[10] = mac[4]; pkt[11] = mac[5];
	pkt[12] = 0x08U; pkt[13] = 0x00U;

	/* IPv4 header: 192.168.10.30 -> 192.168.10.255 (subnet broadcast), UDP (17), TTL 64 */
	ip_hdr[0] = 0x45U;
	ip_hdr[1] = 0x00U;
	ip_hdr[2] = (uint8_t)(ip_total_len >> 8);
	ip_hdr[3] = (uint8_t)(ip_total_len & 0xFFUL);
	ip_hdr[4] = (uint8_t)(s_ip_id >> 8);
	ip_hdr[5] = (uint8_t)(s_ip_id & 0xFFU);
	s_ip_id++;
	ip_hdr[6] = 0x00U;
	ip_hdr[7] = 0x00U;
	ip_hdr[8] = 64U;
	ip_hdr[9] = 17U;
	ip_hdr[10] = 0x00U;
	ip_hdr[11] = 0x00U;
	ip_hdr[12] = 192U; ip_hdr[13] = 168U; ip_hdr[14] = 10U; ip_hdr[15] = 30U;
	ip_hdr[16] = 192U; ip_hdr[17] = 168U; ip_hdr[18] = 10U; ip_hdr[19] = 255U;
	csum = ipv4_checksum(ip_hdr);
	ip_hdr[10] = (uint8_t)(csum >> 8);
	ip_hdr[11] = (uint8_t)(csum & 0xFFU);
	for (i = 0UL; i < 20UL; i++)
	{
		pkt[14UL + i] = ip_hdr[i];
	}

	/* UDP header: 4444 -> 4444, checksum 0 (optional for IPv4) */
	pkt[34] = (uint8_t)(BARE_UDP_PORT >> 8);
	pkt[35] = (uint8_t)(BARE_UDP_PORT & 0xFFU);
	pkt[36] = (uint8_t)(BARE_UDP_PORT >> 8);
	pkt[37] = (uint8_t)(BARE_UDP_PORT & 0xFFU);
	pkt[38] = (uint8_t)(udp_len >> 8);
	pkt[39] = (uint8_t)(udp_len & 0xFFUL);
	pkt[40] = 0x00U;
	pkt[41] = 0x00U;

	for (i = 0UL; i < msg_len; i++)
	{
		pkt[42UL + i] = (uint8_t)msg[i];
	}
	for (i = 42UL + msg_len; i < frame_len; i++)
	{
		pkt[i] = 0x00U;
	}

	/* Dual-EMAC directed TX: SOP | EOP | OWNER | TO_PORT_EN (bit 20) | TO_PORT=1 (bit 16) */
	desc[0] = 0UL;
	desc[1] = BARE_TX_BUF_PA;
	desc[2] = frame_len & 0xFFFFUL;
	desc[3] = 0xE0110000UL | (frame_len & 0xFFFFUL);
	__asm__ volatile ("dsb; isb" : : : "memory");
	mmio_write(CPSW_TX0_HDP, BARE_TX_DESC_PA);
	__asm__ volatile ("dsb; isb" : : : "memory");
	g_udp_sent++;
}

static void mmu_enable_1to1(uint32_t fb_pa)
{
	uint32_t *l1 = (uint32_t *)BARE_L1_PA;
	uint32_t i;
	uint32_t fb_mb0 = fb_pa >> 20;
	uint32_t fb_mb1 = (fb_pa + 0x260000UL) >> 20;

	for (i = 0UL; i < 4096UL; i++)
	{
		if ((i >= 0x800UL) && (i < 0x900UL))
		{
			if (((i >= 0x8FBUL) && (i <= 0x8FFUL)) || ((i >= fb_mb0) && (i <= fb_mb1)) || (i == 0x8E5UL))
			{
				/* Normal Non-Cacheable for LCDC DMA framebuffer and CPSW TX buffer */
				l1[i] = (i << 20) | 0x1C02UL;
			}
			else
			{
				/* Normal WBWA cacheable for BareOS code, stack, and backbuffer */
				l1[i] = (i << 20) | 0x1C0EUL;
			}
		}
		else
		{
			/* Strongly-Ordered Device, XN=1 */
			l1[i] = (i << 20) | 0x0C12UL;
		}
	}

	__asm__ volatile (
		"dsb\n\t"
		"mvn r0, #0\n\t"
		"mcr p15, 0, r0, c3, c0, 0\n\t"
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c2, c0, 2\n\t"
		"mcr p15, 0, %0, c2, c0, 0\n\t"
		"mcr p15, 0, r0, c8, c7, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 6\n\t"
		"dsb\n\t"
		"isb\n\t"
		"mrc p15, 0, r0, c1, c0, 0\n\t"
		"orr r0, r0, #0x00001000\n\t"
		"orr r0, r0, #0x00000800\n\t"
		"orr r0, r0, #0x00000005\n\t"
		"mcr p15, 0, r0, c1, c0, 0\n\t"
		"dsb\n\t"
		"isb\n\t"
		:
		: "r" (BARE_L1_PA)
		: "r0", "memory"
	);
}

static void dmtimer2_init_1khz(void)
{
	uint32_t i;
	mmio_write(CM_PER_TIMER2_CLKCTRL, 0x2UL);
	for (i = 0UL; i < 100000UL; i++)
	{
		if ((mmio_read(CM_PER_TIMER2_CLKCTRL) & 0x30000UL) == 0UL)
		{
			break;
		}
	}
	/* 24 MHz CLK_M_OSC -> -24000 ticks = 1.000 ms overflow */
	mmio_write(CLKSEL_TIMER2_CLK, 0x1UL);
	mmio_write(DMTIMER2_TSICR, 0x0UL);
	mmio_write(DMTIMER2_TCLR, 0x0UL);
	mmio_write(DMTIMER2_TLDR, 0xFFFFA240UL);
	mmio_write(DMTIMER2_TCRR, 0xFFFFA240UL);
	mmio_write(DMTIMER2_IRQSTATUS, 0x7UL);
	mmio_write(DMTIMER2_IRQENABLE_SET, 0x2UL);
	mmio_write(INTC_ILR68, 0x0UL);
	mmio_write(INTC_MIR_CLEAR2, (1UL << 4));
	mmio_write(DMTIMER2_TCLR, 0x3UL);
	__asm__ volatile ("cpsie i" : : : "memory");
}

/* Compact 5x7 ASCII font (32..95, uppercase + digits + symbols; lowercase mapped to upper) */
static const uint8_t s_font5x7[64][5] = {
	{0x00,0x00,0x00,0x00,0x00}, /* ' ' */
	{0x00,0x00,0x5F,0x00,0x00}, /* '!' */
	{0x00,0x07,0x00,0x07,0x00}, /* '"' */
	{0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
	{0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
	{0x23,0x13,0x08,0x64,0x62}, /* '%' */
	{0x36,0x49,0x55,0x22,0x50}, /* '&' */
	{0x00,0x05,0x03,0x00,0x00}, /* ''' */
	{0x00,0x1C,0x22,0x41,0x00}, /* '(' */
	{0x00,0x41,0x22,0x1C,0x00}, /* ')' */
	{0x14,0x08,0x3E,0x08,0x14}, /* '*' */
	{0x08,0x08,0x3E,0x08,0x08}, /* '+' */
	{0x00,0x50,0x30,0x00,0x00}, /* ',' */
	{0x08,0x08,0x08,0x08,0x08}, /* '-' */
	{0x00,0x60,0x60,0x00,0x00}, /* '.' */
	{0x20,0x10,0x08,0x04,0x02}, /* '/' */
	{0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
	{0x00,0x42,0x7F,0x40,0x00}, /* '1' */
	{0x42,0x61,0x51,0x49,0x46}, /* '2' */
	{0x21,0x41,0x45,0x4B,0x31}, /* '3' */
	{0x18,0x14,0x12,0x7F,0x10}, /* '4' */
	{0x27,0x45,0x45,0x45,0x39}, /* '5' */
	{0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
	{0x01,0x71,0x09,0x05,0x03}, /* '7' */
	{0x36,0x49,0x49,0x49,0x36}, /* '8' */
	{0x06,0x49,0x49,0x29,0x1E}, /* '9' */
	{0x00,0x36,0x36,0x00,0x00}, /* ':' */
	{0x00,0x56,0x36,0x00,0x00}, /* ';' */
	{0x08,0x14,0x22,0x41,0x00}, /* '<' */
	{0x14,0x14,0x14,0x14,0x14}, /* '=' */
	{0x00,0x41,0x22,0x14,0x08}, /* '>' */
	{0x02,0x01,0x51,0x09,0x06}, /* '?' */
	{0x32,0x49,0x79,0x41,0x3E}, /* '@' */
	{0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
	{0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
	{0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
	{0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
	{0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
	{0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
	{0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
	{0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
	{0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
	{0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
	{0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
	{0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
	{0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
	{0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
	{0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
	{0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
	{0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
	{0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
	{0x46,0x49,0x49,0x49,0x31}, /* 'S' */
	{0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
	{0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
	{0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
	{0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
	{0x63,0x14,0x08,0x14,0x63}, /* 'X' */
	{0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
	{0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
	{0x00,0x7F,0x41,0x41,0x00}, /* '[' */
	{0x02,0x04,0x08,0x10,0x20}, /* '\' */
	{0x00,0x41,0x41,0x7F,0x00}, /* ']' */
	{0x04,0x02,0x01,0x02,0x04}, /* '^' */
	{0x40,0x40,0x40,0x40,0x40}  /* '_' */
};

/* 256-entry sine LUT scaled by 1024 */
static const int16_t s_sin256[256] = {
	0,25,50,75,100,125,150,175,200,224,249,273,297,321,344,368,
	391,414,437,460,482,504,526,547,568,589,609,629,649,668,687,706,
	724,741,759,776,792,808,823,838,852,866,879,892,904,915,926,937,
	946,955,964,972,979,986,992,997,1002,1006,1010,1013,1016,1018,1019,1020,
	1020,1020,1019,1018,1016,1013,1010,1006,1002,997,992,986,979,972,964,955,
	946,937,926,915,904,892,879,866,852,838,823,808,792,776,759,741,
	724,706,687,668,649,629,609,589,568,547,526,504,482,460,437,414,
	391,368,344,321,297,273,249,224,200,175,150,125,100,75,50,25,
	0,-25,-50,-75,-100,-125,-150,-175,-200,-224,-249,-273,-297,-321,-344,-368,
	-391,-414,-437,-460,-482,-504,-526,-547,-568,-589,-609,-629,-649,-668,-687,-706,
	-724,-741,-759,-776,-792,-808,-823,-838,-852,-866,-879,-892,-904,-915,-926,-937,
	-946,-955,-964,-972,-979,-986,-992,-997,-1002,-1006,-1010,-1013,-1016,-1018,-1019,-1020,
	-1020,-1020,-1019,-1018,-1016,-1013,-1010,-1006,-1002,-997,-992,-986,-979,-972,-964,-955,
	-946,-937,-926,-915,-904,-892,-879,-866,-852,-838,-823,-808,-792,-776,-759,-741,
	-724,-706,-687,-668,-649,-629,-609,-589,-568,-547,-526,-504,-482,-460,-437,-414,
	-391,-368,-344,-321,-297,-273,-249,-224,-200,-175,-150,-125,-100,-75,-50,-25
};

static inline int32_t lut_sin(uint32_t a) { return s_sin256[a & 255U]; }
static inline int32_t lut_cos(uint32_t a) { return s_sin256[(a + 64U) & 255U]; }

static void fill_rect(uint32_t *fb, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t col)
{
	int32_t x0 = (x < 0) ? 0 : x;
	int32_t y0 = (y < 0) ? 0 : y;
	int32_t x1 = (x + w > (int32_t)LCD_W) ? (int32_t)LCD_W : (x + w);
	int32_t y1 = (y + h > (int32_t)LCD_H) ? (int32_t)LCD_H : (y + h);
	int32_t py, px;
	for (py = y0; py < y1; py++)
	{
		uint32_t *row = fb + (uint32_t)py * LCD_W;
		for (px = x0; px < x1; px++)
		{
			row[px] = col;
		}
	}
}

static void draw_rect(uint32_t *fb, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t col)
{
	fill_rect(fb, x, y, w, 1, col);
	fill_rect(fb, x, y + h - 1, w, 1, col);
	fill_rect(fb, x, y, 1, h, col);
	fill_rect(fb, x + w - 1, y, 1, h, col);
}

static void draw_line(uint32_t *fb, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t col)
{
	int32_t dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
	int32_t sx = (x0 < x1) ? 1 : -1;
	int32_t dy = (y1 > y0) ? (y0 - y1) : (y1 - y0);
	int32_t sy = (y0 < y1) ? 1 : -1;
	int32_t err = dx + dy;
	int32_t guard = 0;

	while (guard++ < 1400)
	{
		if (((uint32_t)x0 < LCD_W) && ((uint32_t)y0 < LCD_H))
		{
			fb[(uint32_t)y0 * LCD_W + (uint32_t)x0] = col;
			if ((uint32_t)(y0 + 1) < LCD_H)
			{
				fb[(uint32_t)(y0 + 1) * LCD_W + (uint32_t)x0] = col;
			}
		}
		if ((x0 == x1) && (y0 == y1)) break;
		{
			int32_t e2 = err << 1;
			if (e2 >= dy) { err += dy; x0 += sx; }
			if (e2 <= dx) { err += dx; y0 += sy; }
		}
	}
}

static void draw_char(uint32_t *fb, int32_t x, int32_t y, char c, uint32_t s, uint32_t col)
{
	uint32_t idx;
	uint32_t cx, cy;
	if ((c >= 'a') && (c <= 'z')) c = (char)(c - 32);
	if ((c < 32) || (c > 95)) c = ' ';
	idx = (uint32_t)(c - 32);
	for (cx = 0U; cx < 5U; cx++)
	{
		uint8_t bits = s_font5x7[idx][cx];
		for (cy = 0U; cy < 7U; cy++)
		{
			if ((bits & (1U << cy)) != 0U)
			{
				fill_rect(fb, x + (int32_t)(cx * s), y + (int32_t)(cy * s), (int32_t)s, (int32_t)s, col);
			}
		}
	}
}

static void draw_text(uint32_t *fb, int32_t x, int32_t y, const char *txt, uint32_t s, uint32_t col)
{
	int32_t cx = x;
	while (*txt != '\0')
	{
		draw_char(fb, cx, y, *txt++, s, col);
		cx += (int32_t)(6U * s);
	}
}

static void fmt_hex8(char *out, uint32_t val)
{
	static const char hex[] = "0123456789ABCDEF";
	int i;
	out[0] = '0';
	out[1] = 'X';
	for (i = 0; i < 8; i++)
	{
		out[2 + i] = hex[(val >> ((7 - i) * 4)) & 0xFU];
	}
	out[10] = '\0';
}

static void fmt_u32(char *out, uint32_t val)
{
	char tmp[12];
	int i = 0, j = 0;
	if (val == 0UL)
	{
		out[0] = '0';
		out[1] = '\0';
		return;
	}
	while ((val != 0UL) && (i < 11))
	{
		tmp[i++] = (char)('0' + (val % 10UL));
		val /= 10UL;
	}
	while (i > 0)
	{
		out[j++] = tmp[--i];
	}
	out[j] = '\0';
}

static void draw_kv(uint32_t *fb, int32_t x, int32_t y, const char *k, const char *v, uint32_t vc)
{
	draw_text(fb, x, y, k, 2U, COL_MUTED);
	draw_text(fb, x + 210, y, v, 2U, vc);
}

static uint32_t append_str(char *dst, uint32_t pos, uint32_t cap, const char *s)
{
	while ((*s != '\0') && (pos + 1UL < cap))
	{
		dst[pos++] = *s++;
	}
	dst[pos] = '\0';
	return pos;
}

static uint32_t append_hex8(char *dst, uint32_t pos, uint32_t cap, uint32_t v)
{
	char tmp[12];
	fmt_hex8(tmp, v);
	return append_str(dst, pos, cap, tmp);
}

static uint32_t append_u32(char *dst, uint32_t pos, uint32_t cap, uint32_t v)
{
	char tmp[12];
	fmt_u32(tmp, v);
	return append_str(dst, pos, cap, tmp);
}

static void emit_beacon(
	const char *tag,
	uint32_t midr,
	uint32_t cpsr,
	uint32_t vbar,
	uint32_t ar6_vbar,
	uint32_t ttbr0,
	uint32_t lcdc_pid,
	uint32_t fb_pa,
	uint32_t ms,
	uint32_t frames,
	uint32_t fps
)
{
	char msg[240];
	uint32_t p = 0UL;
	p = append_str(msg, p, sizeof(msg), "PPC30-BAREOS v1.0 TAG=");
	p = append_str(msg, p, sizeof(msg), tag);
	p = append_str(msg, p, sizeof(msg), " MIDR=");
	p = append_hex8(msg, p, sizeof(msg), midr);
	p = append_str(msg, p, sizeof(msg), " CPSR=");
	p = append_hex8(msg, p, sizeof(msg), cpsr);
	p = append_str(msg, p, sizeof(msg), " VBAR=");
	p = append_hex8(msg, p, sizeof(msg), vbar);
	p = append_str(msg, p, sizeof(msg), " AR6_VBAR=");
	p = append_hex8(msg, p, sizeof(msg), ar6_vbar);
	p = append_str(msg, p, sizeof(msg), " TTBR0=");
	p = append_hex8(msg, p, sizeof(msg), ttbr0);
	p = append_str(msg, p, sizeof(msg), " LCDC=");
	p = append_hex8(msg, p, sizeof(msg), lcdc_pid);
	p = append_str(msg, p, sizeof(msg), " FB=");
	p = append_hex8(msg, p, sizeof(msg), fb_pa);
	p = append_str(msg, p, sizeof(msg), " MS=");
	p = append_u32(msg, p, sizeof(msg), ms);
	p = append_str(msg, p, sizeof(msg), " FRAMES=");
	p = append_u32(msg, p, sizeof(msg), frames);
	p = append_str(msg, p, sizeof(msg), " FPS=");
	p = append_u32(msg, p, sizeof(msg), fps);
	cpsw_send_udp_beacon(msg, p);
}

static uint32_t plasma_color(int32_t v)
{
	/* Map -4080..4080 to aerospace cyan/blue/amber gradient */
	uint32_t idx = (uint32_t)((v + 4096) >> 5) & 255U;
	uint32_t r = (uint32_t)(lut_sin(idx + 30U) + 1024) >> 4;
	uint32_t g = (uint32_t)(lut_sin(idx + 115U) + 1024) >> 4;
	uint32_t b = (uint32_t)(lut_sin(idx + 200U) + 1024) >> 4;
	if (r > 255U) r = 255U;
	if (g > 255U) g = 255U;
	if (b > 255U) b = 255U;
	return 0xFF000000UL | (r << 16) | (g << 8) | b;
}

static void render_plasma_and_cube(uint32_t *fb, int32_t ox, int32_t oy, int32_t w, int32_t h, uint32_t frame)
{
	int32_t py, px;
	uint32_t t1 = frame * 2U;
	uint32_t t2 = frame * 3U;

	/* 2x2 block plasma inside the 460x396 viewport for smooth 60 FPS */
	for (py = 0; py < h; py += 4)
	{
		int32_t sv = lut_sin((uint32_t)(py >> 1) + t1);
		uint32_t *r0 = fb + (uint32_t)(oy + py) * LCD_W + (uint32_t)ox;
		uint32_t *r1 = r0 + LCD_W;
		uint32_t *r2 = r1 + LCD_W;
		uint32_t *r3 = r2 + LCD_W;
		for (px = 0; px < w; px += 4)
		{
			int32_t v = sv + lut_sin((uint32_t)(px >> 1) + t2)
				+ lut_sin((uint32_t)((px + py) >> 2) - t1)
				+ lut_cos((uint32_t)((px - py) >> 2) + t2);
			uint32_t c = plasma_color(v);
			r0[px] = c; r0[px + 1] = c; r0[px + 2] = c; r0[px + 3] = c;
			r1[px] = c; r1[px + 1] = c; r1[px + 2] = c; r1[px + 3] = c;
			r2[px] = c; r2[px + 1] = c; r2[px + 2] = c; r2[px + 3] = c;
			r3[px] = c; r3[px + 1] = c; r3[px + 2] = c; r3[px + 3] = c;
		}
	}

	/* Rotating 3D wireframe cube overlay */
	{
		static const int8_t verts[8][3] = {
			{-1,-1,-1},{ 1,-1,-1},{ 1, 1,-1},{-1, 1,-1},
			{-1,-1, 1},{ 1,-1, 1},{ 1, 1, 1},{-1, 1, 1}
		};
		static const uint8_t edges[12][2] = {
			{0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}
		};
		int32_t sx[8], sy[8];
		int32_t cx = ox + (w >> 1);
		int32_t cy = oy + (h >> 1);
		int32_t sa = lut_sin(frame * 2U), ca = lut_cos(frame * 2U);
		int32_t sb = lut_sin(frame * 1U + 20U), cb = lut_cos(frame * 1U + 20U);
		uint32_t i;

		for (i = 0U; i < 8U; i++)
		{
			int32_t vx = (int32_t)verts[i][0] * 100;
			int32_t vy = (int32_t)verts[i][1] * 100;
			int32_t vz = (int32_t)verts[i][2] * 100;
			int32_t rx = (vx * ca - vz * sa) >> 10;
			int32_t rz = (vx * sa + vz * ca) >> 10;
			int32_t ry = (vy * cb - rz * sb) >> 10;
			int32_t rz2 = (vy * sb + rz * cb) >> 10;
			int32_t persp = 360 + rz2;
			sx[i] = cx + (rx * 280) / persp;
			sy[i] = cy + (ry * 280) / persp;
		}
		for (i = 0U; i < 12U; i++)
		{
			uint8_t a = edges[i][0];
			uint8_t b = edges[i][1];
			uint32_t ecol = (i < 4U) ? COL_CYAN : ((i < 8U) ? COL_YELLOW : COL_TEXT);
			draw_line(fb, sx[a], sy[a], sx[b], sy[b], ecol);
		}
	}
}

void bare_main(const bare_boot_info_t *boot)
{
	uint32_t *fb_back = (uint32_t *)BARE_BACK_FB_PA;
	uint32_t fb_pa;
	uint32_t lcdc_pid;
	uint32_t lcdc_fb0;
	uint32_t hold_s;
	uint32_t hold_ms;
	uint32_t orig_cpsr, orig_sctlr, orig_ttbr0, orig_vbar;
	uint32_t bare_cpsr, bare_sctlr, bare_ttbr0, bare_vbar, bare_midr;
	uint32_t frame = 0UL;
	uint32_t last_fps_ms = 0UL;
	uint32_t last_fps_frames = 0UL;
	uint32_t last_beacon_ms = 0UL;
	uint32_t fps = 0UL;
	char buf[32];

	/* 0. Breadcrumb 0xB4AE0003: entered bare_main */
	rtc_enable_and_stamp(0xB4AE0003UL, 0UL, 0UL);

	/* 1. Mask all AM335x INTC IRQs */
	mmio_write(INTC_MIR_SET0, 0xFFFFFFFFUL);
	mmio_write(INTC_MIR_SET1, 0xFFFFFFFFUL);
	mmio_write(INTC_MIR_SET2, 0xFFFFFFFFUL);
	mmio_write(INTC_MIR_SET3, 0xFFFFFFFFUL);
	mmio_write(INTC_CONTROL, 0x1UL);

	/* 2. Disable AM335x WDT1 and quiesce CPSW DMA */
	wdt1_disable_safe();
	cpsw_quiesce_safe();

	/* 3. Breadcrumb 0xB4AE0004: post WDT1 disable & CPSW quiesce */
	rtc_enable_and_stamp(0xB4AE0004UL, 0UL, 0UL);

	/* 4. Read AM335x LCDC PID and FB0 address directly */
	lcdc_pid = mmio_read(LCDC_PID);
	lcdc_fb0 = mmio_read(LCDC_FB0_BASE);
	if ((boot->fb_pa >= 0x80000000UL) && (boot->fb_pa < 0x90000000UL))
	{
		fb_pa = boot->fb_pa;
	}
	else
	{
		fb_pa = lcdc_fb0;
	}
	orig_cpsr = boot->orig_cpsr;
	orig_sctlr = boot->orig_sctlr;
	orig_ttbr0 = boot->orig_ttbr0;
	orig_vbar = boot->orig_vbar;
	hold_s = boot->hold_seconds;
	if (hold_s < 2UL) hold_s = 2UL;
	if (hold_s > 60UL) hold_s = 60UL;
	hold_ms = hold_s * 1000UL;

	/* 5. Install clean 1:1 MMU + L1/L2 WBWA cache + Non-Cacheable FB window */
	mmu_enable_1to1(fb_pa);
	rtc_enable_and_stamp(0xB4AE0005UL, 0UL, 0UL);

	/* 6. Start real hardware DMTimer2 1000 Hz IRQ tick (#68) */
	dmtimer2_init_1khz();
	rtc_enable_and_stamp(0xB4AE0006UL, 0UL, 0UL);

	bare_cpsr = read_cpsr();
	bare_sctlr = read_sctlr();
	bare_ttbr0 = read_ttbr0();
	bare_vbar = read_vbar();
	bare_midr = read_midr();

	emit_beacon("BOOT", bare_midr, bare_cpsr, bare_vbar, orig_vbar, bare_ttbr0, lcdc_pid, fb_pa, g_irq_ms, 0UL, 0UL);

	/* 7. Render loop (bounded by IRQ ms OR frame failsafe) */
	while (1)
	{
		uint32_t now_ms = g_irq_ms;
		uint32_t rem_ms;
		int32_t bar_w;

		if (now_ms >= hold_ms) break;
		if (frame >= (hold_s * 75UL)) break;

		if ((now_ms - last_fps_ms) >= 500UL)
		{
			uint32_t dm = now_ms - last_fps_ms;
			uint32_t df = frame - last_fps_frames;
			fps = (df * 1000UL) / dm;
			last_fps_ms = now_ms;
			last_fps_frames = frame;
		}
		if ((frame == 0UL) || ((now_ms - last_beacon_ms) >= 250UL))
		{
			emit_beacon("LIVE", bare_midr, bare_cpsr, bare_vbar, orig_vbar, bare_ttbr0, lcdc_pid, fb_pa, now_ms, frame, fps);
			last_beacon_ms = now_ms;
		}

		/* Background & Header */
		fill_rect(fb_back, 0, 0, (int32_t)LCD_W, (int32_t)LCD_H, COL_BG);
		fill_rect(fb_back, 16, 12, 992, 54, COL_CARD);
		draw_rect(fb_back, 16, 12, 992, 54, COL_CYAN);
		draw_text(fb_back, 32, 24, "PPC30-BAREOS V1.0", 3U, COL_CYAN);
		draw_text(fb_back, 360, 29, "BARE METAL ARMV7-A / ZERO RTOS", 2U, COL_TEXT);
		draw_text(fb_back, 790, 29, "B&R 4PPC30", 2U, COL_ORANGE);
		fmt_u32(buf, fps);
		draw_text(fb_back, 930, 29, buf, 2U, COL_GREEN);
		draw_text(fb_back, 968, 29, "FPS", 2U, COL_GREEN);

		/* Left Card: Live CPU / MMU / Hardware Proof Telemetry */
		fill_rect(fb_back, 16, 78, 504, 444, COL_CARD);
		draw_rect(fb_back, 16, 78, 504, 444, COL_BORDER);
		fill_rect(fb_back, 16, 78, 504, 34, COL_CARD2);
		draw_text(fb_back, 32, 88, "HARDWARE TELEMETRY (NO VXWORKS)", 2U, COL_CYAN);

		fmt_hex8(buf, bare_midr);  draw_kv(fb_back, 32, 126, "MIDR AM335X", buf, COL_TEXT);
		fmt_hex8(buf, bare_cpsr);  draw_kv(fb_back, 32, 154, "BARE CPSR", buf, COL_GREEN);
		fmt_hex8(buf, orig_cpsr);  draw_kv(fb_back, 32, 182, "AR6  CPSR", buf, COL_MUTED);
		fmt_hex8(buf, bare_sctlr); draw_kv(fb_back, 32, 210, "BARE SCTLR", buf, COL_GREEN);
		fmt_hex8(buf, orig_sctlr); draw_kv(fb_back, 32, 238, "AR6  SCTLR", buf, COL_MUTED);
		fmt_hex8(buf, bare_vbar);  draw_kv(fb_back, 32, 266, "BARE VBAR", buf, COL_CYAN);
		fmt_hex8(buf, orig_vbar);  draw_kv(fb_back, 32, 294, "AR6  VBAR", buf, COL_MUTED);
		fmt_hex8(buf, bare_ttbr0); draw_kv(fb_back, 32, 322, "BARE TTBR0", buf, COL_CYAN);
		fmt_hex8(buf, orig_ttbr0); draw_kv(fb_back, 32, 350, "AR6  TTBR0", buf, COL_MUTED);
		fmt_hex8(buf, lcdc_pid);   draw_kv(fb_back, 32, 378, "LCDC PID", buf, COL_ORANGE);
		fmt_hex8(buf, fb_pa);      draw_kv(fb_back, 32, 406, "LCDDMA FB0", buf, COL_ORANGE);
		fmt_u32(buf, now_ms);      draw_kv(fb_back, 32, 434, "TIMER2 IRQS", buf, COL_YELLOW);
		fmt_u32(buf, frame);       draw_kv(fb_back, 32, 462, "FRAMES", buf, COL_GREEN);
		fmt_u32(buf, g_udp_sent);
		draw_kv(fb_back, 32, 490, "UDP BEACONS", buf, g_cpsw_ready ? COL_GREEN : COL_RED);

		/* Right Card: 60 FPS Plasma + Rotating 3D Cube */
		fill_rect(fb_back, 532, 78, 476, 444, COL_CARD);
		draw_rect(fb_back, 532, 78, 476, 444, COL_BORDER);
		fill_rect(fb_back, 532, 78, 476, 34, COL_CARD2);
		draw_text(fb_back, 548, 88, "DIRECT LCDC DMA RENDERER", 2U, COL_ORANGE);
		render_plasma_and_cube(fb_back, 540, 118, 460, 396, frame);

		/* Bottom Countdown Bar */
		rem_ms = (hold_ms > now_ms) ? (hold_ms - now_ms) : 0UL;
		fill_rect(fb_back, 16, 534, 992, 54, COL_CARD);
		draw_rect(fb_back, 16, 534, 992, 54, COL_BORDER);
		bar_w = (int32_t)((rem_ms * 960UL) / hold_ms);
		if (bar_w > 0)
		{
			fill_rect(fb_back, 32, 566, bar_w, 12, COL_CYAN);
		}
		draw_text(fb_back, 32, 543, "AUTO WARM-RESET TO B&R AR6 (PRM_RSTCTRL 0X44E00F00) IN", 2U, COL_TEXT);
		fmt_u32(buf, (rem_ms + 999UL) / 1000UL);
		draw_text(fb_back, 710, 543, buf, 2U, COL_YELLOW);
		draw_text(fb_back, 748, 543, "SEC  (0 FLASH WRITES)", 2U, COL_GREEN);

		bare_burst_copy64((void *)fb_pa, fb_back, LCD_FB_BYTES);
		frame++;
	}

	/* 8. Final frame + REBOOT UDP beacon + RTC proof stamp + clean warm reset */
	{
		uint32_t end_ms = g_irq_ms;
		uint32_t avg_fps = (end_ms > 0UL) ? ((frame * 1000UL) / end_ms) : 0UL;
		fill_rect(fb_back, 220, 240, 584, 120, COL_CARD2);
		draw_rect(fb_back, 220, 240, 584, 120, COL_GREEN);
		draw_text(fb_back, 268, 274, "SENDING UDP :4444 REBOOT BEACON", 2U, COL_GREEN);
		draw_text(fb_back, 268, 308, "REBOOTING TO B&R AR6...", 2U, COL_CYAN);
		bare_burst_copy64((void *)fb_pa, fb_back, LCD_FB_BYTES);

		emit_beacon("REBOOT", bare_midr, bare_cpsr, bare_vbar, orig_vbar, bare_ttbr0, lcdc_pid, fb_pa, end_ms, frame, avg_fps);
		(void)cpsw_wait_tx_idle(200000UL);

		__asm__ volatile ("cpsid aif" : : : "memory");
		rtc_enable_and_stamp(
			BARE_MAGIC_DONE,
			end_ms,
			((avg_fps & 0xFFFFUL) << 16) | (frame & 0xFFFFUL)
		);
		trigger_warm_reset();
	}
}
