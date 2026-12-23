#include <stdio.h>
#include <string.h>
#include <bur/plctypes.h>
#include <bur/plc.h>
#include <Globaltyp.h>
#include <Globalvar.h>

#include "BareOsImage.h"

/*
 * Phase 2: Armed-only bare-metal ARMv7-A kexec loader + safe RTC scratch peek.
 * - Zero flash/eMMC writes; runs strictly in DDR3 RAM.
 * - NEVER auto-launches on boot (_INIT clears ArmMagic and LaunchCmd).
 * - Requires explicit two-key arming: ArmMagic == 0x42415245 && LaunchCmd == 1.
 * - LaunchCmd == 2 refreshes hardware probe and RTC_SCRATCH0..2 peek.
 */

#define BARE_ARM_MAGIC 0x42415245UL
#define BARE_BOOT_MAGIC 0xB4AE0501UL
#define BARE_STAGE_CAP 32768UL

unsigned long bur_heap_size = 0x10000UL;

typedef struct
{
	unsigned long magic;
	unsigned long fb_pa;
	unsigned long orig_cpsr;
	unsigned long orig_sctlr;
	unsigned long orig_auxcr;
	unsigned long orig_ttbr0;
	unsigned long orig_vbar;
	unsigned long orig_midr;
	unsigned long hold_seconds;
	unsigned long reserved[7];
} bare_boot_info_t;

#if defined(__arm__)
#define AR6_HAL_WDT_DEINIT_VA 0x004FB058UL

static unsigned long s_idmap_raw[8192] __attribute__((aligned(4096)));
static unsigned long s_tramp_l2[256] __attribute__((aligned(1024)));
static unsigned long s_tramp_page[1024] __attribute__((aligned(4096)));
static unsigned char s_bare_stage[BARE_STAGE_CAP] __attribute__((aligned(4096)));
static bare_boot_info_t s_boot_info __attribute__((aligned(64)));

/*
 * Position-independent ARM32 routines copied into s_tramp_page before execution.
 * No external branches, no stack accesses while TTBR0 is switched.
 */
