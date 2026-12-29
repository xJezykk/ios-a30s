/*
 * P2.2: boot an XNU payload (the mkpayload.py "SWEETXNU" blob), A30s
 * edition. This is the port of the upstream ios-sweet loader.c with
 * the Exynos changes of this shim:
 *
 *   - payload discovery has two channels, embedded first:
 *       1. embedded: build.sh appends the payload to this Image and
 *          patches a linker-script info block (payload_info) - the
 *          payload position is computed from the RUNTIME address of
 *          that block, so SBOOT's drifting load base never matters
 *          (P1.5c evidence: base moved per boot);
 *       2. FDT initrd: the upstream path - SBOOT passes a ramdisk in
 *          /chosen (linux,initrd-start/end) and the payload rides
 *          there as the boot image ramdisk. Kept as fallback because
 *          the P1 recon showed SBOOT's initrd pointing at its own
 *          0x89000000 vendor ramdisk, not necessarily ours: the
 *          SWEETXNU magic check is the arbiter;
 *   - Video constants are the A30s panel from console.h
 *     (SBOOT leaves it running: s3cfb.bootloaderfb=0xEC000000);
 *   - diagnostics go through this shim's con_* (bands + text), and a
 *     failure returns so the P1 probe can run as the diagnostic
 *     screen;
 *   - the boot contract is unchanged from upstream: MMU and caches
 *     off, x0 = boot_args physical address, Revision/Version 2,
 *     deviceTreeP = ADT virtual address (xnu reads it with the MMU
 *     on after it maps [physBase..+memSize) cacheable).
 */
#include "a30s.h"
#include "console.h"
#include "fdt.h"
#include "loader.h"

#define BOOT_LINE_LENGTH	608
#define PAGE_16K		0x4000UL

/*
 * Stage 3: probe and hand XNU to the 16K-capable A73 in cluster 0.
 *
 * The wake sequence (PSCI CPU_ON to record the entry, then the stock
 * Exynos7885 PMUCAL register steps on the fallback path) follows the
 * pattern studied in tlfares/iOS16-on-A40 loader/loader16.c, commit
 * 43261be (that repository has no license; only the public hardware
 * sequence/addresses and the Samsung GPL PMUCAL table were reused, the
 * code below is written independently for ios-a30s).
 */
#define PSCI_CPU_ON		0xC4000003UL
#define PMU_BASE		0x11C80000UL
#define PMU_C1_CPU1_CFG		(PMU_BASE + 0x2280UL)	/* A53 witness 0x101 */
#define PMU_C1_CPU1_ST		(PMU_BASE + 0x2284UL)
#define PMU_C0_CPU0_CFG		(PMU_BASE + 0x2000UL)	/* A73 0x0 */
#define PMU_C0_CPU0_ST		(PMU_BASE + 0x2004UL)
#define PMU_C0_SHORTSTOP	0x10900820UL
#define PMU_C0_OPTION		(PMU_BASE + 0x2488UL)
#define STAGE2_DONE		0x32475453ULL		/* "STG2" little endian */

struct stage2_rec {
	volatile uint64_t done;		/* STAGE2_DONE when complete */
	volatile uint64_t mpidr;
	volatile uint64_t midr;
	volatile uint64_t mmfr0;
	volatile uint64_t core;		/* 0xA73 or 0xA53 */
};

_Static_assert(__builtin_offsetof(struct stage2_rec, done) == 0,
	       "stage2_rec layout");
_Static_assert(__builtin_offsetof(struct stage2_rec, mpidr) == 8,
	       "stage2_rec layout");
_Static_assert(__builtin_offsetof(struct stage2_rec, midr) == 16,
	       "stage2_rec layout");
_Static_assert(__builtin_offsetof(struct stage2_rec, mmfr0) == 24,
	       "stage2_rec layout");
_Static_assert(__builtin_offsetof(struct stage2_rec, core) == 32,
	       "stage2_rec layout");

