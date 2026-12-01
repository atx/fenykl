/*
 * Still pixel hook (sdk/docs/still.md), E-M10 II v1.4. Four REC hooks on REC_IMAGE (CPU0) and one on
 * REC_VIEW:
 * - rec_jpeg_exec: latches the arm per job. An armed kind 0x1001 job that passes the settings
 *   gate (still_refuse) becomes ours; every other job runs stock.
 * - rec_yc_route: our job takes the two-stage path (Bayer2Ycc into job +0xD8, face detection,
 *   beauty, Ycc2Jpeg from that YC) instead of the one-pass develop.
 * - rec_face_detect: for our routed job, after the stock call, the callback on the YC; "found" = 1
 *   when it returned 0, else 0 and D0 = 0, which makes the stock code mark job +0xDF = 1 and develop
 *   again in one pass from the untouched raw data: the stock still.
 * - rec_beauty: skipped for a job whose callback returned 0, stock for every other.
 * - rec_view_develop (REC_VIEW, installed by fenykl_still_view_install): after the stock develop of
 *   an armed Rec View that passes the settings gate, the view callback on its area.
 * While armed, a one-byte code patch sends the REC set-up's sv mode-0 exit to its mode-2 exit, so
 * the imgwork heap the two-stage block comes from exists (fenykl_still_arm); the gate leaves the
 * rest of mode 0 stock.
 */
#include <still.h>
#include <body.h>

#define STILL_SEC3 0x04u		/* section_loaded bit of sec3 (REC code) */

/* REC job and shot record */
#define STILL_JOB_KIND 0x44u		/* u16 */
#define STILL_JOB_SHOT 0xBCu
#define STILL_JOB_YC 0xD8u		/* the two-stage YC block */
#define STILL_JOB_FALLBACK 0xDFu	/* u8, 1 = develop in one pass */
#define STILL_JOB_FILE 0x110u		/* u16 (movhu at 0x604F25EA): 1 JPEG (every camera run), 3 ORF */
#define STILL_SHOT_PMODE 0x482Bu	/* u8 Picture Mode: 2 Natural, 8 e-Portrait */
#define STILL_SHOT_PSIZE 0x481Au	/* u16 JPEG pixel size index (prop 0x8161[quality]), 0 = L */
#define STILL_SHOT_BEAUTY 0x177Au	/* u16, the stock beauty's 1 on success */
#define STILL_KIND_JPEG 0x1001u
#define STILL_KIND_VIEW 0x2001u		/* the Rec View develop (also 0x2002 inside its call) */
#define STILL_JOB_VFLAGS 0xD0u		/* u16: 0x2000 a view JPEG too (Wi-Fi), 0x4000 format 0x3E2 */
#define STILL_VFLAG_JPEG 0x2000u
#define STILL_JOB_VCOPY 0x60u		/* u16: 1 on kind 0x2002, which runs the develop as 0x2001 */
#define STILL_FILE_JPEG 1u
#define STILL_PMODE_NATURAL 2u

/* settings that refuse a job: sequential drive and the brackets with their own take paths */
#define STILL_PROP_SEQ 0x8391u		/* 1 sequential */
#define STILL_PROP_BKT_AE 0x85F1u	/* 1 AE, 4 HDR */
#define STILL_PROP_BKT_FL 0x96C1u	/* flash bracket count */
#define STILL_PROP_BKT_FOCUS 0x96E2u
#define STILL_PROP_QUALITY 0x8141u	/* 4 RAW, 3 a fourth file kind; JPEG 0, 1, 2, 5, 8 */
#define STILL_PROP_RAW 0x8231u		/* 1 with an ORF (RAW, RAW+JPEG) */
#define STILL_PROP_DTC 0x83C1u		/* 1 digital tele-converter (shot digital zoom from 0x8372) */
#define STILL_QUALITY_RAW 4u
#define STILL_QUALITY_KIND2 3u