__asm__ (
	".text\n\t"
	".arm\n\t"

	".align 4\n\t"
	".global bare_peek_rtc_start\n\t"
	".global bare_peek_rtc_end\n\t"
	"bare_peek_rtc_start:\n\t"
	/* r0=l1_pa, r1=out8 */
	"stmfd sp!, {r4-r11, lr}\n\t"
	"cpsid if\n\t"
	"mrc p15, 0, r8, c2, c0, 0\n\t"
	"mrc p15, 0, r9, c2, c0, 2\n\t"
	"mrc p15, 0, r10, c3, c0, 0\n\t"
	"mvn r2, #0\n\t"
	"mcr p15, 0, r2, c3, c0, 0\n\t"
	"mov r2, #0\n\t"
	"mcr p15, 0, r2, c2, c0, 2\n\t"
	"mcr p15, 0, r0, c2, c0, 0\n\t"
	"mcr p15, 0, r2, c8, c7, 0\n\t"
	"dsb\n\t"
	"isb\n\t"

	"ldr r3, =0x44E00800\n\t"
	"ldr r0, [r3]\n\t"
	"ldr r3, =0x44E00F08\n\t"
	"ldr r7, [r3]\n\t"
	"ldr r3, =0x00030003\n\t"
	"and r2, r0, r3\n\t"
	"cmp r2, #2\n\t"
	"bne 1f\n\t"
	"ldr r3, =0x44E3E060\n\t"
	"ldr r4, [r3, #0]\n\t"
	"ldr r5, [r3, #4]\n\t"
	"ldr r6, [r3, #8]\n\t"
	"b 2f\n\t"
	"1:\n\t"
	"ldr r3, =0x0000FFFF\n\t"
	"and r4, r0, r3\n\t"
	"orr r4, r4, #0xE0000000\n\t"
	"mov r5, #0\n\t"
	"mov r6, #0\n\t"
	"2:\n\t"
	"ldr r3, =0x44E004D4\n\t"
	"ldr r12, [r3]\n\t"
	"ldr r3, =0x00030003\n\t"
	"and r2, r12, r3\n\t"
	"cmp r2, #2\n\t"
	"bne 4f\n\t"
	"ldr r3, =0x44E35000\n\t"
	"ldr lr, [r3, #0x28]\n\t"
	"ldr r11, [r3, #0x2C]\n\t"
	"b 5f\n\t"
	"4:\n\t"
	"mov lr, #0\n\t"
	"mov r11, #0\n\t"
	"5:\n\t"

	"mcr p15, 0, r10, c3, c0, 0\n\t"
	"mcr p15, 0, r9, c2, c0, 2\n\t"
	"mcr p15, 0, r8, c2, c0, 0\n\t"
	"mov r2, #0\n\t"
	"mcr p15, 0, r2, c8, c7, 0\n\t"
	"dsb\n\t"
	"isb\n\t"
	"cpsie if\n\t"
	"str r4, [r1, #0]\n\t"
	"str r5, [r1, #4]\n\t"
	"str r6, [r1, #8]\n\t"
	"str r7, [r1, #12]\n\t"
	"str r12, [r1, #16]\n\t"
	"str lr, [r1, #20]\n\t"
	"str r11, [r1, #24]\n\t"
	"str r0, [r1, #28]\n\t"
	"ldmfd sp!, {r4-r11, pc}\n\t"
	".ltorg\n\t"
	"bare_peek_rtc_end:\n\t"

	".align 4\n\t"
	".global bare_kexec_tramp_start\n\t"
	".global bare_kexec_tramp_end\n\t"
	"bare_kexec_tramp_start:\n\t"
	/* r4=l1_pa, r5=tramp_pa, r6=stage_pa, r7=aligned_len, r8=boot_info_pa */
	"mov r4, r0\n\t"
	"mov r5, r1\n\t"
	"mov r6, r2\n\t"
	"mov r7, r3\n\t"
	"ldr r8, [sp, #0]\n\t"
	"cpsid aif\n\t"

	/* Clear SCTLR.C (2), SCTLR.Z (11), SCTLR.I (12); keep M=1 */
	"mrc p15, 0, r0, c1, c0, 0\n\t"
	"bic r0, r0, #0x00001000\n\t"
	"bic r0, r0, #0x00000800\n\t"
	"bic r0, r0, #0x00000004\n\t"
	"mcr p15, 0, r0, c1, c0, 0\n\t"
	"dsb\n\t"
	"isb\n\t"

	/* Clean & invalidate all D/U cache levels (L1 + integrated L2); preserves r4..r8 */
	"mrc p15, 1, r0, c0, c0, 1\n\t"
	"ands r3, r0, #0x07000000\n\t"
	"mov r3, r3, lsr #23\n\t"
	"beq 5f\n\t"
	"mov r10, #0\n\t"
	"1:\n\t"
	"add r2, r10, r10, lsr #1\n\t"
	"mov r1, r0, lsr r2\n\t"
	"and r1, r1, #7\n\t"
	"cmp r1, #2\n\t"
	"blt 4f\n\t"
	"mcr p15, 2, r10, c0, c0, 0\n\t"
	"isb\n\t"
	"mrc p15, 1, r1, c0, c0, 0\n\t"
	"and r2, r1, #7\n\t"
	"add r2, r2, #4\n\t"
	"movw r12, #0x03FF\n\t"
	"ands r12, r12, r1, lsr #3\n\t"
	"clz r9, r12\n\t"
	"movw r11, #0x7FFF\n\t"
	"ands r11, r11, r1, lsr #13\n\t"
	"2:\n\t"
	"mov lr, r12\n\t"
	"3:\n\t"
	"orr r1, r10, lr, lsl r9\n\t"
	"orr r1, r1, r11, lsl r2\n\t"
	"mcr p15, 0, r1, c7, c14, 2\n\t"
	"subs lr, lr, #1\n\t"
	"bge 3b\n\t"
	"subs r11, r11, #1\n\t"
	"bge 2b\n\t"
	"4:\n\t"
	"add r10, r10, #2\n\t"
	"cmp r3, r10\n\t"
	"bgt 1b\n\t"
	"5:\n\t"
	"mov r10, #0\n\t"
	"mcr p15, 2, r10, c0, c0, 0\n\t"
	"dsb\n\t"
	"isb\n\t"

	/* Invalidate I-cache and branch predictor */
	"mov r0, #0\n\t"
	"mcr p15, 0, r0, c7, c5, 0\n\t"
	"mcr p15, 0, r0, c7, c5, 6\n\t"
	"dsb\n\t"
	"isb\n\t"

	/* Switch TTBR0 to our 1:1 + L2-trampoline page table */
	"mvn r0, #0\n\t"
	"mcr p15, 0, r0, c3, c0, 0\n\t"
	"mov r0, #0\n\t"
	"mcr p15, 0, r0, c2, c0, 2\n\t"
	"mcr p15, 0, r4, c2, c0, 0\n\t"
	"mcr p15, 0, r0, c8, c7, 0\n\t"
	"dsb\n\t"
	"isb\n\t"

	/* Jump from VA (s_tramp_page) to identical PA (tramp_pa) */
	"adr r0, bare_kexec_tramp_start\n\t"
	"adr r1, bare_kexec_phys_cont\n\t"
	"sub r1, r1, r0\n\t"
	"add r1, r5, r1\n\t"
	"bx r1\n\t"

	"bare_kexec_phys_cont:\n\t"
	/* Turn off MMU (bit 0) and high vectors (bit 13) */
	"mrc p15, 0, r0, c1, c0, 0\n\t"
	"bic r0, r0, #0x00002000\n\t"
	"bic r0, r0, #0x00000001\n\t"
	"mcr p15, 0, r0, c1, c0, 0\n\t"
	"dsb\n\t"
	"isb\n\t"
	"mov r0, #0\n\t"
	"mcr p15, 0, r0, c8, c7, 0\n\t"
	"mcr p15, 0, r0, c7, c5, 0\n\t"
	"mcr p15, 0, r0, c7, c5, 6\n\t"
	"dsb\n\t"
	"isb\n\t"

	/* Breadcrumb 0xB4AE0001: MMU disabled in bare_kexec_phys_cont */
	"ldr r9, =0x44E3E06C\n\t"
	"ldr r0, =0x83E70B13\n\t"
	"str r0, [r9]\n\t"
	"ldr r0, =0x95A4F1E0\n\t"
	"str r0, [r9, #4]\n\t"
	"ldr r0, =0xB4AE0001\n\t"
	"str r0, [r9, #-12]\n\t"
	"dsb\n\t"

	/* Copy 64-byte boot_info from r8 -> 0x8E0FF000 */
	"ldr r9, =0x8E0FF000\n\t"
	"mov r10, #16\n\t"
	"6:\n\t"
	"ldr r0, [r8], #4\n\t"
	"str r0, [r9], #4\n\t"
	"subs r10, r10, #1\n\t"
	"bne 6b\n\t"

	/* Copy BareOS image (r7 bytes) from r6 -> 0x8E000000 */
	"ldr r9, =0x8E000000\n\t"
	"mov r10, r7\n\t"
	"7:\n\t"
	"ldr r0, [r6], #4\n\t"
	"str r0, [r9], #4\n\t"
	"subs r10, r10, #4\n\t"
	"bhi 7b\n\t"

	/* Final barrier + I-cache invalidate, then branch to PPC30-BareOS _vectors */
	"dsb\n\t"
	"mov r0, #0\n\t"
	"mcr p15, 0, r0, c7, c5, 0\n\t"
	"mcr p15, 0, r0, c7, c5, 6\n\t"
	"dsb\n\t"
	"isb\n\t"
	"ldr sp, =0x8E0FE000\n\t"
	"ldr r0, =0x8E0FF000\n\t"
	"ldr r1, =0x8E000000\n\t"
	"bx r1\n\t"
	".ltorg\n\t"
	"bare_kexec_tramp_end:\n\t"
);