/* Written by stage2_entry (start.S); cleaned to PoC before wake. */
struct stage2_rec stage2_rec_a73;
struct stage2_rec stage2_rec_a53;

struct stage3_launch {
	volatile uint64_t ready;
	volatile uint64_t entry_pa;
	volatile uint64_t boot_args_pa;
};

struct stage3_launch stage3_xnu_launch;

extern void stage2_entry(void);
extern char _head[], _end[];

#define FDT_MAGIC		0xD00DFEEDU
#define FDT_BEGIN_NODE		0x00000001U
#define FDT_END_NODE		0x00000002U
#define FDT_PROP		0x00000003U
#define FDT_NOP			0x00000004U

/* magic for the embedded-payload info block, must match build.sh:
 * bytes "A30P", little endian */
#define PINFO_MAGIC		0x50303341U

#define LD_BE32(a)	__builtin_bswap32(*(volatile const uint32_t *)(a))

struct payload_seg {
	uint64_t vmaddr, vmsize, file_off, file_size;
};

struct payload {
	char magic[8];
	uint32_t version, nsegs;
	uint64_t virt_base, entry_va, adt_off, adt_size, kernel_end;
	uint64_t phys_base, mem_size;
	char cmdline[BOOT_LINE_LENGTH];
	struct payload_seg segs[];
};

/* payload_info is allocated by shim.ld; build.sh patches it */
struct payload_info {
	uint32_t magic, flags;
	uint64_t off, size;	/* payload = (uintptr_t)&payload_info + off */
};
extern const struct payload_info payload_info;

/* pexpert/pexpert/arm64/boot.h, Revision/Version 2 */
struct boot_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

struct boot_args {
	uint16_t Revision, Version;
	uint64_t virtBase, physBase, memSize, topOfKernelData;
	struct boot_video Video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
	char CommandLine[BOOT_LINE_LENGTH];
	uint64_t bootFlags, memSizeActual;
};

_Static_assert(__builtin_offsetof(struct payload, segs) == 0x2a8,
	       "payload header layout");
_Static_assert(__builtin_offsetof(struct boot_args, Video) == 40,
	       "boot_args layout");
_Static_assert(__builtin_offsetof(struct boot_args, CommandLine) == 108,
	       "boot_args layout");
_Static_assert(sizeof(struct boot_args) == 736, "boot_args layout");

/* MMU off: everything is Device memory, so copy in aligned 8-byte words */
static void copy64(uintptr_t dst, uintptr_t src, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	volatile const uint64_t *s = (volatile const uint64_t *)src;

	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = s[i];
}

static void zero64(uintptr_t dst, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;

	for (uint64_t i = 0; i < n / 8; i++)
		d[i] = 0;
}

static int magic_ok(const char *m)
{
	static const char want[] = "SWEETXNU";

	for (int i = 0; i < 8; i++)
		if (m[i] != want[i])
			return 0;
	return 1;
}

static int name_eq(const char *a, const char *b)
{
	while (*b) {
		if (*a++ != *b++)
			return 0;
	}
	return *a == 0;
}

/* /chosen linux,initrd-start/end: tolerant of 1-cell (32-bit) and
 * 2-cell (hi,lo) property encodings. 0 on not-found. */
