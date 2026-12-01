/* Hook install/remove, code byte patches and one-word code patches for the E-M10 II. The patch is
   written from CPU0 through the uncached alias with CPU0's interrupts and dispatch masked, the
   D-cache is written back and CPU0's I-cache is invalidated. CPU1/CPU2 are neither stopped nor
   invalidated (sdk/README.md, Hooks). */
#include "icache_seq.h"

#define JMP_SIZE 5

static struct fenykl_icache_stats icache;

/* Interrupts masked by the caller. */
static int icache_invalidate_locked(void)
{
	int result = fenykl_icache_seq(icache.polls, icache.chctr);

	icache.runs++;
	if (result)
		icache.timeouts++;
	for (int i = 0; i < 2; i++)
		if (icache.polls[i] > icache.polls_max)
			icache.polls_max = icache.polls[i];
	return result;
}

int fenykl_icache_invalidate(void)
{
	unsigned int cookie = fw_irq_lock(0);
	int result = icache_invalidate_locked();

	fw_irq_unlock(cookie);
	return result;
}

void fenykl_icache_get_stats(struct fenykl_icache_stats *out)
{
	*out = icache;
}

static void jmp_to_stub(const struct fenykl_hook *hook, uint8_t *out)
{
	uint32_t rel = hook->stub - hook->entry;

	out[0] = 0xdc; /* jmp d32, relative to the jmp */
	for (int i = 1; i < JMP_SIZE; i++)
		out[i] = rel >> (8 * (i - 1));
}

static bool holds(const volatile uint8_t *at, const uint8_t *bytes, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++)
		if (at[i] != bytes[i])
			return false;
	return true;
}

/* Stores only the bytes that differ: a hook writes its JMP_SIZE head, never the checked tail. */
static void put(volatile uint8_t *at, const uint8_t *bytes, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++)
		if (at[i] != bytes[i])
			at[i] = bytes[i];
}

/* Interrupts masked by the caller. */
static int patch_locked(uint32_t addr, const uint8_t *from, const uint8_t *to, unsigned int n)
{
	volatile uint8_t *at = FENYKL_UNCACHED(addr);

	/* No dirty line may be written back over the patch later. */
	fw_dcache_flush_all();
	if (!holds(at, from, n))
		return FENYKL_HOOK_EBYTES;
	put(at, to, n);
	int result = holds(at, to, n) ? 0 : FENYKL_HOOK_EVERIFY;
	fw_dcache_flush_all();
	if (result == 0 && icache_invalidate_locked() != 0)
		result = FENYKL_HOOK_EICACHE;
	if (result == 0)
		return 0;
	/* CPU0 fetched nothing from the patch since the write: its I-cache holds old lines or none. */
	put(at, from, n);
	fw_dcache_flush_all();
	return result;
}

int fenykl_code_patch(uint32_t addr, const uint8_t *from, const uint8_t *to, unsigned int n)
{
	unsigned int cookie = fw_irq_lock(0);
	int result = patch_locked(addr, from, to, n);

	fw_irq_unlock(cookie);
	return result;
}

/* Interrupts masked by the caller. Every store is one aligned word: a core fetching the word at
   any moment sees `from` or `to` whole. */
static int patch_word_locked(volatile uint32_t *at, uint32_t from, uint32_t to)
{
	fw_dcache_flush_all();
	if (*at != from)
		return FENYKL_HOOK_EBYTES;
	*at = to;
	int result = *at == to ? 0 : FENYKL_HOOK_EVERIFY;
	fw_dcache_flush_all();
	if (result == 0 && icache_invalidate_locked() != 0)
		result = FENYKL_HOOK_EICACHE;
	if (result == 0)
		return 0;
	*at = from;
	fw_dcache_flush_all();
	return result;
}

int fenykl_code_patch_word(uint32_t addr, uint32_t from, uint32_t to)
{
	unsigned int cookie;
	int result;

	if (addr & 3u)
		return FENYKL_HOOK_EALIGN;
	cookie = fw_irq_lock(0);
	result = patch_word_locked(FENYKL_UNCACHED(addr), from, to);
	fw_irq_unlock(cookie);
	return result;
}

/* The whole stock span with its first JMP_SIZE bytes replaced by `head`. */
static void span(const struct fenykl_hook *hook, const uint8_t *head, uint8_t *out)
{
	for (int i = 0; i < hook->length; i++)
		out[i] = i < JMP_SIZE ? head[i] : hook->original[i];
}

static int replace(const struct fenykl_hook *hook, const uint8_t *from, const uint8_t *to)
{
	uint8_t old[sizeof(hook->original)], new[sizeof(hook->original)];

	span(hook, from, old);
	span(hook, to, new);
	return fenykl_code_patch(hook->entry, old, new, hook->length);
}

int fenykl_hook_install(struct fenykl_hook *hook)
{
	uint8_t jmp[JMP_SIZE];

	if (hook->installed)
		return 0;
	jmp_to_stub(hook, jmp);
	int result = replace(hook, hook->original, jmp);
	if (result == 0)
		hook->installed = 1;
	return result;
}

int fenykl_hook_remove(struct fenykl_hook *hook)
{
	uint8_t jmp[JMP_SIZE];

	if (!hook->installed)
		return 0;
	jmp_to_stub(hook, jmp);
	int result = replace(hook, jmp, hook->original);
	if (result == 0)
		hook->installed = 0;
	return result;
}