/* the YC as rec_src_yc describes it */
#define STILL_YC_FMT 0x302u
#define STILL_YC_MAX 0x1E60000u		/* one half of the two-stage block */
#define STILL_WORK_SIZE 0x1EFB851u	/* the stock beauty's work area at block +STILL_YC_MAX */
#define STILL_WORK_ALIGN 64u
#define STILL_DIM_MAX 0x2000u		/* the size product fits 32 bits */
#define STILL_CACHED(a) (((a) & 0x1FFFFFFFu) | 0x60000000u)

/* PRIM pool descriptor (the shot body group's fenykl_shot_cond reads the same words) */
#define STILL_POOL_USED 0x04u		/* u32 in-use mask, bit n = block n */
#define STILL_PRIM_RESERVE 0x40u	/* u32 imgwork reserve mask */
#define STILL_SEQ_BASE 1u		/* seq_kind of the Base sequence */

/* imgwork heap object: allocations live when these two u16 differ (0x605092F9) */
#define STILL_HEAP_A 0x10u
#define STILL_HEAP_B 0x50u
#define STILL_NHEAPS 2u
#define STILL_IMGWORK_CLAIMED 0x1u	/* data.imgwork_state: the reserve claimed */
#define STILL_IMGWORK_FAILED 0x2u	/* data.imgwork_state: the allocator returns 0 */

#define STILL_DIAL_KEY 0x02021901u	/* ui_key_get_state: the mode dial's value */
#define STILL_DIAL_M 4u			/* 1 P, 2 A, 3 S, 4 M */

/* IMGPRO_CTRL_SRC as rec_src_yc fills it. */
struct still_desc {
	uint32_t addr;
	uint32_t addr_c;
	uint16_t fmt;
	uint16_t mem_hw;	/* pixels per row in memory */
	uint16_t use_hw;
	uint16_t use_vw;
	uint16_t size_w, size_h;
	uint16_t off_x, off_y;
	uint16_t ctr_x, ctr_y;
};

/* The view destination as rec_view_dst fills it (0x18 bytes). */
struct still_vdesc {
	uint32_t addr;
	uint32_t addr_c;
	uint16_t fmt;
	uint16_t mem_hw;	/* pixels per row of the display buffer */
	uint16_t w, h;
	uint16_t x, y;
	uint8_t flag;
	uint8_t pad[3];
};

/* What became of our job, for its log line. */
enum still_res {
	STILL_R_NONE,		/* no callback: not routed, or the develop failed before the face step */
	STILL_R_DONE,		/* callback 0: the YC encoded */
	STILL_R_FAILED,		/* callback < 0: stock one-pass */
	STILL_R_FACE,		/* stock face detection failed: stock one-pass */
	STILL_R_GUARD,		/* the YC failed a guard: stock one-pass */
	STILL_R_HEAP,		/* the imgwork heap gone at the route: stock one-pass */
};

static const char *const still_res_names[] = {
	"no callback", "done", "callback failed, stock", "face detection failed, stock",
	"YC guard failed, stock", "imgwork heap gone at the route, stock",
};

/* Rec View counters, for the status line. */
struct still_view_stats {
	uint32_t jobs;		/* armed Rec View develops of kind 0x2001 */
	uint32_t calls;		/* callbacks that returned 0 */
	uint32_t fails;		/* callbacks that returned < 0 (developed again) */
	uint32_t skipped;	/* left stock by the gate or the geometry */
};

struct still_state {
	fenykl_still_fn fn;
	bool installed;
	volatile bool armed;
	bool planned;		/* the REC set-up patched to keep the imgwork heap */
	/* REC_IMAGE side: the job inside rec_jpeg_exec that latched the arm, 0 none */
	uint32_t job;
	bool routed;		/* its route was forced */
	bool passed;		/* its callback returned 0: skip its beauty */
	enum still_res res;
	int code;		/* the callback's result, the face result or the failed guard */
	struct fenykl_still_stats st;
	/* Rec View */
	fenykl_still_view_fn view_fn;
	bool view_installed;
	struct still_view_stats vst;
};

FENYKL_LOG_MODULE(fenykl_still_log, "still", FENYKL_LOG_INFO);

