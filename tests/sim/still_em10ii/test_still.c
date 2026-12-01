/* Still pixel hook (sdk/lib/still_em10ii.c) in the GDB simulator: the four REC hooks installed on
   mocks at their real addresses with their real spans (fw.S), jobs run through the mocked stock
   rec_jpeg_exec; the imgwork plan on a stand-in of the REC set-up (fw.S rec_plan). plugin_main sets sim_exit_code to the failure bit mask (0 = pass):
     1   install: fn NULL refused; EAGAIN before sec3 is loaded and with a PRIM frame in flight,
         the entries untouched; then installed, idempotent, the entry holds the jmp
     2   unarmed Natural JPEG job: stock one pass, no route forced, no face, no callback
     4   unarmed e-Portrait: stock two-stage, stock face and beauty, encode; without a face the
         stock fallback; no callback
     8   armed Natural: routed, the callback once on the YC (uncached base, pitch, size, job, scratch) with a
         D-cache write-back before and after, no stock beauty, the YC encoded, shot +0x177A = 1,
         job +0x0E = 0, the stats; the same job record again gives a second clean pass
     16  callback < 0: the stock fallback (one pass, not routed again), no beauty, job +0x0E = 0
     32  a face in the frame with a YC that fails a guard, and a failed face detection: no callback,
         no stock beauty, the stock fallback with job +0x0E = 0
     64  armed jobs left stock: e-Portrait (its own route, face and beauty), sequential drive,
         bracketing, an unregistered prop, a marked fallback, another file kind (u16), another
         sequence kind, a second PRIM block in use, a block of the imgwork reserve in use without
         the claim (with the claim the reserve is not counted), imgwork mode 0, the imgwork heap
         failed (bit 1 of data.imgwork_state; bit 0 alone routes), either of the two set between
         the gate and the route (at the route: not routed); kind 0x1004 is not counted
     128 the latch: a disarm inside a routed job (REC busy) returns EAGAIN with the latch off at
         once and still completes the job (callback, beauty skipped, encode), the next job stock
         with the plan still on; an arm then takes the latch alone (no set-up run) and the next
         job is ours; an arm inside an unarmed e-Portrait job is refused, that job and the next
         stock; an arm at REC idle makes the next job ours
     200 + n (only when all of the above pass) Rec View (rec_view_develop), failed at check n
         (20 + i: refusal i of the loop): install refusals and the jmp; unarmed stock; armed: the
         callback once after the develop on the view area (uncached base at the window, pitch,
         size, job, no scratch); a callback < 0 develops again; left stock without a callback:
         kind 0x2002 (job +0x60), a failed develop, a view JPEG, the settings gate, an ORF
         (RAW+JPEG), RAW, the fourth file kind, an unregistered quality, a size below L, the
         digital tele-converter, a second PRIM block in use, format 0x3E2, a window past the row,
         a second plane, imgwork mode 0, the imgwork heap failed
     150 + n (only when all of the above pass) the imgwork plan (rec_plan, fw.S), failed at check
         n: stock plans mode 0; the arm patches the sv exit, runs the set-up once, mode 2; set-up
         runs while armed: the low sv 2, prop 0xE2D1 0 (left stock), mode 1 and 2 left; an arm
         again runs nothing; EAGAIN with a PRIM block in use, a reserve block in use without the
         claim, a live imgwork allocation, sec3 out, the byte kept; the disarm at idle restores
         the byte and stock's mode 0; an arm with prop 0xE2D1 set: mode 0, the next job stock;
         stock's own modes 1 and 2 kept through arm and disarm; an unexpected byte at the exit:
         FENYKL_HOOK_EBYTES, the byte kept, no set-up run, not armed */
#include <still.h>
#include <body.h>

unsigned int call_exec(uint32_t job);
unsigned int call_view(uint32_t job);

/* fw.S counters */
enum {
	MK_TWO, MK_ENC, MK_FALL, MK_ONE, MK_FACE, MK_BEAUTY, MK_ROUTE, MK_FALL_ROUTE, MK_FLUSH,
	MK_VDEV, MK_PLAN, MK_N
};
volatile uint32_t mock[MK_N];
/* rec_plan's inputs: prop 0xE2D1, a mode-1 case, the sv, the threshold */
volatile uint32_t plan_in[4];
uint32_t sim_exit_code = 99;