extern char bare_peek_rtc_start[];
extern char bare_peek_rtc_end[];
extern char bare_kexec_tramp_start[];
extern char bare_kexec_tramp_end[];

typedef void (*peek_rtc_fn_t)(unsigned long l1_pa, unsigned long *out8);
typedef void (*kexec_tramp_fn_t)(
	unsigned long l1_pa,
	unsigned long tramp_pa,
	unsigned long stage_pa,
	unsigned long aligned_len,
	unsigned long boot_info_pa
);

static unsigned long read_cpsr(void)
{
	unsigned long val;
	__asm__ volatile ("mrs %0, cpsr" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_midr(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c0, c0, 0" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_sctlr(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_auxcr(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c1, c0, 1" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_ttbr0(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c2, c0, 0" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_ttbr1(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c2, c0, 1" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_ttbcr(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c2, c0, 2" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_dacr(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c3, c0, 0" : "=r" (val) : : "memory");
	return val;
}

static unsigned long read_vbar(void)
{
	unsigned long val;
	__asm__ volatile ("mrc p15, 0, %0, c12, c0, 0" : "=r" (val) : : "memory");
	return val;
}

static unsigned long va_to_pa_once(unsigned long va)
{
	unsigned long par;
	__asm__ volatile (
		"mcr p15, 0, %1, c7, c8, 0\n\t"
		"isb\n\t"
		"mrc p15, 0, %0, c7, c4, 0\n\t"
		: "=r" (par)
		: "r" (va)
		: "memory"
	);
	return par;
}

static unsigned long va_to_pa(unsigned long va)
{
	unsigned int tries;
	unsigned long par1 = 1UL;
	unsigned long par2 = 2UL;

	for (tries = 0U; tries < 4U; tries++)
	{
		par1 = va_to_pa_once(va);
		par2 = va_to_pa_once(va);
		if (par1 == par2)
		{
			break;
		}
	}
	if ((par1 != par2) || ((par1 & 1UL) != 0UL))
	{
		return 0xFFFFFFFFUL;
	}
	return (par1 & 0xFFFFF000UL) | (va & 0xFFFUL);
}

static void clean_dcache_range(const void *addr, unsigned long len)
{
	unsigned long start = ((unsigned long)addr) & ~63UL;
	unsigned long end = (((unsigned long)addr) + len + 63UL) & ~63UL;
	unsigned long p;

	for (p = start; p < end; p += 64UL)
	{
		__asm__ volatile ("mcr p15, 0, %0, c7, c10, 1" : : "r" (p) : "memory");
	}
	__asm__ volatile (
		"dsb\n\t"
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"
		"mcr p15, 0, r0, c7, c5, 6\n\t"
		"dsb\n\t"
		"isb\n\t"
		: : : "r0", "memory"
	);
}

static int is_range_phys_contiguous(const void *va_ptr, unsigned long len, unsigned long *out_pa)
{
	unsigned long base_va = (unsigned long)va_ptr;
	unsigned long base_pa;
	unsigned long off;

	base_pa = va_to_pa(base_va);
	if (base_pa == 0xFFFFFFFFUL)
	{
		return 0;
	}
	for (off = 0x1000UL; off < len; off += 0x1000UL)
	{
		unsigned long pa = va_to_pa(base_va + off);
		if (pa != (base_pa + off))
		{
			return 0;
		}
	}
	*out_pa = base_pa;
	return 1;
}

static int find_aligned_l1(unsigned long **out_l1_va, unsigned long *out_l1_pa)
{
	unsigned int idx;
	for (idx = 0U; idx <= 4U; idx++)
	{
		unsigned long *cand_va = &s_idmap_raw[idx * 1024U];
		unsigned long cand_pa;
		/* Touch all 4 pages first */
		cand_va[0] = 0UL;
		cand_va[1024] = 0UL;
		cand_va[2048] = 0UL;
		cand_va[3072] = 0UL;
		cand_pa = va_to_pa((unsigned long)cand_va);
		if ((cand_pa != 0xFFFFFFFFUL) && ((cand_pa & 0x3FFFUL) == 0UL))
		{
			if (is_range_phys_contiguous(cand_va, 0x4000UL, out_l1_pa) != 0)
			{
				*out_l1_va = cand_va;
				return 1;
			}
		}
	}
	return 0;
}

static void peek_hw_regs(void)
{
	unsigned long *l1_va = 0;
	unsigned long l1_pa = 0UL;
	unsigned long l2_pa = 0UL;
	unsigned long tramp_va = (unsigned long)&s_tramp_page[0];
	unsigned long tramp_pa = 0UL;
	unsigned long code_len = (unsigned long)(bare_peek_rtc_end - bare_peek_rtc_start);
	unsigned long out8[8] = {0UL, 0UL, 0UL, 0UL, 0UL, 0UL, 0UL, 0UL};
	peek_rtc_fn_t fn;

	if ((gBareOs.State != 1U) || (code_len == 0UL) || (code_len > 4096UL))
	{
		return;
	}
	s_tramp_l2[0] = 0UL;
	s_tramp_page[0] = 0UL;

	if (find_aligned_l1(&l1_va, &l1_pa) == 0)
	{
		return;
	}
	l2_pa = va_to_pa((unsigned long)&s_tramp_l2[0]);
	tramp_pa = va_to_pa(tramp_va);
	if ((l2_pa == 0xFFFFFFFFUL) || ((l2_pa & 0x3FFUL) != 0UL) ||
		(tramp_pa == 0xFFFFFFFFUL) || ((tramp_pa & 0xFFFUL) != 0UL))
	{
		return;
	}

	memset(l1_va, 0, 0x4000U);
	memset(s_tramp_l2, 0, sizeof(s_tramp_l2));

	/* Map AM335x CM_RTC / CM_WKUP / PRM_RSTST / WDT1 / RTC_SCRATCH0..2 (1 MB section 0x44E) */
	l1_va[0x44EU] = 0x44E00C12UL;

	/* Map exact 4 KB s_tramp_page via 1 KB L2 Small Page (Normal NC, executable) */
	l1_va[tramp_va >> 20] = (l2_pa & 0xFFFFFC00UL) | 0x00000001UL;
	s_tramp_l2[(tramp_va >> 12) & 0xFFU] = (tramp_pa & 0xFFFFF000UL) | 0x00000072UL;

	memcpy(s_tramp_page, bare_peek_rtc_start, code_len);
	clean_dcache_range(l1_va, 0x4000UL);
	clean_dcache_range(s_tramp_l2, sizeof(s_tramp_l2));
	clean_dcache_range(s_tramp_page, 4096UL);

	fn = (peek_rtc_fn_t)tramp_va;
	fn(l1_pa, out8);

	gBareOs.RtcScratch0 = out8[0];
	gBareOs.RtcScratch1 = out8[1];
	gBareOs.RtcScratch2 = out8[2];
	gBareOs.PaPrm = out8[3];
	gBareOs.PaWdt1 = out8[4];
	gBareOs.PaCmPer = out8[5];
	gBareOs.PaOcmc = out8[6];
	gBareOs.PaRtc = out8[7];
}

static int can_call_hal_wdt_deinit(void)
{
	const volatile unsigned long *p;
	if (va_to_pa(AR6_HAL_WDT_DEINIT_VA) == 0xFFFFFFFFUL)
	{
		return 0;
	}
	p = (const volatile unsigned long *)AR6_HAL_WDT_DEINIT_VA;
	return (p[0] == 0xE92D4C70UL) && (p[1] == 0xE28DB010UL) && (p[2] == 0xE3034B78UL);
}

static void launch_bare_os(void)
{
	unsigned long *l1_va = 0;
	unsigned long l1_pa = 0UL;
	unsigned long l2_pa = 0UL;
	unsigned long tramp_va = (unsigned long)&s_tramp_page[0];
	unsigned long tramp_pa = 0UL;
	unsigned long stage_pa = 0UL;
	unsigned long boot_info_pa = 0UL;
	unsigned long tramp_len = (unsigned long)(bare_kexec_tramp_end - bare_kexec_tramp_start);
	unsigned long aligned_len = (BARE_OS_BIN_SIZE + 63UL) & ~63UL;
	unsigned long hold_s;
	unsigned int i;
	kexec_tramp_fn_t tramp_fn;

	/* Disarm immediately regardless of outcome */
	gBareOs.ArmMagic = 0UL;
	gBareOs.LaunchCmd = 0U;

	if ((gBareOs.State != 1U) || ((gBareOs.Cpsr & 0x1FUL) == 0x10UL))
	{
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText), "KEXEC BLOCKED: NOT PRIV");
		return;
	}
	if ((gBareOs.HwFbPa < 0x80000000UL) || (gBareOs.HwFbPa >= 0x90000000UL))
	{
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText), "KEXEC BLOCKED: NO FB PA");
		return;
	}
	if ((tramp_len == 0UL) || (tramp_len > 4096UL) || (aligned_len > BARE_STAGE_CAP))
	{
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText), "KEXEC BLOCKED: SIZE");
		return;
	}

	/* Touch staging buffers before translating physical pages */
	memset(s_bare_stage, 0, aligned_len);
	memcpy(s_bare_stage, g_bare_os_bin, BARE_OS_BIN_SIZE);
	s_tramp_l2[0] = 0UL;
	s_tramp_page[0] = 0UL;
	memset(&s_boot_info, 0, sizeof(s_boot_info));

	if (find_aligned_l1(&l1_va, &l1_pa) == 0)
	{
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText), "KEXEC BLOCKED: L1 ALIGN");
		return;
	}
	if (is_range_phys_contiguous(s_bare_stage, aligned_len, &stage_pa) == 0)
	{
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText), "KEXEC BLOCKED: STAGE PA");
		return;
	}
	l2_pa = va_to_pa((unsigned long)&s_tramp_l2[0]);
	tramp_pa = va_to_pa(tramp_va);
	boot_info_pa = va_to_pa((unsigned long)&s_boot_info);
	if ((l2_pa == 0xFFFFFFFFUL) || ((l2_pa & 0x3FFUL) != 0UL) ||
		(tramp_pa == 0xFFFFFFFFUL) || ((tramp_pa & 0xFFFUL) != 0UL) ||
		(boot_info_pa == 0xFFFFFFFFUL))
	{
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText), "KEXEC BLOCKED: PA FAULT");
		return;
	}

	hold_s = (unsigned long)gBareOs.HoldSeconds;
	if (hold_s < 2UL) hold_s = 2UL;
	if (hold_s > 60UL) hold_s = 60UL;

	s_boot_info.magic = BARE_BOOT_MAGIC;
	s_boot_info.fb_pa = gBareOs.HwFbPa;
	s_boot_info.orig_cpsr = gBareOs.Cpsr;
	s_boot_info.orig_sctlr = gBareOs.Sctlr;
	s_boot_info.orig_auxcr = gBareOs.Auxcr;
	s_boot_info.orig_ttbr0 = gBareOs.Ttbr0;
	s_boot_info.orig_vbar = gBareOs.Vbar;
	s_boot_info.orig_midr = gBareOs.Midr;
	s_boot_info.hold_seconds = hold_s;

	/* Build full 4 GB 1:1 section table for safe VA->PA transition */
	memset(s_tramp_l2, 0, sizeof(s_tramp_l2));
	for (i = 0U; i < 4096U; i++)
	{
		if ((i >= 0x800U) && (i < 0x900U))
		{
			l1_va[i] = ((unsigned long)i << 20) | 0x1C02UL;
		}
		else
		{
			l1_va[i] = ((unsigned long)i << 20) | 0x0C12UL;
		}
	}
	/* Override tramp_va 1 MB slot with L2 table mapping exact 4 KB tramp_pa */
	l1_va[tramp_va >> 20] = (l2_pa & 0xFFFFFC00UL) | 0x00000001UL;
	s_tramp_l2[(tramp_va >> 12) & 0xFFU] = (tramp_pa & 0xFFFFF000UL) | 0x00000072UL;

	memcpy(s_tramp_page, bare_kexec_tramp_start, tramp_len);
	clean_dcache_range(l1_va, 0x4000UL);
	clean_dcache_range(s_tramp_l2, sizeof(s_tramp_l2));
	clean_dcache_range(s_tramp_page, 4096UL);
	clean_dcache_range(s_bare_stage, aligned_len);
	clean_dcache_range(&s_boot_info, sizeof(s_boot_info));

	gBareOs.State = 20U;
	snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText),
		"LAUNCHING BAREOS %luB...", (unsigned long)BARE_OS_BIN_SIZE);

	/* Disable external bur-rstctl@75 watchdog while AR6 I2C0 and IRQs are active */
	if (can_call_hal_wdt_deinit() != 0)
	{
		((void (*)(void))AR6_HAL_WDT_DEINIT_VA)();
	}

	/* Point of no return until BareOS PRM_RSTCTRL warm reset */
	tramp_fn = (kexec_tramp_fn_t)tramp_va;
	tramp_fn(l1_pa, tramp_pa, stage_pa, aligned_len, boot_info_pa);
}