static int fdt_chosen_u64(uintptr_t dtb, const char *want, uint64_t *out)
{
	uintptr_t stru, strs, p;
	uintptr_t end;
	int depth = 0, in_chosen = 0, root_seen = 0;

	if (LD_BE32(dtb) != FDT_MAGIC)
		return 0;
	uint32_t total = LD_BE32(dtb + 4);
	if (total < 40 || total > 0x1000000)
		return 0;
	uint32_t off_struct = LD_BE32(dtb + 8);
	uint32_t size_struct = LD_BE32(dtb + 36);
	if (off_struct > total || size_struct > total - off_struct)
		return 0;
	stru = dtb + off_struct;
	end = stru + size_struct;
	strs = dtb + LD_BE32(dtb + 12);
	if (stru < dtb || strs < dtb || stru > end || strs >= dtb + total)
		return 0;
	p = stru;
	for (;;) {
		if (p > end || end - p < 4)
			return 0;
		uint32_t tok = LD_BE32(p);

		p += 4;
		switch (tok) {
		case FDT_BEGIN_NODE: {
			/* root node has no name: the value after it is
			 * a PROP token */
			if (!root_seen) {
				root_seen = 1;
				p = fdt_skip_node_name(p, end);
				if (!p)
					return 0;
				break;
			}
			const char *nmp = (const char *)p;
			p = fdt_skip_node_name(p, end);
			if (!p)
				return 0;
			depth++;
			in_chosen = depth == 1 && name_eq(nmp, "chosen");
			break;
		}
		case FDT_END_NODE:
			if (in_chosen && depth == 1)
				in_chosen = 0;
			if (depth == 0)
				return 0;
			depth--;
			break;
		case FDT_PROP: {
			uint32_t len = LD_BE32(p);
			uint32_t nameoff = LD_BE32(p + 4);
			const char *prop = (const char *)(strs + nameoff);

			p += 8;
			if (in_chosen && name_eq(prop, want)) {
				if (len == 4) {
					*out = LD_BE32(p);
					return 1;
				}
				if (len == 8) {
					*out = ((uint64_t)LD_BE32(p) << 32) |
					       LD_BE32(p + 4);
					return 1;
				}
				return 0;
			}
			p += (len + 3) & ~(uintptr_t)3;
			break;
		}
		case FDT_NOP:
			break;
		default:
			return 0;
		}
	}
}

static const struct payload *find_payload(uintptr_t dtb, uint64_t *lo,
					  uint64_t *hi)
{
	const struct payload *p;
	uint64_t a, b;

	/* channel 1: payload embedded behind payload_info */
	if (payload_info.magic == PINFO_MAGIC) {
		a = (uintptr_t)&payload_info + payload_info.off;
		p = (const struct payload *)a;
		if (magic_ok(p->magic)) {
			*lo = a;
			*hi = a + payload_info.size;
			con_str("CHAN", "embedded");
			return p;
		}
		con_hex2("EMB", "magic=", LD_BE32((uintptr_t)p), "size=",
			 (uint32_t)payload_info.size);
	}

	/* channel 2: SBOOT ramdisk, as on upstream sweet */
	if (fdt_chosen_u64(dtb, "linux,initrd-start", &a) &&
	    fdt_chosen_u64(dtb, "linux,initrd-end", &b)) {
		con_hex("INITRD lo", a);
		con_hex("INITRD hi", b);
		if (b > a) {
			p = (const struct payload *)a;
			if (magic_ok(p->magic)) {
				*lo = a;
				*hi = b;
				con_str("CHAN", "initrd");
				return p;
			}
			con_hex2("INITRD", "magic=",
				 LD_BE32((uintptr_t)p), 0, 0);
		}
	}
	return NULL;
}

static inline uint32_t s2_rd32(uintptr_t a)
{
	return *(volatile uint32_t *)a;
}

static inline void s2_wr32(uintptr_t a, uint32_t v)
{
	*(volatile uint32_t *)a = v;
	__asm__ volatile("dsb sy" ::: "memory");
}

static void s2_rmw32(uintptr_t a, uint32_t mask, uint32_t val)
{
	uint32_t old = s2_rd32(a);

	s2_wr32(a, (old & ~mask) | (val & mask));
}

static uint64_t s2_smc(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;

	__asm__ volatile("smc #0"
			 : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
			 :
			 : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
			   "x12", "x13", "x14", "x15", "x16", "x17",
			   "cc", "memory");
	return x0;
}

static uint64_t s2_now(void)
{
	uint64_t v;

	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
	return v;
}

static uint64_t s2_freq(void)
{
	uint64_t v;

	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
	return v;
}

static int s2_wait_done(volatile struct stage2_rec *r, uint64_t ms)
{
	uint64_t end = s2_now() + s2_freq() / 1000 * ms;

	for (;;) {
		if (r->done == STAGE2_DONE) {
			__asm__ volatile("dsb sy" ::: "memory");
			return 1;
		}
		if (s2_now() >= end)
			return r->done == STAGE2_DONE;
	}
}