#define J_STATUS 0x0Eu
#define J_KIND 0x44u
#define J_SHOT 0xBCu
#define J_YC 0xD8u
#define J_FALLBACK 0xDFu
#define J_FOUND 0xE2u		/* the stock face detection's *found */
#define J_FRES 0xE4u		/* its D0 */
#define J_FILE 0x110u
#define J_DESC 0x120u
#define J_VRES 0xE6u		/* the view develop's result */
#define J_VCOPY 0x60u
#define J_VFLAGS 0xD0u
#define J_VDESC 0x140u
#define S_BEAUTY 0x177Au
#define S_PMODE 0x482Bu
#define S_PSIZE 0x481Au

#define YC_CACHED 0x63400000u
#define YC 0xA3400000u
#define YC_W 60u
#define YC_PITCH 128u
#define YC_H 8u

static uint32_t job_mem[0x160 / 4];
static uint32_t shot_mem[0x4900 / 4];
#define N_PROPS 7u
static uint32_t prop_val[N_PROPS];
/* the still gate's four, then quality, RAW and the digital tele-converter (the view's) */
static const uint16_t props[N_PROPS] = { 0x8391, 0x85F1, 0x96C1, 0x96E2, 0x8141, 0x8231, 0x83C1 };

static struct {
	unsigned int calls;
	int ret;
	struct fenykl_still_yc yc;
	uint32_t flushes;	/* mock[MK_FLUSH] at the call */
	int face_action;	/* 1 disarm, 2 arm inside the face detection */
	int route_action;	/* 1 imgwork mode 0, 2 the heap failed, inside the stock route */
	bool route_restore;	/* the heap back at the next route ask */
	int arm_r;		/* what that arm returned */
} t;

static int on_still(const struct fenykl_still_yc *yc)
{
	t.calls++;
	t.yc = *yc;
	t.flushes = mock[MK_FLUSH];
	*(volatile uint32_t *)((yc->base & 0x1FFFFFFFu) | 0x60000000u) = 0x11223344u;
	return t.ret;
}

void c_face(void)
{
	if (t.face_action == 1)
		t.arm_r = fenykl_still_arm(false);
	else if (t.face_action == 2)
		t.arm_r = fenykl_still_arm(true);
	t.face_action = 0;
}

void c_route(void)
{
	if (t.route_restore) {
		fenykl_wr16(FW_IMGWORK_MODE, 2);
		fenykl_wr16(FW_IMGWORK_STATE, 0);
	}
	t.route_restore = t.route_action != 0;
	if (t.route_action == 1)
		fenykl_wr16(FW_IMGWORK_MODE, 0);
	else if (t.route_action == 2)
		fenykl_wr16(FW_IMGWORK_STATE, 2);
	t.route_action = 0;
}

static uint32_t jb(void)
{
	return (uint32_t)job_mem;
}

/* Arms or disarms with REC idle (no PRIM block in use). */
static int arm(bool on)
{
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 0);
	return fenykl_still_arm(on);
}

static void set_prop(unsigned int i, uint32_t v, bool registered)
{
	prop_val[i] = v;
	fenykl_wr32(FW_PROP_TABLE + 8u * (props[i] >> 4) + 4u, registered ? (uint32_t)&prop_val[i] : 0);
}