static struct still_state still;

static uint32_t still_u32(uint32_t a)
{
	return fenykl_dram_ptr(a, 4) ? fenykl_rd32(a) : 0;
}

static uint32_t still_u16(uint32_t a)
{
	return fenykl_dram_ptr(a, 2) ? fenykl_rd16(a) : 0;
}

static uint32_t still_u8(uint32_t a)
{
	return fenykl_dram_ptr(a, 1) ? fenykl_rd8(a) : 0;
}

/* Element 0 of a property, read as the firmware's getter does; ~0 when not registered. */
static uint32_t still_prop(unsigned int id)
{
	uint32_t p = fbody_prop_obj(id);

	if ((id & 7u) == 4u)
		return fenykl_dram_ptr(p, 4) ? fenykl_rd32(p) : ~0u;
	if ((id & 7u) == 2u)
		return fenykl_dram_ptr(p, 2) ? fenykl_rd16(p) : ~0u;
	return fenykl_dram_ptr(p, 1) ? fenykl_rd8(p) : ~0u;
}

/* --- rec_jpeg_exec: the per-job latch --- */

/* The PRIM blocks in use but the imgwork reserve's while the reserve is claimed: imgbuff_alloc
   (0x6050AC48, test 0x6050C7C8) tests only the in-use mask, so takes may sit in the reserve. */
static uint32_t still_prim_busy(void)
{
	uint32_t m = fenykl_rd32(FW_POOL_PRIM + STILL_POOL_USED);

	if (fenykl_rd16(FW_IMGWORK_STATE) & STILL_IMGWORK_CLAIMED)
		m &= ~fenykl_rd32(FW_POOL_PRIM + STILL_PRIM_RESERVE);
	return m;
}

static unsigned int still_prim_used(void)
{
	uint32_t m = still_prim_busy();
	unsigned int n = 0;

	for (; m; m &= m - 1u)
		n++;
	return n;
}

/* The allocator's two return-0 states: the two-stage block would be address 0. */
static const char *still_refuse_heap(void)
{
	if (!fenykl_rd16(FW_IMGWORK_MODE))
		return "imgwork heap off";
	if (fenykl_rd16(FW_IMGWORK_STATE) & STILL_IMGWORK_FAILED)
		return "imgwork heap failed";
	return NULL;
}

/* The settings part of the gate, shared with the Rec View. Only Natural is camera-proven on the
   forced route; e-Portrait routes itself and needs its beauty. */
static const char *still_refuse_shot(uint32_t shot)
{
	if (!shot)
		return "no shot record";
	if (still_u8(shot + STILL_SHOT_PMODE) != STILL_PMODE_NATURAL)
		return "Picture Mode";
	if (still_prop(STILL_PROP_SEQ))
		return "sequential drive";
	if (still_prop(STILL_PROP_BKT_AE) || still_prop(STILL_PROP_BKT_FL) ||
	    still_prop(STILL_PROP_BKT_FOCUS))
		return "bracketing";
	/* multiple exposure, panorama, the picture brackets: their own sequence classes */
	if (fenykl_rd16(FW_SEQ_KIND) != STILL_SEQ_BASE)
		return "sequence kind";
	return still_refuse_heap();
}

/* NULL if an armed JPEG job may be ours, else why not. */
static const char *still_refuse(uint32_t j)
{
	const char *why;

	if (still_u16(j + STILL_JOB_FILE) != STILL_FILE_JPEG)
		return "file kind";
	if (still_u8(j + STILL_JOB_FALLBACK) == 1u)
		return "fallback marked";
	why = still_refuse_shot(still_u32(j + STILL_JOB_SHOT));
	if (why)
		return why;
	/* the two-stage path allocates its ~61 MiB block after the route from the imgwork heap, which
	   the arm keeps planned; its first claim of the reserve retries while a reserve PRIM block is
	   in use: only with the job's own raw block in use (the reserve masked while claimed) */
	if (still_prim_used() > 1u)
		return "PRIM blocks in use";
	return NULL;
}