/*
 * Clean both ranges to the point of coherency and then turn the MMU and
 * caches off, all in one asm block with no memory writes in between.
 * Range 1 is the loaded shim (stub, variables, stack); range 2 is the
 * copied payload/ADT/boot_args.  Doing both in one block guarantees no
 * store after the clean can be stranded in a cache line that the next
 * C code (now cacheless) will not see in RAM.
 */
static void s2_clean_disable(uintptr_t s1, uintptr_t e1,
			     uintptr_t s2, uintptr_t e2)
{
	__asm__ volatile(
	    "bic %0, %0, #63\n"
	    "1: cmp %0, %1\n"
	    "b.hs 2f\n"
	    "dc civac, %0\n"
	    "add %0, %0, #64\n"
	    "b 1b\n"
	    "2: bic %2, %2, #63\n"
	    "3: cmp %2, %3\n"
	    "b.hs 4f\n"
	    "dc civac, %2\n"
	    "add %2, %2, #64\n"
	    "b 3b\n"
	    "4: dsb sy\n"
	    "mrs x16, sctlr_el1\n"
	    "bic x16, x16, #(1 << 0)\n"		/* MMU off */
	    "bic x16, x16, #(1 << 2)\n"		/* D-cache off */
	    "bic x16, x16, #(1 << 12)\n"	/* I-cache off */
	    "msr sctlr_el1, x16\n"
	    "dsb sy\n"
	    "tlbi vmalle1\n"
	    "ic iallu\n"
	    "dsb sy\n"
	    "isb\n"
	    : "+r"(s1), "+r"(e1), "+r"(s2), "+r"(e2)
	    :
	    : "x16", "cc", "memory");
}

static void s2_log(const char *tag, const char *msg)
{
	con_str(tag, msg);
	__asm__ volatile("dsb sy" ::: "memory");
}

static char *s2_put(char *d, const char *s)
{
	while (*s)
		*d++ = *s++;
	return d;
}

static char *s2_hex(char *d, uint64_t v, int digits)
{
	static const char hex[] = "0123456789ABCDEF";

	for (int i = digits - 1; i >= 0; i--)
		*d++ = hex[(v >> (4 * i)) & 0xf];
	return d;
}

static void s2_show_cpu(const char *tag, volatile struct stage2_rec *r)
{
	char buf[64], *p;

	p = s2_put(buf, "MIDR=");
	p = s2_hex(p, r->midr, 8);
	p = s2_put(p, " MPIDR=");
	p = s2_hex(p, r->mpidr, 8);
	*p = 0;
	con_str(tag, buf);

	p = s2_put(buf, "MMFR0=");
	p = s2_hex(p, r->mmfr0, 16);
	p = s2_put(p, " TG16=");
	p = s2_hex(p, (r->mmfr0 >> 20) & 0xf, 1);
	*p = 0;
	con_str(tag, buf);
}

/*
 * Wake one core: PSCI CPU_ON records the entry point; if the core does
 * not reach the stub, run the stock Exynos7885 PMUCAL on-sequence.
 * Every PMU access is logged before it executes so a hang points at the
 * exact step on the framebuffer.
 */