/* A Natural LN JPEG job, single drive, its YC described by rec_src_yc; no face. */
static void job_reset(unsigned int pmode)
{
	uint32_t j = jb(), s = (uint32_t)shot_mem;

	for (unsigned int i = 0; i < sizeof(job_mem) / 4; i++)
		job_mem[i] = 0;
	fenykl_wr16(s + S_BEAUTY, 0);
	fenykl_wr8(s + S_PMODE, pmode);
	fenykl_wr16(s + S_PSIZE, 0);
	fenykl_wr16(j + J_KIND, 0x1001);
	fenykl_wr32(j + J_SHOT, s);
	fenykl_wr32(j + J_YC, YC);
	fenykl_wr8(j + J_FALLBACK, 2);
	fenykl_wr16(j + J_FILE, 1);
	fenykl_wr32(j + J_DESC, YC);
	fenykl_wr16(j + J_DESC + 8, 0x302);
	fenykl_wr16(j + J_DESC + 10, YC_PITCH / 2);
	fenykl_wr16(j + J_DESC + 12, YC_W);
	fenykl_wr16(j + J_DESC + 14, YC_H);
	for (unsigned int i = 0; i < N_PROPS; i++)
		set_prop(i, 0, true);
	fenykl_wr16(FW_SEQ_KIND, 1);
	/* the job's own raw block */
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 1);
	for (unsigned int i = 0; i < MK_N; i++)
		mock[i] = 0;
	t.calls = 0;
	t.ret = 0;
	t.face_action = 0;
	t.route_action = 0;
	t.route_restore = false;
	fenykl_wr32(YC_CACHED, 0);
}

static bool counts(uint32_t two, uint32_t enc, uint32_t fall, uint32_t one, uint32_t face,
		   uint32_t beauty)
{
	return mock[MK_TWO] == two && mock[MK_ENC] == enc && mock[MK_FALL] == fall &&
	       mock[MK_ONE] == one && mock[MK_FACE] == face && mock[MK_BEAUTY] == beauty;
}

static bool status0(void)
{
	return fenykl_rd16(jb() + J_STATUS) == 0;
}

static unsigned int check_install(void)
{
	const volatile uint8_t *e = FENYKL_UNCACHED(fenykl_hook_rec_jpeg_exec.entry);
	unsigned int fail = 0;

	if (fenykl_still_install(NULL) != FENYKL_STILL_EINVAL)
		fail = 1;
	fenykl_wr8(FW_SECTION_LOADED, 0x03);
	if (fenykl_still_install(on_still) != FENYKL_STILL_EAGAIN || e[0] != 0x93)
		fail = 1;
	fenykl_wr8(FW_SECTION_LOADED, 0x07);
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 2);
	if (fenykl_still_install(on_still) != FENYKL_STILL_EAGAIN || e[0] != 0x93)
		fail = 1;
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 0);
	if (fenykl_still_install(on_still) || fenykl_still_install(on_still) || e[0] != 0xdc)
		fail = 1;
	return fail;
}

static unsigned int check_unarmed(void)
{
	struct fenykl_still_stats s;

	job_reset(2);
	call_exec(jb());
	fenykl_still_get_stats(&s);
	if (!counts(0, 0, 0, 1, 0, 0) || mock[MK_ROUTE] != 2 || mock[MK_FALL_ROUTE] || t.calls ||
	    s.jobs != 1 || s.routed)
		return 2;
	return 0;
}

static unsigned int check_eportrait(void)
{
	job_reset(8);
	fenykl_wr16(jb() + J_FOUND, 1);
	call_exec(jb());
	if (!counts(1, 1, 0, 0, 1, 1) || t.calls || !status0())
		return 4;
	job_reset(8);
	call_exec(jb());
	if (!counts(1, 0, 1, 0, 1, 0) || mock[MK_FALL_ROUTE] || t.calls || !status0())
		return 4;
	return 0;
}

static unsigned int check_armed(void)
{
	struct fenykl_still_stats s0, s;

	fenykl_still_get_stats(&s0);
	if (arm(true))
		return 8;
	for (int k = 0; k < 2; k++) {
		job_reset(2);
		call_exec(jb());
		if (!counts(1, 1, 0, 0, 1, 0) || t.calls != 1 || !status0() ||
		    fenykl_rd16((uint32_t)shot_mem + S_BEAUTY) != 1 ||
		    fenykl_rd32(YC_CACHED) != 0x11223344u)
			return 8;
		if (t.yc.base != YC || t.yc.pitch != YC_PITCH || t.yc.w != YC_W || t.yc.h != YC_H ||
		    t.yc.job != jb() || t.flushes != 1 || mock[MK_FLUSH] != 2 ||
		    t.yc.scratch != YC + 0x1E60000u || t.yc.scratch_size != 0x1EFB851u)
			return 8;
	}
	fenykl_still_get_stats(&s);
	if (s.jobs != s0.jobs + 2 || s.routed != s0.routed + 2 || s.calls != s0.calls + 2 ||
	    s.fails != s0.fails || s.skipped != s0.skipped)
		return 8;
	return 0;
}