static unsigned int still_on_exec(void *job)
{
	uint32_t j = (uint32_t)job;
	const char *why;
	unsigned int r;

	if (still_u16(j + STILL_JOB_KIND) != STILL_KIND_JPEG)
		return FENYKL_ORIG(rec_jpeg_exec)(job);
	still.st.jobs++;
	if (!still.armed)
		return FENYKL_ORIG(rec_jpeg_exec)(job);
	why = still_refuse(j);
	if (why) {
		still.st.skipped++;
		fenykl_log_warn(&fenykl_still_log, "job %08x: stock, %s (Picture Mode %u)", j, why,
				still_u8(still_u32(j + STILL_JOB_SHOT) + STILL_SHOT_PMODE));
		return FENYKL_ORIG(rec_jpeg_exec)(job);
	}
	still.routed = false;
	still.passed = false;
	still.res = STILL_R_NONE;
	still.code = 0;
	still.job = j;
	r = FENYKL_ORIG(rec_jpeg_exec)(job);
	still.job = 0;
	still.passed = false;
	fenykl_log_info(&fenykl_still_log, "job %08x: %s (%d)", j, still_res_names[still.res],
			still.code);
	return r;
}
FENYKL_HOOK(rec_jpeg_exec, still_on_exec);

/* --- rec_yc_route: two-stage for our job --- */

static unsigned int still_on_route(void *job)
{
	uint32_t j = (uint32_t)job;
	unsigned int r = FENYKL_ORIG(rec_yc_route)(job);

	if (r || !j || j != still.job || still_u8(j + STILL_JOB_FALLBACK) == 1u)
		return r;
	if (!still.routed) {
		/* the gate's heap checks again, just before the allocation that follows the route */
		const char *why = still_refuse_heap();

		/* the develop asks again (rec_src_yc, the dst selectors): the job is stock from here */
		if (why) {
			still.job = 0;
			still.st.skipped++;
			still.res = STILL_R_HEAP;
			fenykl_log_warn(&fenykl_still_log, "job %08x: stock, %s at the route", j, why);
			return r;
		}
		still.routed = true;
		still.st.routed++;
	}
	return 1;
}
FENYKL_HOOK(rec_yc_route, still_on_route);

/* --- rec_face_detect: the callback --- */

/* The job's YC from rec_src_yc into yc (uncached alias); 0, else the failed guard (-1 .. -4). */
static int still_geometry(uint32_t j, struct fenykl_still_yc *yc)
{
	struct still_desc d = { 0 };
	uint32_t addr = still_u32(j + STILL_JOB_YC), c, size;

	if (!addr)
		return -1;
	fw_rec_src_yc((void *)j, &d);
	if (d.mem_hw > STILL_DIM_MAX || d.use_vw > STILL_DIM_MAX)
		return -2;
	c = STILL_CACHED(d.addr);
	size = (uint32_t)d.mem_hw * 2u * d.use_vw;
	/* rec_src_yc gives the PRIM block instead unless the route holds: addr == job +0xD8 */
	if (d.addr != addr || d.addr_c || d.fmt != STILL_YC_FMT)
		return -3;
	if ((d.addr & 3u) || (d.mem_hw & 1u) || (d.use_hw & 1u) || !d.use_hw ||
	    d.use_hw > d.mem_hw || !d.use_vw || size > STILL_YC_MAX || !fenykl_dram_ptr(d.addr, 4) ||
	    c < FW_IMAGE_ARENA || size > FW_DRAM_END - c ||
	    STILL_YC_MAX + STILL_WORK_SIZE > FW_DRAM_END - c)
		return -4;
	yc->base = (uint32_t)FENYKL_UNCACHED(c);
	yc->pitch = d.mem_hw * 2u;
	yc->w = d.use_hw;
	yc->h = d.use_vw;
	yc->job = j;
	/* the work area, its start rounded up to a 64-byte line */
	yc->scratch = (yc->base + STILL_YC_MAX + STILL_WORK_ALIGN - 1u) & ~(STILL_WORK_ALIGN - 1u);
	yc->scratch_size = STILL_WORK_SIZE - (yc->scratch - yc->base - STILL_YC_MAX);
	return 0;
}