static int s2_start_core(const char *tag, uint64_t mpidr, uint64_t entry_pa,
			 volatile struct stage2_rec *rec, uintptr_t cfg,
			 uintptr_t st, uintptr_t shortstop, uintptr_t seqopt)
{
	uint64_t r;
	uint32_t cv, sv;
	int alive;

	s2_log(tag, "PSCI CPU_ON");
	r = s2_smc(PSCI_CPU_ON, mpidr, entry_pa, 0);
	con_hex2(tag, "ret=", (uint32_t)r, "hi=", (uint32_t)(r >> 32));
	__asm__ volatile("dsb sy" ::: "memory");
	if (s2_wait_done(rec, 200)) {
		s2_log(tag, "alive via PSCI");
		return 1;
	}

	s2_log(tag, "PMU read CFG/ST");
	cv = s2_rd32(cfg);
	sv = s2_rd32(st);
	con_hex2(tag, "cfg=", cv, "st=", sv);
	__asm__ volatile("dsb sy" ::: "memory");

	if (shortstop) {
		s2_log(tag, "SHORTSTOP=FFFFFFFF");
		s2_wr32(shortstop, 0xFFFFFFFFU);
		s2_log(tag, "SEQOPT |= bit4");
		s2_rmw32(seqopt, 1U << 4, 1U << 4);
		s2_log(tag, "SEQOPT &= ~bit0");
		s2_rmw32(seqopt, 1U << 0, 0);
		s2_log(tag, "CFG |= 0xF");
		s2_rmw32(cfg, 0xFU, 0xFU);
	} else {
		s2_log(tag, "CFG |= 0xF");
		s2_wr32(cfg, cv | 0xFU);
	}

	s2_log(tag, "poll alive");
	alive = s2_wait_done(rec, 2000);
	if (alive) {
		/* Do not touch PMC again once the core has proven alive:
		 * P1.5c saw PMC reads abort after a manual wake. */
		s2_log(tag, "alive via PMU");
		return 1;
	}

	s2_log(tag, "PMU read CFG/ST");
	cv = s2_rd32(cfg);
	sv = s2_rd32(st);
	con_hex2(tag, "cfg=", cv, "st=", sv);
	__asm__ volatile("dsb sy" ::: "memory");
	s2_log(tag, "NOT alive");
	return 0;
}