static unsigned int check_fail(void)
{
	struct fenykl_still_stats s0, s;

	fenykl_still_get_stats(&s0);
	job_reset(2);
	t.ret = -5;
	call_exec(jb());
	fenykl_still_get_stats(&s);
	if (!counts(1, 0, 1, 0, 1, 0) || mock[MK_FALL_ROUTE] || t.calls != 1 || !status0() ||
	    s.fails != s0.fails + 1 || s.calls != s0.calls)
		return 16;
	return 0;
}

static unsigned int check_guards(void)
{
	struct fenykl_still_stats s0, s;

	fenykl_still_get_stats(&s0);
	job_reset(2);
	fenykl_wr16(jb() + J_FOUND, 1);
	fenykl_wr32(jb() + J_DESC, YC + YC_PITCH);
	call_exec(jb());
	if (!counts(1, 0, 1, 0, 1, 0) || t.calls || !status0())
		return 32;
	job_reset(2);
	fenykl_wr16(jb() + J_FOUND, 1);
	fenykl_wr16(jb() + J_DESC + 12, YC_PITCH);
	call_exec(jb());
	if (!counts(1, 0, 1, 0, 1, 0) || t.calls || !status0())
		return 32;
	job_reset(2);
	fenykl_wr16(jb() + J_FOUND, 1);
	fenykl_wr16(jb() + J_FRES, 5);
	call_exec(jb());
	fenykl_still_get_stats(&s);
	if (!counts(1, 0, 1, 0, 1, 0) || t.calls || !status0() || s.skipped != s0.skipped + 3)
		return 32;
	return 0;
}

static unsigned int check_refused(void)
{
	struct fenykl_still_stats s0, s;

	fenykl_still_get_stats(&s0);
	job_reset(8);
	fenykl_wr16(jb() + J_FOUND, 1);
	call_exec(jb());
	if (!counts(1, 1, 0, 0, 1, 1) || t.calls)
		return 64;
	for (unsigned int i = 0; i < 5; i++) {
		job_reset(2);
		if (i < 4)
			set_prop(i, 1, true);
		else
			set_prop(0, 0, false);
		call_exec(jb());
		if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
			return 64;
	}
	job_reset(2);
	fenykl_wr8(jb() + J_FALLBACK, 1);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 64;
	job_reset(2);
	fenykl_wr16(jb() + J_FILE, 0x101);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 64;
	job_reset(2);
	fenykl_wr16(FW_SEQ_KIND, 10);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 64;
	job_reset(2);
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 5);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 64;
	/* imgbuff_alloc may put a take in the reserve: counted unless the reserve is claimed */
	job_reset(2);
	fenykl_wr32(FW_POOL_PRIM + FBODY_PRIM_RESERVE, 0xE00);
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 0x201);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 64;
	job_reset(2);
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 0xE01);
	fenykl_wr16(FW_IMGWORK_STATE, 1);
	call_exec(jb());
	fenykl_wr16(FW_IMGWORK_STATE, 0);
	fenykl_wr32(FW_POOL_PRIM + FBODY_PRIM_RESERVE, 0);
	if (!counts(1, 1, 0, 0, 1, 0) || t.calls != 1)
		return 64;
	/* the heap gone between the gate and the route: not routed, nor at the develop's next ask
	   with the heap back */
	for (int a = 1; a <= 2; a++) {
		job_reset(2);
		t.route_action = a;
		call_exec(jb());
		if (!counts(0, 0, 0, 1, 0, 0) || mock[MK_ROUTE] != 2 || mock[MK_FALL_ROUTE] ||
		    t.calls)
			return 64;
	}
	/* the imgwork allocator's return-0 states: no heap planned, the heap failed */
	job_reset(2);
	fenykl_wr16(FW_IMGWORK_MODE, 0);
	call_exec(jb());
	fenykl_wr16(FW_IMGWORK_MODE, 2);
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 64;
	job_reset(2);
	fenykl_wr16(FW_IMGWORK_STATE, 3);
	call_exec(jb());
	fenykl_wr16(FW_IMGWORK_STATE, 1);
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 64;
	job_reset(2);
	call_exec(jb());
	fenykl_wr16(FW_IMGWORK_STATE, 0);
	if (!counts(1, 1, 0, 0, 1, 0) || t.calls != 1)
		return 64;
	job_reset(2);
	fenykl_wr16(jb() + J_KIND, 0x1004);
	call_exec(jb());
	fenykl_still_get_stats(&s);
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls || s.jobs != s0.jobs + 17 ||
	    s.skipped != s0.skipped + 15 || s.routed != s0.routed + 2)
		return 64;
	return 0;
}