static void still_call(volatile uint16_t *found, const struct fenykl_still_yc *yc)
{
	int r;

	/* no line of the YC may stay cached from before the develop */
	fenykl_dcache_flush();
	r = still.fn(yc);
	/* every changed line reaches DRAM before Ycc2Jpeg starts the encoder */
	fenykl_dcache_flush();
	still.code = r;
	if (r < 0) {
		still.st.fails++;
		still.res = STILL_R_FAILED;
		return;
	}
	still.st.calls++;
	still.res = STILL_R_DONE;
	still.passed = true;
	*found = 1;
}

static unsigned int still_on_face(void *job, void *found)
{
	uint32_t j = (uint32_t)job;
	unsigned int r = FENYKL_ORIG(rec_face_detect)(job, found);
	volatile uint16_t *flag = found;
	struct fenykl_still_yc yc;
	int g;

	if (!j || j != still.job || !still.routed)
		return r;
	/* ours: no stock face or beauty on a routed job; "not found" develops the stock still */
	*flag = 0;
	if (r) {
		still.st.skipped++;
		still.res = STILL_R_FACE;
		still.code = (int)r;
		return 0;
	}
	g = still_geometry(j, &yc);
	if (g) {
		still.st.skipped++;
		still.res = STILL_R_GUARD;
		still.code = g;
		return 0;
	}
	still_call(flag, &yc);
	return 0;
}
FENYKL_HOOK(rec_face_detect, still_on_face);

/* --- rec_beauty: skipped after a callback --- */

static unsigned int still_on_beauty(void *job)
{
	uint32_t j = (uint32_t)job, shot;

	if (!j || j != still.job || !still.passed)
		return FENYKL_ORIG(rec_beauty)(job);
	still.passed = false;
	/* the stock beauty's mark of a done pass, before Ycc2Jpeg (as on every camera run) */
	shot = still_u32(j + STILL_JOB_SHOT);
	if (fenykl_dram_ptr(shot + STILL_SHOT_BEAUTY, 2))
		fenykl_wr16(shot + STILL_SHOT_BEAUTY, 1);
	return 0;
}
FENYKL_HOOK(rec_beauty, still_on_beauty);

/* --- rec_view_develop: the Rec View callback --- */

/* NULL if the shot's still will reach the still callback as an L-size JPEG, else why not: the view
   shows what the still gets. The JPEG job's fallback mark is unknown at the view. */
static const char *still_view_refuse(uint32_t shot)
{
	const char *why = still_refuse_shot(shot);
	uint32_t q = still_prop(STILL_PROP_QUALITY);

	if (why)
		return why;
	if (still_prop(STILL_PROP_RAW) || q == STILL_QUALITY_RAW || q == STILL_QUALITY_KIND2 ||
	    q == ~0u)
		return "record mode";
	if (still_u16(shot + STILL_SHOT_PSIZE))
		return "image size";
	if (still_prop(STILL_PROP_DTC))
		return "digital tele-converter";
	if (still_prim_used() > 1u)
		return "PRIM blocks in use";
	return NULL;
}

/* The view area of job j into v (uncached alias); NULL, else why not. */
static const char *still_view_geometry(uint32_t j, struct fenykl_still_yc *v)
{
	struct still_vdesc d = { 0 };
	uint32_t c, end;

	fw_rec_view_dst((void *)j, &d);
	if (d.addr_c || d.fmt != STILL_YC_FMT)
		return "format";
	c = STILL_CACHED(d.addr);
	end = c + ((uint32_t)(d.y + d.h) * d.mem_hw) * 2u;
	if (!d.w || !d.h || (d.w & 1u) || (d.x & 1u) || d.mem_hw > STILL_DIM_MAX ||
	    d.y + d.h > STILL_DIM_MAX || d.x + d.w > d.mem_hw || (d.addr & 3u) || (d.mem_hw & 1u) ||
	    !fenykl_dram_ptr(d.addr, 4) || end > FW_DRAM_END || end <= c)
		return "geometry";
	v->base = (uint32_t)FENYKL_UNCACHED(c + ((uint32_t)d.y * d.mem_hw + d.x) * 2u);
	v->pitch = d.mem_hw * 2u;
	v->w = d.w;
	v->h = d.h;
	v->job = j;
	v->scratch = 0;
	v->scratch_size = 0;
	return NULL;
}