const char *loader_boot(uint64_t dtb)
{
	uint64_t rd_start, rd_end;
	const struct payload *p = find_payload(dtb, &rd_start, &rd_end);

	if (!p)
		return "no SWEETXNU payload";

	if (p->version != 1 || (p->adt_off & 7) || (rd_start & 7))
		return "bad payload header";

	uint64_t ram_end = p->phys_base + p->mem_size;
	if (ram_end < p->phys_base || p->entry_va < p->virt_base ||
	    p->kernel_end < p->virt_base)
		return "invalid kernel address range";

	uint64_t entry_offset = p->entry_va - p->virt_base;
	uint64_t adt_offset = p->kernel_end - p->virt_base;
	if (entry_offset >= p->mem_size || adt_offset > p->mem_size ||
	    p->adt_size > p->mem_size - adt_offset)
		return "payload exceeds kernel RAM";

	uint64_t entry_pa = p->phys_base + entry_offset;
	uint64_t adt_pa = p->phys_base + adt_offset;
	uint64_t adt_end = adt_pa + p->adt_size;
	if (adt_end < adt_pa || adt_end > ram_end ||
	    adt_end > ~(uint64_t)0 - (PAGE_16K - 1))
		return "payload metadata exceeds kernel RAM";
	uint64_t ba_pa = (adt_end + PAGE_16K - 1) & ~(PAGE_16K - 1);
	uint64_t top = ba_pa + PAGE_16K;
	if (top < ba_pa || top > ram_end)
		return "boot args exceed kernel RAM";

	/* The payload must not overlap where the kernel goes. */
	if (rd_end > p->phys_base && rd_start < p->phys_base + p->mem_size)
		return "ramdisk overlaps kernel memory";

	for (uint32_t i = 0; i < p->nsegs; i++) {
		const struct payload_seg *s = &p->segs[i];
		if (s->vmaddr < p->virt_base || s->file_size > s->vmsize)
			return "invalid kernel segment";
		uint64_t seg_offset = s->vmaddr - p->virt_base;
		if (seg_offset > p->mem_size ||
		    s->vmsize > p->mem_size - seg_offset)
			return "kernel segment exceeds kernel RAM";
		uintptr_t dst = p->phys_base + seg_offset;

		copy64(dst, rd_start + s->file_off, s->file_size);
		if (s->vmsize > s->file_size)
			zero64(dst + ((s->file_size + 7) & ~7UL),
			       s->vmsize - ((s->file_size + 7) & ~7UL));
	}

	/* ADT, then boot_args, behind the kernel; everything below
	 * topOfKernelData is ours. */
	copy64(adt_pa, rd_start + p->adt_off, p->adt_size);

	zero64(ba_pa, PAGE_16K);
	volatile struct boot_args *ba = (volatile struct boot_args *)ba_pa;

	ba->Revision = 2;
	ba->Version = 2;
	ba->virtBase = p->virt_base;
	ba->physBase = p->phys_base;
	ba->memSize = p->mem_size;
	ba->topOfKernelData = top;
	ba->Video.v_baseAddr = FB_BASE;
	ba->Video.v_display = 1;
	ba->Video.v_rowBytes = FB_STRIDE;
	ba->Video.v_width = FB_W;
	ba->Video.v_height = FB_H;
	ba->Video.v_depth = 32;
	ba->deviceTreeP = p->kernel_end;	/* VA: xnu reads it MMU-on */
	ba->deviceTreeLength = (uint32_t)p->adt_size;
	for (int i = 0; i < BOOT_LINE_LENGTH; i++)
		ba->CommandLine[i] = p->cmdline[i];
	ba->memSizeActual = p->mem_size;

	/* Probe and launch XNU on the single A73 boot CPU in cluster 0. */
	stage2_rec_a73.done = 0;
	stage2_rec_a73.mpidr = 0;
	stage2_rec_a73.midr = 0;
	stage2_rec_a73.mmfr0 = 0;
	stage2_rec_a73.core = 0;

	uintptr_t shim_entry = (uintptr_t)&stage2_entry;
	uintptr_t phys_base = p->phys_base;

	/* Flush everything the secondary stub/XNU may read to the point of
	 * coherency, then turn MMU and caches off on the boot core before
	 * releasing either core.  Draw only after the caches are off so
	 * the log lines cannot sit in a stale D-cache; all later accesses
	 * are cacheless, so the A73 reads the cleaned stub/variables. */
	s2_clean_disable((uintptr_t)&_head, (uintptr_t)&_end,
			 phys_base, top);

	con_clear(DARK);
	con_str("STAGE3", "A73 16K granule probe");
	con_hex("ENTRY", shim_entry);
	con_hex("PHYSBASE", phys_base);
	con_hex("BOOTTOP", top);
	s2_log("CACHE", "clean PoC, MMU D/I off");

	if (!s2_start_core("A73", 0UL, shim_entry, &stage2_rec_a73,
			   PMU_C0_CPU0_CFG, PMU_C0_CPU0_ST,
			   PMU_C0_SHORTSTOP, PMU_C0_OPTION)) {
		s2_show_cpu("A73", &stage2_rec_a73);
		band_set(0, RED);
		con_str("STAGE3", "FAIL A73 did not start");
		for (;;)
			__asm__ volatile("wfe");
	}

	s2_show_cpu("A73", &stage2_rec_a73);
	if ((stage2_rec_a73.mpidr & 0xffff) != 0 ||
	    ((stage2_rec_a73.midr >> 4) & 0xfff) != 0xd09 ||
	    ((stage2_rec_a73.mmfr0 >> 20) & 0xf) != 1) {
		band_set(0, RED);
		con_str("STAGE3", "FAIL A73 cluster0 16K probe");
		for (;;)
			__asm__ volatile("wfe");
	}

	band_set(0, GREEN);
	con_str("STAGE3", "PASS A73 cluster0 TG16=1");
	con_str("XNU", "launching 16K kernel");
	stage3_xnu_launch.entry_pa = entry_pa;
	stage3_xnu_launch.boot_args_pa = ba_pa;
	__asm__ volatile("dsb sy" ::: "memory");
	stage3_xnu_launch.ready = 1;
	__asm__ volatile("dsb sy\n\tsev" ::: "memory");
	for (;;)
		__asm__ volatile("wfe");
}