static unsigned int check_latch(void)
{
	uint32_t runs;

	/* a disarm inside a routed job: refused while busy, the latch off at once, the job ours */
	job_reset(2);
	t.face_action = 1;
	call_exec(jb());
	if (!counts(1, 1, 0, 0, 1, 0) || t.calls != 1 || t.arm_r != FENYKL_STILL_EAGAIN)
		return 128;
	job_reset(2);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls || fenykl_rd8(FW_REC_PLAN_SV_EXIT) != 0x02)
		return 128;
	/* armed again before the plan followed: the latch alone, no set-up run, the next job ours */
	runs = mock[MK_PLAN];
	if (arm(true) || mock[MK_PLAN] != runs)
		return 128;
	job_reset(2);
	call_exec(jb());
	if (!counts(1, 1, 0, 0, 1, 0) || t.calls != 1)
		return 128;
	if (arm(false) || fenykl_rd8(FW_REC_PLAN_SV_EXIT) != 0x06)
		return 128;
	/* an arm inside an unarmed job: refused, that job and the next stock */
	job_reset(8);
	fenykl_wr16(jb() + J_FOUND, 1);
	t.face_action = 2;
	call_exec(jb());
	if (!counts(1, 1, 0, 0, 1, 1) || t.calls || t.arm_r != FENYKL_STILL_EAGAIN)
		return 128;
	job_reset(2);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 128;
	if (arm(true))
		return 128;
	job_reset(2);
	call_exec(jb());
	if (!counts(1, 1, 0, 0, 1, 0) || t.calls != 1)
		return 128;
	arm(false);
	return 0;
}

/* --- Rec View --- */

#define V_BUF 0xA3600000u
#define V_MEMW 96u		/* pixels per buffer row */
#define V_X 8u
#define V_Y 2u
#define V_W 64u
#define V_H 12u

static struct {
	unsigned int calls;
	int ret;
	struct fenykl_still_yc v;
	uint32_t dev;		/* develops before the call */
} tv;

static int on_view(const struct fenykl_still_yc *v)
{
	tv.calls++;
	tv.v = *v;
	tv.dev = mock[MK_VDEV];
	return tv.ret;
}

/* An armed-eligible Rec View job of a Natural shot: kind 0x2001, its window in V_BUF. */
static void view_reset(void)
{
	uint32_t j = jb();

	job_reset(2);
	fenykl_wr16(j + J_KIND, 0x2001);
	fenykl_wr16(j + J_FILE, 0);
	fenykl_wr32(j + J_VDESC, V_BUF);
	fenykl_wr16(j + J_VDESC + 8, 0x302);
	fenykl_wr16(j + J_VDESC + 10, V_MEMW);
	fenykl_wr16(j + J_VDESC + 12, V_W);
	fenykl_wr16(j + J_VDESC + 14, V_H);
	fenykl_wr16(j + J_VDESC + 16, V_X);
	fenykl_wr16(j + J_VDESC + 18, V_Y);
	tv.calls = 0;
	tv.ret = 0;
}

/* One view job: the develop count and the callback count; the result must be the develop's. */
static bool view_run(uint32_t dev, unsigned int calls)
{
	uint32_t want = fenykl_rd16(jb() + J_VRES);

	return call_view(jb()) == want && mock[MK_VDEV] == dev && tv.calls == calls;
}