static unsigned int still_on_view(void *job)
{
	uint32_t j = (uint32_t)job;
	unsigned int r = FENYKL_ORIG(rec_view_develop)(job);
	struct still_view_stats *vs = &still.vst;
	struct fenykl_still_yc v;
	const char *why;
	int cr;

	if (!still.view_fn || !still.armed || still_u16(j + STILL_JOB_KIND) != STILL_KIND_VIEW ||
	    still_u16(j + STILL_JOB_VCOPY))
		return r;
	vs->jobs++;
	if (r & 0xFFFFu)
		why = "develop failed";
	else if (still_u16(j + STILL_JOB_VFLAGS) & STILL_VFLAG_JPEG)
		why = "view JPEG";
	else
		why = still_view_refuse(still_u32(j + STILL_JOB_SHOT));
	if (!why)
		why = still_view_geometry(j, &v);
	if (why) {
		vs->skipped++;
		fenykl_log_info(&fenykl_still_log, "view %08x: stock, %s (%u)", j, why, r & 0xFFFFu);
		return r;
	}
	cr = still.view_fn(&v);
	if (cr >= 0) {
		vs->calls++;
		fenykl_log_info(&fenykl_still_log, "view %08x: done", j);
		return r;
	}
	/* the raw data is untouched: the stock view again */
	vs->fails++;
	r = FENYKL_ORIG(rec_view_develop)(job);
	fenykl_log_warn(&fenykl_still_log, "view %08x: callback %d, developed again (%u)", j, cr,
			r & 0xFFFFu);
	return r;
}
FENYKL_HOOK(rec_view_develop, still_on_view);

/* --- plugin side --- */

/* In install order: the beauty before the face (a forced "found" never meets the stock beauty),
   the face before the route, the job latch last (nothing is ours before every hook is in). */
static struct fenykl_hook *const still_hooks[] = {
	&fenykl_hook_rec_beauty, &fenykl_hook_rec_face_detect, &fenykl_hook_rec_yc_route,
	&fenykl_hook_rec_jpeg_exec,
};
#define STILL_NHOOKS (sizeof(still_hooks) / sizeof(still_hooks[0]))

/* REC idle: the spans have instruction boundaries inside the patched bytes. */
static int still_rec_idle(void)
{
	if (!(fenykl_rd8(FW_SECTION_LOADED) & STILL_SEC3))
		return FENYKL_STILL_EAGAIN;
	if (still_prim_busy())
		return FENYKL_STILL_EAGAIN;
	return 0;
}

int fenykl_still_install(fenykl_still_fn fn)
{
	unsigned int i;
	int r = 0;

	if (!fn)
		return FENYKL_STILL_EINVAL;
	still.fn = fn;
	if (still.installed)
		return 0;
	r = still_rec_idle();
	if (r)
		return r;
	for (i = 0; i < STILL_NHOOKS && !r; i++)
		r = fenykl_hook_install(still_hooks[i]);
	if (!r) {
		still.installed = true;
		fenykl_log_info(&fenykl_still_log, "installed");
		return 0;
	}
	fenykl_log_err(&fenykl_still_log, "install %u: %d, rolled back", i - 1, r);
	while (i-- > 0)
		fenykl_hook_remove(still_hooks[i]);
	return r;
}