static void run_hw_probe(void)
{
	unsigned long cpsr;
	unsigned long buf_va;
	unsigned long code_va;
	unsigned long fb_va;

	s_idmap_raw[0] = 0UL;
	s_idmap_raw[1024] = 0UL;
	s_idmap_raw[2048] = 0UL;
	s_idmap_raw[3072] = 0UL;

	cpsr = read_cpsr();
	gBareOs.Cpsr = cpsr;

	if ((cpsr & 0x1FUL) == 0x10UL)
	{
		gBareOs.State = 2U;
		gBareOs.ProbeCount++;
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText),
			"USR MODE (0x10) - CP15 RESTRICTED");
		return;
	}

	gBareOs.Midr = read_midr();
	gBareOs.Sctlr = read_sctlr();
	gBareOs.Auxcr = read_auxcr();
	gBareOs.Ttbr0 = read_ttbr0();
	gBareOs.Ttbr1 = read_ttbr1();
	gBareOs.Ttbcr = read_ttbcr();
	gBareOs.Dacr = read_dacr();
	gBareOs.Vbar = read_vbar();

	code_va = (unsigned long)&run_hw_probe;
	gBareOs.CodeVa = code_va;
	gBareOs.CodePa = va_to_pa(code_va);

	buf_va = (unsigned long)&s_idmap_raw[0];
	gBareOs.BufVa = buf_va;
	gBareOs.BufPa0 = va_to_pa(buf_va);
	gBareOs.BufPa1 = va_to_pa(buf_va + 0x1000UL);
	gBareOs.BufPa2 = va_to_pa(buf_va + 0x2000UL);
	gBareOs.BufPa3 = va_to_pa(buf_va + 0x3000UL);

	gBareOs.PaLcdc = va_to_pa(0x4830E000UL);
	gBareOs.PaCmPer = va_to_pa(0x44E00000UL);
	gBareOs.PaWdt1 = va_to_pa(0x44E35000UL);
	gBareOs.PaPrm = va_to_pa(0x44E00F00UL);
	gBareOs.PaRtc = va_to_pa(0x44E3E000UL);
	gBareOs.PaOcmc = va_to_pa(0x40300000UL);
	gBareOs.PaDmtimer2 = va_to_pa(0x48040000UL);
	gBareOs.PaIntc = va_to_pa(0x48200000UL);
	gBareOs.PaDram80 = va_to_pa(0x80000000UL);
	gBareOs.PaDram90 = va_to_pa(0x90000000UL);
	gBareOs.PaTtbr0 = va_to_pa(gBareOs.Ttbr0 & 0xFFFFC000UL);

	fb_va = gPpcUi.HwFbAddr;
	if (fb_va != 0UL)
	{
		gBareOs.HwFbVa = fb_va;
		gBareOs.HwFbPa = va_to_pa(fb_va);
		gBareOs.HwFbEndPa = va_to_pa(fb_va + 0x257000UL);
	}

	gBareOs.State = 1U;
	gBareOs.ProbeCount++;
	peek_hw_regs();
	snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText),
		"READY M=%02lX WDT=%d FB=%08lX",
		cpsr & 0x1FUL, can_call_hal_wdt_deinit(), gBareOs.HwFbPa);
}
#else
static void run_hw_probe(void)
{
	gBareOs.State = 99U;
	gBareOs.ProbeCount++;
	snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText),
		"ARSIM - ARMv7 HARDWARE REQUIRED");
}