static unsigned int check_view(void)
{
	const volatile uint8_t *e = FENYKL_UNCACHED(fenykl_hook_rec_view_develop.entry);
	uint32_t j = jb();

	if (fenykl_still_view_install(NULL) != FENYKL_STILL_EINVAL)
		return 1;
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 1);
	if (fenykl_still_view_install(on_view) != FENYKL_STILL_EAGAIN || e[0] != 0x93)
		return 2;
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 0);
	if (fenykl_still_view_install(on_view) || fenykl_still_view_install(on_view) || e[0] != 0xdc)
		return 3;
	view_reset();
	if (!view_run(1, 0))
		return 4;
	if (arm(true))
		return 4;
	view_reset();
	if (!view_run(1, 1) || tv.dev != 1 || tv.v.job != j || tv.v.w != V_W || tv.v.h != V_H ||
	    tv.v.pitch != V_MEMW * 2u || tv.v.base != V_BUF + (V_Y * V_MEMW + V_X) * 2u ||
	    tv.v.scratch || tv.v.scratch_size)
		return 5;
	view_reset();
	tv.ret = -3;
	if (!view_run(2, 1))
		return 6;
	for (unsigned int i = 0; i < 16; i++) {
		view_reset();
		if (i == 0)
			fenykl_wr16(j + J_VCOPY, 1);
		else if (i == 1)
			fenykl_wr16(j + J_VRES, 0x1F01);
		else if (i == 2)
			fenykl_wr16(j + J_VFLAGS, 0x2000);
		else if (i == 3)
			fenykl_wr8((uint32_t)shot_mem + S_PMODE, 8);
		else if (i == 4)
			set_prop(5, 1, true);
		else if (i == 5)
			set_prop(4, 4, true);
		else if (i == 6)
			set_prop(4, 3, true);
		else if (i == 7)
			set_prop(4, 0, false);
		else if (i == 8)
			fenykl_wr16((uint32_t)shot_mem + S_PSIZE, 13);
		else if (i == 9)
			set_prop(6, 1, true);
		else if (i == 10)
			fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 5);
		else if (i == 11)
			fenykl_wr16(j + J_VDESC + 8, 0x3E2);
		else if (i == 12)
			fenykl_wr16(j + J_VDESC + 16, V_MEMW - V_W + 2u);
		else if (i == 13)
			fenykl_wr32(j + J_VDESC + 4, V_BUF + 0x10000u);
		else if (i == 14)
			fenykl_wr16(FW_IMGWORK_MODE, 0);
		else
			fenykl_wr16(FW_IMGWORK_STATE, 2);
		if (!view_run(1, 0))
			return 20u + i;
		fenykl_wr16(FW_IMGWORK_MODE, 2);
		fenykl_wr16(FW_IMGWORK_STATE, 0);
	}
	/* a JPEG-only quality other than 0 passes */
	view_reset();
	set_prop(4, 5, true);
	if (!view_run(1, 1))
		return 9;
	arm(false);
	return 0;
}

/* --- the imgwork plan --- */

static uint32_t heap_mem[2][0x60 / 4];

static uint32_t mode(void)
{
	return fenykl_rd16(FW_IMGWORK_MODE);
}

static bool plan_byte(uint8_t sv)
{
	return fenykl_rd8(FW_REC_PLAN_SV_EXIT) == sv;
}

static void plan_set(uint32_t e2d1, uint32_t m1, uint32_t sv)
{
	plan_in[0] = e2d1;
	plan_in[1] = m1;
	plan_in[2] = sv;
	plan_in[3] = 10;
}