int fenykl_still_view_install(fenykl_still_view_fn fn)
{
	int r;

	if (!fn)
		return FENYKL_STILL_EINVAL;
	still.view_fn = fn;
	if (still.view_installed)
		return 0;
	r = still_rec_idle();
	if (!r)
		r = fenykl_hook_install(&fenykl_hook_rec_view_develop);
	if (r == FENYKL_STILL_EAGAIN)
		return r;
	fenykl_log_info(&fenykl_still_log, "view hook %d", r);
	still.view_installed = !r;
	return r;
}

bool fenykl_still_dial_pasm(void)
{
	uint32_t d = fw_ui_key_get_state(STILL_DIAL_KEY);

	return d >= 1u && d <= STILL_DIAL_M;
}

/* The REC set-up's sv mode-0 exit (a ble displacement) and the byte that sends it to its mode-2
   exit 0x604FA134. */
#define STILL_PLAN_STOCK 0x06u
#define STILL_PLAN_ON 0x02u

/* A mode switch while a heap holds an allocation makes the allocator return 0 until it drains. */
static int still_plan_idle(void)
{
	int r = still_rec_idle();

	if (r)
		return r;
	for (unsigned int i = 0; i < STILL_NHEAPS; i++) {
		uint32_t h = still_u32(FW_IMGWORK_HEAPS + 4u * i);

		if (still_u16(h + STILL_HEAP_A) != still_u16(h + STILL_HEAP_B))
			return FENYKL_STILL_EAGAIN;
	}
	return 0;
}

/* One byte: on an error it holds what it held (EBYTES writes nothing, the others write it back). */
static int still_plan_patch(bool on)
{
	uint8_t from = on ? STILL_PLAN_STOCK : STILL_PLAN_ON;
	uint8_t to = on ? STILL_PLAN_ON : STILL_PLAN_STOCK;
	int r = fenykl_code_patch(FW_REC_PLAN_SV_EXIT, &from, &to, 1);

	if (r)
		fenykl_log_err(&fenykl_still_log, "plan %s patch: %d, the plan stays %s", on ? "on" : "off", r,
			       on ? "off" : "on");
	return r;
}

int fenykl_still_arm(bool on)
{
	const char *why;
	int r;

	/* no job latches after a disarm, whenever the plan follows */
	if (!on)
		still.armed = false;
	if (on == still.planned) {
		still.armed = on;
		return 0;
	}
	r = still_plan_idle();
	if (!r)
		r = still_plan_patch(on);
	if (r)
		return r;
	still.planned = on;
	/* the set-up again, as a setting change runs it: the mode follows the patch */
	fw_rec_plan();
	fenykl_log_info(&fenykl_still_log, "plan %s: imgwork mode %u, reserve %03x", on ? "on" : "off",
			fenykl_rd16(FW_IMGWORK_MODE), fenykl_rd32(FW_POOL_PRIM + STILL_PRIM_RESERVE));
	/* a stock set-up run interleaved, or a mode-0 case the patch leaves: the gate keeps jobs
	   stock until the next setting change plans a heap */
	why = on ? still_refuse_heap() : NULL;
	if (why)
		fenykl_log_warn(&fenykl_still_log, "plan on: %s (state %x)", why,
				fenykl_rd16(FW_IMGWORK_STATE));
	still.armed = on;
	return 0;
}

void fenykl_still_get_stats(struct fenykl_still_stats *s)
{
	*s = still.st;
}

void fenykl_still_status(void)
{
	const struct fenykl_still_stats *s = &still.st;

	fenykl_log_info(&fenykl_still_log, "status: installed %u armed %u plan %u, imgwork mode %u",
			still.installed, still.armed, still.planned, fenykl_rd16(FW_IMGWORK_MODE));
	fenykl_log_info(&fenykl_still_log, "status: jobs %u routed %u", s->jobs, s->routed);
	fenykl_log_info(&fenykl_still_log, "status: calls %u fails %u skipped %u", s->calls,
			s->fails, s->skipped);
	if (still.view_installed)
		fenykl_log_info(&fenykl_still_log, "status: view jobs %u calls %u fails %u skipped %u",
				still.vst.jobs, still.vst.calls, still.vst.fails, still.vst.skipped);
}