static void launch_bare_os(void)
{
	gBareOs.ArmMagic = 0UL;
	gBareOs.LaunchCmd = 0U;
	snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText),
		"ARSIM - KEXEC DISABLED");
}
#endif

void _INIT ProgramInit(void)
{
	memset(&gBareOs, 0, sizeof(gBareOs));
	gBareOs.HoldSeconds = 12U;
	gBareOs.ArmMagic = 0UL;
	gBareOs.LaunchCmd = 0U;
	run_hw_probe();
}

void _CYCLIC ProgramCyclic(void)
{
#if defined(__arm__)
	if ((gBareOs.State == 1U) && (gBareOs.HwFbVa == 0UL) && (gPpcUi.HwFbAddr != 0UL))
	{
		unsigned long fb_va = gPpcUi.HwFbAddr;
		gBareOs.HwFbVa = fb_va;
		gBareOs.HwFbPa = va_to_pa(fb_va);
		gBareOs.HwFbEndPa = va_to_pa(fb_va + 0x257000UL);
		gBareOs.ProbeCount++;
		snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText),
			"READY M=%02lX WDT=%d FB=%08lX",
			gBareOs.Cpsr & 0x1FUL, can_call_hal_wdt_deinit(), gBareOs.HwFbPa);
	}
#endif
	if (gBareOs.LaunchCmd == 2U)
	{
		gBareOs.LaunchCmd = 0U;
		run_hw_probe();
	}
	else if (gBareOs.LaunchCmd == 1U)
	{
		if (gBareOs.ArmMagic == BARE_ARM_MAGIC)
		{
			launch_bare_os();
		}
		else
		{
			gBareOs.LaunchCmd = 0U;
			snprintf((char *)gBareOs.StatusText, sizeof(gBareOs.StatusText),
				"DISARMED: SET ARM MAGIC 0x42415245");
		}
	}
}

void _EXIT ProgramExit(void)
{
}