static unsigned int check_plan(void)
{
	uint32_t runs;

	for (unsigned int i = 0; i < 2; i++)
		fenykl_wr32(FW_IMGWORK_HEAPS + 4u * i, (uint32_t)heap_mem[i]);
	/* a silent single at low sv, disarmed: stock plans no heap */
	plan_set(0, 0, 5);
	fw_rec_plan();
	if (mode() != 0 || !plan_byte(0x06))
		return 1;
	runs = mock[MK_PLAN];
	if (arm(true) || mock[MK_PLAN] != runs + 1 || mode() != 2 || !plan_byte(0x02))
		return 2;
	/* setting changes while armed: the low sv gives 2; 0xE2D1, mode 1 and 2 stay stock */
	fw_rec_plan();
	if (mode() != 2)
		return 3;
	plan_set(1, 0, 5);
	fw_rec_plan();
	if (mode() != 0)
		return 3;
	plan_set(0, 1, 5);
	fw_rec_plan();
	if (mode() != 1)
		return 3;
	plan_set(0, 0, 50);
	fw_rec_plan();
	if (mode() != 2)
		return 3;
	plan_set(0, 0, 5);
	runs = mock[MK_PLAN];
	if (arm(true) || mock[MK_PLAN] != runs)
		return 4;
	/* busy: a PRIM block in use (in the reserve without the claim too), an imgwork allocation
	   live, REC code not loaded */
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 2);
	if (fenykl_still_arm(false) != FENYKL_STILL_EAGAIN || !plan_byte(0x02) ||
	    mock[MK_PLAN] != runs)
		return 5;
	fenykl_wr32(FW_POOL_PRIM + FBODY_PRIM_RESERVE, 0xE00);
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 0x200);
	if (fenykl_still_arm(false) != FENYKL_STILL_EAGAIN || !plan_byte(0x02) ||
	    mock[MK_PLAN] != runs)
		return 5;
	fenykl_wr32(FW_POOL_PRIM + FBODY_PRIM_RESERVE, 0);
	fenykl_wr32(FW_POOL_PRIM + FBODY_POOL_USED, 0);
	fenykl_wr16((uint32_t)heap_mem[1] + 0x10, 3);
	if (fenykl_still_arm(false) != FENYKL_STILL_EAGAIN || !plan_byte(0x02) ||
	    mock[MK_PLAN] != runs)
		return 6;
	fenykl_wr16((uint32_t)heap_mem[1] + 0x50, 3);
	fenykl_wr8(FW_SECTION_LOADED, 0x03);
	if (fenykl_still_arm(false) != FENYKL_STILL_EAGAIN || !plan_byte(0x02) ||
	    mock[MK_PLAN] != runs)
		return 7;
	fenykl_wr8(FW_SECTION_LOADED, 0x07);
	/* idle again: stock decides, and stock again on later setting changes */
	if (fenykl_still_arm(false) || mock[MK_PLAN] != runs + 1 || mode() != 0 ||
	    !plan_byte(0x06))
		return 8;
	plan_set(1, 0, 50);
	fw_rec_plan();
	if (mode() != 0)
		return 8;
	/* prop 0xE2D1 set: the arm leaves its mode 0, the gate the job */
	if (arm(true) || mode() != 0)
		return 9;
	job_reset(2);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls || arm(false) || mode() != 0)
		return 9;
	/* stock's own heap modes stay */
	plan_set(0, 0, 50);
	if (arm(true) || mode() != 2 || arm(false) || mode() != 2)
		return 10;
	plan_set(0, 1, 5);
	if (arm(true) || mode() != 1 || arm(false) || mode() != 1)
		return 11;
	/* unexpected code at the exit: refused, the byte kept, not armed */
	plan_set(0, 0, 5);
	fw_rec_plan();
	fenykl_wr8(FW_REC_PLAN_SV_EXIT, 0x07);
	runs = mock[MK_PLAN];
	if (arm(true) != FENYKL_HOOK_EBYTES || !plan_byte(0x07) || mock[MK_PLAN] != runs ||
	    mode() != 0)
		return 12;
	job_reset(2);
	call_exec(jb());
	if (!counts(0, 0, 0, 1, 0, 0) || t.calls)
		return 12;
	fenykl_wr8(FW_REC_PLAN_SV_EXIT, 0x06);
	return 0;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	unsigned int fail;

	(void)load_base;
	(void)image_size;
	fail = check_install();
	if (fail) {
		sim_exit_code = fail;
		return;
	}
	fail |= check_unarmed();
	fail |= check_eportrait();
	fail |= check_armed();
	fail |= check_fail();
	fail |= check_guards();
	fail |= check_refused();
	fail |= check_latch();
	if (!fail) {
		unsigned int v = check_view();

		fail = v ? 200u + v : 0;
	}
	if (!fail) {
		unsigned int v = check_plan();

		fail = v ? 150u + v : 0;
	}
	fenykl_still_status();
	sim_exit_code = fail;
}
