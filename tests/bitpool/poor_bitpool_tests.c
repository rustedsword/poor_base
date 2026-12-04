#include <poor_bitpool.h>
#include "../asan/poor_asan_tests.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr size_t SMALL_SLOTS = 50;
constexpr size_t WIDE_SLOTS = 1000;
constexpr size_t DEEP_SLOTS = 5000;
enum { EDGE_SLOTS = 4160 };

struct block {
	uint64_t id;
	uint64_t payload[3];
};

poor_bitpool_declare(small_pool, SMALL_SLOTS);
poor_bitpool_declare(word_pool, 64);
poor_bitpool_declare(wide_pool, WIDE_SLOTS);
poor_bitpool_declare(full_pool, 64 * 64);
poor_bitpool_declare(deep_pool, DEEP_SLOTS);
poor_bitpool_declare(edge_pool, EDGE_SLOTS);
poor_bitpool_declare(max_pool, POOR_BITPOOL_MAX_SLOTS);

static_assert(sizeof(small_pool) == 8 && sizeof(word_pool) == 8 && alignof(small_pool) == alignof(uint64_t));
static_assert(sizeof(wide_pool) == 8 * (1 + 16) && sizeof(full_pool) == 8 * (1 + 64));
static_assert(sizeof(deep_pool) == 8 * (1 + 2 + 79) && sizeof(edge_pool) == 8 * (1 + 2 + 65));
static_assert(sizeof(max_pool) == 8 * (1 + 64 + 4096) && alignof(max_pool) == alignof(uint64_t));
static_assert(POOR_BITPOOL_MAX_SLOTS == 262144);

struct small {
	small_pool pool;
	struct block blocks[SMALL_SLOTS];
};

struct wide {
	wide_pool pool;
	struct block blocks[WIDE_SLOTS];
};

struct deep {
	deep_pool pool;
	struct block blocks[DEEP_SLOTS];
};

poor_bitpool_attach_slots(small_pool, struct small, pool, blocks);
poor_bitpool_attach_slots(wide_pool, struct wide, pool, blocks);
poor_bitpool_attach_slots(deep_pool, struct deep, pool, blocks);

struct word {
	word_pool pool;
	uint64_t slots[64];
};

struct full {
	full_pool pool;
	uint64_t slots[64 * 64];
};

struct edge {
	edge_pool pool;
	uint64_t slots[EDGE_SLOTS];
};

struct huge {
	max_pool pool;
	uint64_t slots[POOR_BITPOOL_MAX_SLOTS];
};

poor_bitpool_attach_slots(word_pool, struct word, pool, slots);
poor_bitpool_attach_slots(full_pool, struct full, pool, slots);
poor_bitpool_attach_slots(edge_pool, struct edge, pool, slots);
poor_bitpool_attach_slots(max_pool, struct huge, pool, slots);


poor_bitpool_declare(id_pool, 3);

struct registry {
	int ids[3];
	char pad[70000];
	struct {
		char tag;
		id_pool pool;
	} index;
};

poor_bitpool_attach_slots(id_pool, struct registry, index.pool, ids);

poor_bitpool_declare(name_pool, 70);

struct name {
	char text[8];
};

struct phonebook {
	char tag;
	name_pool pool;
	struct {
		alignas(64) struct name names[70];
	} store;
};

poor_bitpool_attach_slots(name_pool, struct phonebook, pool, store.names);

poor_bitpool_declare(text_pool, 8);

struct notes {
	text_pool pool;
	char texts[8][24];
};

poor_bitpool_attach_slots(text_pool, struct notes, pool, texts);

#define poisoned_if_asan(bytes) ((size_t)(bytes) * asan_enabled)

static size_t count_poisoned(const volatile void *addr, size_t bytes) {
	size_t count = 0;
	for(size_t i = 0; i < bytes; i++)
		count += poor_asan_is_poisoned((const volatile unsigned char *)addr + i);
	return count;
}

static bool is_zeroed(const void *addr, size_t bytes) {
	const unsigned char *byte = addr;
	for(size_t i = 0; i < bytes; i++)
		if(byte[i])
			return false;
	return true;
}

static bool has_bit(const uint64_t *words, size_t bit) {
	return words[bit / 64] >> (bit % 64) & 1;
}

/* A two-level bitmap is laid out as [words][free...], where bit w of 'words' is set iff free[w] != 0. */
static bool is_consistent2(const uint64_t *bits, size_t count) {
	const size_t words = (count + 63) / 64;

	for(size_t word = 0; word < 64; word++)
		if(has_bit(bits, word) != (word < words && bits[1 + word] != 0))
			return false;
	for(size_t i = count; i < words * 64; i++)
		if(has_bit(bits + 1, i))
			return false;
	return true;
}

/* A bitmap is [free], a two-level bitmap, or [groups][group...] where each group holds up to 4096 slots. */
static bool is_consistent(const uint64_t *bits, size_t count) {
	if(count <= 64)
		return count == 64 || !(bits[0] >> count);
	if(count <= 64 * 64)
		return is_consistent2(bits, count);

	const size_t groups = (count + 4095) / 4096;
	for(size_t group = 0; group < 64; group++) {
		if(group >= groups) {
			if(has_bit(bits, group))
				return false;
			continue;
		}
		const uint64_t *words = &bits[1 + group * 65];
		if(!is_consistent2(words, group + 1 < groups ? 4096 : count - group * 4096))
			return false;
		if(has_bit(bits, group) != (words[0] != 0))
			return false;
	}
	return true;
}

#define consistent(pool) is_consistent((pool)->h_bits, poor_bitpool_capacity(pool))

#define is_full(pool) (!poor_bitpool_alloc(pool) && consistent(pool)						\
	&& poor_bitpool_used_count(pool) == poor_bitpool_capacity(pool))

#define is_destroyed(pool) (is_zeroed(pool, sizeof(*(pool))) && poor_bitpool_is_used(pool, 0)			\
	&& poor_bitpool_is_used(pool, poor_bitpool_capacity(pool) - 1)						\
	&& poor_bitpool_used_count(pool) == poor_bitpool_capacity(pool))

#define fill(pool) do {												\
	for(size_t i = 0; i < poor_bitpool_capacity(pool); i++) {						\
		auto const slot = poor_bitpool_alloc(pool);							\
		assert(slot == poor_bitpool_at(pool, i) && poor_bitpool_ref_index(pool, slot) == i);		\
		assert(poor_bitpool_is_used(pool, i) && !poor_asan_is_poisoned(slot));				\
	}													\
	assert(is_full(pool));											\
} while(0)

/* Frees all slots in reverse order. 'fresh' is a snapshot of the bitmap taken right after initialization. */
#define drain(pool, fresh) do {											\
	for(size_t i = poor_bitpool_capacity(pool); i-- > 0;) {							\
		poor_bitpool_free(pool, poor_bitpool_at(pool, i));						\
		assert(!poor_bitpool_is_used(pool, i));								\
		assert(poor_asan_is_poisoned(poor_bitpool_at(pool, i)) == asan_enabled);			\
	}													\
	assert(poor_bitpool_used_count(pool) == 0 && consistent(pool));						\
	assert(!memcmp(pool, fresh, sizeof(*(fresh))));								\
} while(0)

/* Frees the listed slots in reverse order and verifies they are reallocated in ascending order. */
#define refill(pool, ...) do {											\
	const size_t slots[] = {__VA_ARGS__};									\
	const size_t n = sizeof(slots) / sizeof(slots[0]);							\
	for(size_t i = n; i-- > 0;) {										\
		poor_bitpool_free(pool, poor_bitpool_at(pool, slots[i]));					\
		assert(!poor_bitpool_is_used(pool, slots[i]) && consistent(pool));				\
	}													\
	assert(poor_bitpool_used_count(pool) == poor_bitpool_capacity(pool) - n);				\
	for(size_t i = 0; i < n; i++)										\
		assert(poor_bitpool_alloc(pool) == poor_bitpool_at(pool, slots[i]) && consistent(pool));	\
	assert(is_full(pool));											\
} while(0)

#define level_test(count, words) {										\
	poor_bitpool_declare(counted, count);									\
	struct owner {												\
		counted pool;											\
		uint64_t slots[count];										\
	};													\
	poor_bitpool_attach_slots(counted, struct owner, pool, slots);						\
	static struct owner owner;										\
	static_assert(sizeof(owner.pool) == 8 * (words) && poor_bitpool_capacity(&owner.pool) == (count));	\
	assert(is_destroyed(&owner.pool) && is_full(&owner.pool));						\
	poor_bitpool_init(&owner.pool);										\
	const counted fresh = owner.pool;									\
	assert(poor_bitpool_used_count(&owner.pool) == 0 && consistent(&owner.pool));				\
	fill(&owner.pool);											\
	refill(&owner.pool, 0);											\
	refill(&owner.pool, (count) / 2);									\
	refill(&owner.pool, (count) - 1);									\
	drain(&owner.pool, &fresh);										\
	fill(&owner.pool);											\
	poor_bitpool_init(&owner.pool);										\
	assert(!memcmp(&owner.pool, &fresh, sizeof(fresh)) && poor_bitpool_alloc(&owner.pool) == &owner.slots[0]);	\
	poor_bitpool_destroy(&owner.pool);									\
	assert(is_destroyed(&owner.pool) && is_full(&owner.pool));						\
	assert(count_poisoned(&owner, sizeof(owner)) == 0);							\
}

static int bitpool_level_test(void) {
	level_test(1, 1)
	level_test(2, 1)
	level_test(63, 1)
	level_test(64, 1)
	level_test(65, 1 + 2)
	level_test(127, 1 + 2)
	level_test(128, 1 + 2)
	level_test(129, 1 + 3)
	level_test(4095, 1 + 64)
	level_test(4096, 1 + 64)
	level_test(4097, 1 + 2 + 65)
	level_test(8191, 1 + 2 + 128)
	level_test(8192, 1 + 2 + 128)
	level_test(8193, 1 + 3 + 129)
	return 0;
}

/* A zeroed pool behaves identically to a destroyed pool: neither has any free slots. */
#define zeroed_test(owner_type) {										\
	static owner_type owner;										\
														\
	assert(is_destroyed(&owner.pool) && is_full(&owner.pool));						\
														\
	poor_bitpool_init(&owner.pool);										\
	struct block *first = poor_bitpool_alloc(&owner.pool), *second = poor_bitpool_alloc(&owner.pool);	\
	assert(first == &owner.blocks[0] && second == &owner.blocks[1]);					\
	first->id = 1;												\
	second->id = 2;												\
	poor_bitpool_free(&owner.pool, first);									\
														\
	poor_bitpool_destroy(&owner.pool);									\
	assert(is_destroyed(&owner.pool) && is_full(&owner.pool));						\
	assert(count_poisoned(&owner, sizeof(owner)) == 0 && first->id == 1 && second->id == 2);		\
	memset(&owner, 0, sizeof(owner));									\
														\
	poor_bitpool_init(&owner.pool);										\
	assert(poor_bitpool_alloc(&owner.pool) == first && poor_bitpool_used_count(&owner.pool) == 1);		\
	poor_bitpool_destroy(&owner.pool);									\
}

static int bitpool_zeroed_test(void) {
	zeroed_test(struct small)
	zeroed_test(struct wide)
	zeroed_test(struct deep)
	return 0;
}

static int bitpool_small_test(void) {
	struct small s;
	const struct small *const_s = &s;

	static_assert(poor_bitpool_capacity(&s.pool) == SMALL_SLOTS && poor_bitpool_capacity(&const_s->pool) == SMALL_SLOTS);
	static_assert(_Generic(poor_bitpool_capacity(&s.pool), size_t: 1, default: 0));
	static_assert(_Generic(poor_bitpool_is_used(&s.pool, 0), bool: 1, default: 0));
	static_assert(_Generic(poor_bitpool_used_count(&s.pool), size_t: 1, default: 0));

	memset(&s, 0x5a, sizeof(s));
	poor_bitpool_init(&s.pool);
	const small_pool fresh = s.pool;
	assert(poor_bitpool_used_count(&s.pool) == 0 && !poor_bitpool_is_used(&s.pool, 0) && consistent(&s.pool));
	assert(s.pool.h_bits[0] == (UINT64_C(1) << SMALL_SLOTS) - 1);
	fill(&s.pool);
	assert(s.pool.h_bits[0] == 0);
	assert(poor_bitpool_used_count(&const_s->pool) == SMALL_SLOTS && poor_bitpool_is_used(&const_s->pool, SMALL_SLOTS - 1));
	refill(&s.pool, 3, 30, 49);
	drain(&s.pool, &fresh);

	poor_bitpool_destroy(&s.pool);
	assert(is_destroyed(&const_s->pool));
	return 0;
}

static int bitpool_word_test(void) {
	struct word w;

	poor_bitpool_init(&w.pool);
	const word_pool fresh = w.pool;
	assert(w.pool.h_bits[0] == UINT64_MAX);
	fill(&w.pool);
	assert(w.pool.h_bits[0] == 0);
	refill(&w.pool, 63);
	refill(&w.pool, 0, 1, 62, 63);
	drain(&w.pool, &fresh);
	poor_bitpool_destroy(&w.pool);
	return 0;
}

static int bitpool_wide_test(void) {
	static struct wide w;

	poor_bitpool_init(&w.pool);
	const wide_pool fresh = w.pool;
	assert(w.pool.h_bits[0] == (UINT64_C(1) << 16) - 1 && w.pool.h_bits[1] == UINT64_MAX);
	assert(w.pool.h_bits[16] == (UINT64_C(1) << 40) - 1);
	fill(&w.pool);
	assert(w.pool.h_bits[0] == 0);
	refill(&w.pool, 0, 3, 64, 999);
	refill(&w.pool, 959, 960, 999);
	refill(&w.pool, 63, 64, 127, 128);
	drain(&w.pool, &fresh);
	poor_bitpool_destroy(&w.pool);
	return 0;
}

static int bitpool_full_test(void) {
	static struct full f;

	poor_bitpool_init(&f.pool);
	const full_pool fresh = f.pool;
	assert(f.pool.h_bits[0] == UINT64_MAX && f.pool.h_bits[64] == UINT64_MAX);
	fill(&f.pool);
	assert(f.pool.h_bits[0] == 0);
	refill(&f.pool, 4095);
	refill(&f.pool, 0, 4031, 4032, 4095);
	drain(&f.pool, &fresh);
	poor_bitpool_destroy(&f.pool);
	return 0;
}

static int bitpool_deep_test(void) {
	static struct deep d;

	poor_bitpool_init(&d.pool);
	const deep_pool fresh = d.pool;
	assert(d.pool.h_bits[0] == 3 && d.pool.h_bits[1] == UINT64_MAX && d.pool.h_bits[1 + 65] == (UINT64_C(1) << 15) - 1);
	assert(d.pool.h_bits[1 + 2 + 79 - 1] == 0xff);
	fill(&d.pool);
	assert(d.pool.h_bits[0] == 0 && d.pool.h_bits[1] == 0 && d.pool.h_bits[1 + 65] == 0);
	refill(&d.pool, 0, 64, 4095, 4096, 4160, 4999);
	refill(&d.pool, 4991, 4992, 4999);
	drain(&d.pool, &fresh);
	poor_bitpool_destroy(&d.pool);
	return 0;
}

static int bitpool_edge_test(void) {
	static struct edge e;

	poor_bitpool_init(&e.pool);
	const edge_pool fresh = e.pool;
	assert(e.pool.h_bits[0] == 3 && e.pool.h_bits[1] == UINT64_MAX && e.pool.h_bits[1 + 65] == 1);
	assert(e.pool.h_bits[1 + 65 + 1] == UINT64_MAX);
	fill(&e.pool);
	refill(&e.pool, 4159);
	refill(&e.pool, 4095, 4096, 4159);
	drain(&e.pool, &fresh);
	poor_bitpool_destroy(&e.pool);
	return 0;
}

static int bitpool_max_test(void) {
	static struct huge h;
	static max_pool fresh;

	poor_bitpool_init(&h.pool);
	fresh = h.pool;
	assert(h.pool.h_bits[0] == UINT64_MAX && h.pool.h_bits[1 + 63 * 65] == UINT64_MAX);
	assert(h.pool.h_bits[1 + 64 + 4096 - 1] == UINT64_MAX);
	fill(&h.pool);
	assert(h.pool.h_bits[0] == 0);
	refill(&h.pool, POOR_BITPOOL_MAX_SLOTS - 1);
	refill(&h.pool, 0, 4095, 4096, 258047, 258048, POOR_BITPOOL_MAX_SLOTS - 1);
	drain(&h.pool, &fresh);
	poor_bitpool_destroy(&h.pool);
	return 0;
}

static uint64_t rng_next(uint64_t *state) {
	uint64_t x = *state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	return *state = x;
}

#define random_test(owner_type, capacity, ops) {								\
	static owner_type owner;										\
	static struct block *live[capacity];									\
	static uint64_t tags[capacity];										\
	size_t live_count = 0;											\
	uint64_t state = 0x9e3779b97f4a7c15, tag = 0;								\
														\
	poor_bitpool_init(&owner.pool);										\
	for(unsigned op = 0; op < (ops); op++) {								\
		const uint64_t roll = rng_next(&state);								\
		const bool filling = op / ((ops) / 4) % 2 == 0;							\
		const bool want_alloc = roll & 3 ? filling : !filling;						\
														\
		if(live_count == (capacity))									\
			assert(!poor_bitpool_alloc(&owner.pool));						\
		if(!live_count || (want_alloc && live_count < (capacity))) {					\
			size_t lowest = 0;									\
			while(poor_bitpool_is_used(&owner.pool, lowest))					\
				lowest++;									\
			struct block *block = poor_bitpool_alloc(&owner.pool);					\
			assert(block == &owner.blocks[lowest] && poor_bitpool_is_used(&owner.pool, lowest));	\
			assert(!poor_asan_is_poisoned(block));							\
			block->id = ++tag;									\
			live[live_count] = block;								\
			tags[live_count++] = tag;								\
		} else {											\
			const size_t pick = (size_t)((roll >> 2) % live_count);					\
			struct block *block = live[pick];							\
			const size_t index = poor_bitpool_ref_index(&owner.pool, block);			\
			assert(block->id == tags[pick] && poor_bitpool_is_used(&owner.pool, index));		\
			poor_bitpool_free(&owner.pool, block);							\
			assert(!poor_bitpool_is_used(&owner.pool, index));					\
			assert(poor_asan_is_poisoned(block) == asan_enabled);					\
			live[pick] = live[--live_count];							\
			tags[pick] = tags[live_count];								\
		}												\
		assert(poor_bitpool_used_count(&owner.pool) == live_count && consistent(&owner.pool));		\
	}													\
	poor_bitpool_destroy(&owner.pool);									\
	assert(count_poisoned(owner.blocks, sizeof(owner.blocks)) == 0 && is_destroyed(&owner.pool));		\
}

static int bitpool_random_small_test(void) {
	random_test(struct small, SMALL_SLOTS, 20000)
	return 0;
}

static int bitpool_random_wide_test(void) {
	random_test(struct wide, WIDE_SLOTS, 40000)
	return 0;
}

static int bitpool_random_deep_test(void) {
	random_test(struct deep, DEEP_SLOTS, 60000)
	return 0;
}

static int bitpool_ref_test(void) {
	static struct small static_small;
	struct small s = {}, *p = &s;
	struct block *blocks[SMALL_SLOTS];

	static_assert(_Generic(poor_bitpool_alloc(&s.pool), struct block *: 1, default: 0));
	static_assert(_Generic(poor_bitpool_at(&s.pool, 0), struct block *: 1, default: 0));
	static_assert(_Generic(poor_bitpool_ref_index(&s.pool, &s.blocks[0]), size_t: 1, default: 0));

	poor_bitpool_init(&static_small.pool);
	poor_bitpool_init(&p->pool);
	assert(poor_bitpool_alloc(&static_small.pool) == &static_small.blocks[0]);
	assert(poor_bitpool_alloc(&static_small.pool) == &static_small.blocks[1]);

	for(size_t i = 0; i < SMALL_SLOTS; i++) {
		blocks[i] = poor_bitpool_alloc(&p->pool);
		assert(blocks[i] == &s.blocks[i] && blocks[i] == poor_bitpool_at(&s.pool, i));
		assert(poor_bitpool_ref_index(&s.pool, blocks[i]) == i && poor_bitpool_is_used(&s.pool, i));
		blocks[i]->id = i;
	}
	assert(!poor_bitpool_alloc(&s.pool) && poor_bitpool_used_count(&s.pool) == SMALL_SLOTS);

	poor_bitpool_free(&s.pool, blocks[30]);
	poor_bitpool_free(&p->pool, &s.blocks[3]);
	poor_bitpool_free(&s.pool, poor_bitpool_at(&s.pool, 49));
	assert(poor_bitpool_used_count(&s.pool) == SMALL_SLOTS - 3);
	assert(!poor_bitpool_is_used(&s.pool, 3) && !poor_bitpool_is_used(&s.pool, 30) && !poor_bitpool_is_used(&s.pool, 49));
	assert(poor_bitpool_alloc(&s.pool) == blocks[3] && poor_bitpool_alloc(&s.pool) == blocks[30]);
	assert(poor_bitpool_alloc(&s.pool) == blocks[49] && !poor_bitpool_alloc(&s.pool));

	for(size_t i = 0; i < SMALL_SLOTS; i++) {
		assert(blocks[i]->id == i);
		poor_bitpool_free(&s.pool, blocks[i]);
	}
	assert(poor_bitpool_used_count(&s.pool) == 0 && consistent(&s.pool));

	bool use_static = false;
	assert(poor_bitpool_alloc(use_static ? &static_small.pool : &s.pool) == &s.blocks[0]);
	assert(poor_bitpool_used_count(&static_small.pool) == 2);
	poor_bitpool_destroy(&s.pool);
	poor_bitpool_destroy(&static_small.pool);
	return 0;
}

static int bitpool_init_test(void) {
	struct wide *w = malloc(sizeof(*w));
	assert(w);
	memset(w, 0xa5, sizeof(*w));
	const size_t all = sizeof(w->blocks), one = sizeof(w->blocks[0]);

	poor_bitpool_init(&w->pool);
	assert(poor_bitpool_used_count(&w->pool) == 0 && consistent(&w->pool));
	assert(count_poisoned(w->blocks, all) == poisoned_if_asan(all) && count_poisoned(&w->pool, sizeof(w->pool)) == 0);

	struct block *first = poor_bitpool_alloc(&w->pool), *second = poor_bitpool_alloc(&w->pool);
	assert(first == &w->blocks[0] && second == &w->blocks[1]);
	assert(count_poisoned(w->blocks, all) == poisoned_if_asan(all - 2 * one));
	first->id = 1;
	second->id = 2;

	poor_bitpool_init(&w->pool);
	assert(poor_bitpool_used_count(&w->pool) == 0 && consistent(&w->pool));
	assert(count_poisoned(w->blocks, all) == poisoned_if_asan(all));
	assert(poor_bitpool_alloc(&w->pool) == first && first->id == 1);

	poor_bitpool_destroy(&w->pool);
	assert(count_poisoned(w, sizeof(*w)) == 0 && is_destroyed(&w->pool) && !poor_bitpool_alloc(&w->pool));
	assert(first->id == 1 && second->id == 2);
	memset(w, 0, sizeof(*w));
	free(w);
	return 0;
}

static int bitpool_poison_test(void) {
	static struct small s;
	const size_t all = sizeof(s.blocks), one = sizeof(s.blocks[0]);

	assert(count_poisoned(&s, sizeof(s)) == 0);
	poor_bitpool_init(&s.pool);
	assert(count_poisoned(s.blocks, all) == poisoned_if_asan(all) && count_poisoned(&s.pool, sizeof(s.pool)) == 0);

	struct block *first = poor_bitpool_alloc(&s.pool), *second = poor_bitpool_alloc(&s.pool);
	assert(count_poisoned(first, 2 * one) == 0 && count_poisoned(s.blocks, all) == poisoned_if_asan(all - 2 * one));
	first->id = 1;
	second->id = 2;

	poor_bitpool_free(&s.pool, first);
	assert(count_poisoned(first, one) == poisoned_if_asan(one) && count_poisoned(second, one) == 0);
	assert(poor_bitpool_alloc(&s.pool) == first && count_poisoned(first, 2 * one) == 0 && first->id == 1);

	struct block *third = poor_bitpool_at(&s.pool, 2);
	assert(third == &s.blocks[2] && count_poisoned(third, one) == poisoned_if_asan(one));
	assert(count_poisoned(s.blocks, all) == poisoned_if_asan(all - 2 * one));

	poor_bitpool_destroy(&s.pool);
	assert(count_poisoned(&s, sizeof(s)) == 0 && first->id == 1 && second->id == 2);
	return 0;
}

static int bitpool_const_test(void) {
	struct small s = {};
	const struct small *const_s = &s;
	poor_bitpool_init(&s.pool);
	struct block *block = poor_bitpool_alloc(&s.pool);
	const struct block *const_block = poor_bitpool_alloc(&s.pool);

	static_assert(_Generic(poor_bitpool_at(&const_s->pool, 0), const struct block *: 1, default: 0));
	static_assert(_Generic(poor_bitpool_ref_index(&const_s->pool, block), size_t: 1, default: 0));
	static_assert(_Generic(poor_bitpool_is_used(&const_s->pool, 0), bool: 1, default: 0));
	static_assert(_Generic(poor_bitpool_used_count(&const_s->pool), size_t: 1, default: 0));
	static_assert(poor_bitpool_capacity(&const_s->pool) == SMALL_SLOTS);

	assert(poor_bitpool_at(&const_s->pool, 1) == const_block && poor_bitpool_at(&const_s->pool, 0) == block);
	assert(poor_bitpool_ref_index(&const_s->pool, const_block) == 1 && poor_bitpool_ref_index(&const_s->pool, block) == 0);
	assert(poor_bitpool_ref_index(&s.pool, const_block) == 1);
	assert(poor_bitpool_is_used(&const_s->pool, 1) && !poor_bitpool_is_used(&const_s->pool, 2));
	assert(poor_bitpool_used_count(&const_s->pool) == 2);
	poor_bitpool_destroy(&s.pool);
	return 0;
}

static int bitpool_array_slots_test(void) {
	struct notes n = {};

	static_assert(_Generic(poor_bitpool_alloc(&n.pool), char (*)[24]: 1, default: 0));
	static_assert(_Generic(poor_bitpool_at(&n.pool, 0), char (*)[24]: 1, default: 0));
	static_assert(_Generic(poor_bitpool_at(&((const struct notes *)&n)->pool, 0), const char (*)[24]: 1, default: 0));

	poor_bitpool_init(&n.pool);
	char (*first)[24] = poor_bitpool_alloc(&n.pool), (*second)[24] = poor_bitpool_alloc(&n.pool);
	assert(first == &n.texts[0] && second == &n.texts[1] && poor_bitpool_ref_index(&n.pool, second) == 1);
	strcpy(*first, "first");
	strcpy(*second, "second");
	assert(!strcmp(n.texts[0], "first") && !strcmp(n.texts[1], "second"));
	assert(count_poisoned(n.texts, sizeof(n.texts)) == poisoned_if_asan(sizeof(n.texts) - 2 * sizeof(*first)));

	poor_bitpool_free(&n.pool, first);
	assert(count_poisoned(first, sizeof(*first)) == poisoned_if_asan(sizeof(*first)));
	assert(poor_bitpool_alloc(&n.pool) == first && !strcmp(*first, "first"));

	for(size_t i = 2; i < poor_bitpool_capacity(&n.pool); i++)
		assert(poor_bitpool_alloc(&n.pool) == &n.texts[i]);
	assert(!poor_bitpool_alloc(&n.pool));
	poor_bitpool_destroy(&n.pool);
	return 0;
}

static int bitpool_layout_test(void) {
	static struct registry registry, copy;
	struct phonebook book = {}, books[3] = {};

	static_assert(_Generic(poor_bitpool_alloc(&registry.index.pool), int *: 1, default: 0));
	poor_bitpool_init(&registry.index.pool);
	int *ids[3];
	for(size_t i = 0; i < 3; i++) {
		ids[i] = poor_bitpool_alloc(&registry.index.pool);
		assert(ids[i] == &registry.ids[i] && poor_bitpool_at(&registry.index.pool, i) == ids[i]);
		*ids[i] = (int)i + 1;
	}
	assert(!poor_bitpool_alloc(&registry.index.pool) && poor_bitpool_ref_index(&registry.index.pool, ids[2]) == 2);

	copy = registry;
	poor_bitpool_free(&copy.index.pool, &copy.ids[1]);
	assert(poor_bitpool_used_count(&copy.index.pool) == 2 && poor_bitpool_used_count(&registry.index.pool) == 3);
	int *copied = poor_bitpool_alloc(&copy.index.pool);
	assert(copied == &copy.ids[1] && *copied == 2 && !poor_bitpool_alloc(&copy.index.pool));
	poor_bitpool_destroy(&copy.index.pool);
	poor_bitpool_destroy(&registry.index.pool);

	static_assert(_Generic(poor_bitpool_alloc(&book.pool), struct name *: 1, default: 0));
	poor_bitpool_init(&book.pool);
	for(size_t i = 0; i < 70; i++) {
		struct name *name = poor_bitpool_alloc(&book.pool);
		assert(name == &book.store.names[i] && (uintptr_t)name % 8 == 0);
		snprintf(name->text, sizeof(name->text), "%zu", i);
	}
	assert(!poor_bitpool_alloc(&book.pool) && !strcmp(book.store.names[69].text, "69"));
	poor_bitpool_free(&book.pool, &book.store.names[64]);
	assert(poor_bitpool_alloc(&book.pool) == poor_bitpool_at(&book.pool, 64) && consistent(&book.pool));
	poor_bitpool_destroy(&book.pool);

	for(size_t i = 0; i < 3; i++) {
		poor_bitpool_init(&books[i].pool);
		for(size_t n = 0; n <= i; n++)
			assert(poor_bitpool_alloc(&books[i].pool) == &books[i].store.names[n]);
	}
	for(size_t i = 0; i < 3; i++) {
		assert(poor_bitpool_used_count(&books[i].pool) == i + 1 && poor_bitpool_at(&books[i].pool, 69) == &books[i].store.names[69]);
		poor_bitpool_destroy(&books[i].pool);
	}
	return 0;
}

static int evals[3];
#define arg(i, x) (evals[i]++, (x))
#define once(...) do {											\
	memset(evals, 0, sizeof(evals));								\
	__VA_ARGS__;											\
	assert(evals[0] == 1 && evals[1] <= 1 && evals[2] <= 1);					\
} while(0)

static int bitpool_single_eval_test(void) {
	struct small ss[2] = {};
	struct block *block;

	int i = 0;
	poor_bitpool_init(&ss[i++].pool);
	assert(i == 1 && !poor_bitpool_used_count(&ss[0].pool));
	block = poor_bitpool_alloc(&ss[--i].pool);
	assert(i == 0 && block == &ss[0].blocks[0]);
	poor_bitpool_free(&ss[i++].pool, block);
	assert(i == 1 && poor_bitpool_used_count(&ss[0].pool) == 0);
	poor_bitpool_destroy(&ss[--i].pool);
	assert(i == 0 && is_destroyed(&ss[0].pool) && is_destroyed(&ss[1].pool));

	once(poor_bitpool_init(arg(0, &ss[1].pool)));
	once(block = poor_bitpool_alloc(arg(0, &ss[1].pool)));
	assert(block == &ss[1].blocks[0]);
	once(assert(poor_bitpool_is_used(arg(0, &ss[1].pool), arg(1, 0))));
	once(assert(poor_bitpool_used_count(arg(0, &ss[1].pool)) == 1));
	once(assert(poor_bitpool_at(arg(0, &ss[1].pool), arg(1, 0)) == block));
	once(assert(poor_bitpool_ref_index(arg(0, &ss[1].pool), arg(1, block)) == 0));
	once(poor_bitpool_free(arg(0, &ss[1].pool), arg(1, block)));
	assert(poor_bitpool_used_count(&ss[1].pool) == 0);
	once(poor_bitpool_destroy(arg(0, &ss[1].pool)));

	memset(evals, 0, sizeof(evals));
	static_assert(poor_bitpool_capacity(arg(0, &ss[0].pool)) == SMALL_SLOTS);
	assert(!evals[0]);
	return 0;
}

static int bitpool_shadow_test(void) {
	poor_bitpool_declare(shadow_pool, 2);
	struct outer {
		shadow_pool pool;
		int slots[2];
	} outer = {};
	poor_bitpool_attach_slots(shadow_pool, struct outer, pool, slots);
	poor_bitpool_init(&outer.pool);
	assert(poor_bitpool_alloc(&outer.pool) == &outer.slots[0]);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
	{
		poor_bitpool_declare(shadow_pool, 70);
		struct inner {
			long slots[70];
			shadow_pool pool;
		} inner = {};
		poor_bitpool_attach_slots(shadow_pool, struct inner, pool, slots);
		static_assert(_Generic(poor_bitpool_alloc(&inner.pool), long *: 1, default: 0));
		static_assert(poor_bitpool_capacity(&inner.pool) == 70 && poor_bitpool_capacity(&outer.pool) == 2);
		poor_bitpool_init(&inner.pool);
		for(size_t i = 0; i < 70; i++)
			assert(poor_bitpool_alloc(&inner.pool) == &inner.slots[i]);
		assert(!poor_bitpool_alloc(&inner.pool) && poor_bitpool_alloc(&outer.pool) == &outer.slots[1]);
		poor_bitpool_destroy(&inner.pool);
	}
#pragma GCC diagnostic pop

	assert(!poor_bitpool_alloc(&outer.pool) && poor_bitpool_used_count(&outer.pool) == 2);
	poor_bitpool_destroy(&outer.pool);
	return 0;
}

static int bitpool_use_after_free_test(void) {
	if(!asan_enabled)
		return 77;

	static struct small s;
	poor_bitpool_init(&s.pool);
	struct block *volatile block = poor_bitpool_alloc(&s.pool);
	block->id = 1;
	poor_bitpool_free(&s.pool, block);
	block->id = 2;
	return 0;
}

static int bitpool_use_unallocated_test(void) {
	if(!asan_enabled)
		return 77;

	static struct small s;
	poor_bitpool_init(&s.pool);
	struct block *volatile block = poor_bitpool_at(&s.pool, 1);
	block->id = 1;
	return 0;
}

typedef int test_fn (void);

#define TEST_FN(fn) {#fn, fn}
static struct tests_struct {
	const char *test_name;
	test_fn *fn;
} tests[] = {
	TEST_FN(bitpool_level_test),
	TEST_FN(bitpool_zeroed_test),
	TEST_FN(bitpool_small_test),
	TEST_FN(bitpool_word_test),
	TEST_FN(bitpool_wide_test),
	TEST_FN(bitpool_full_test),
	TEST_FN(bitpool_deep_test),
	TEST_FN(bitpool_edge_test),
	TEST_FN(bitpool_max_test),
	TEST_FN(bitpool_random_small_test),
	TEST_FN(bitpool_random_wide_test),
	TEST_FN(bitpool_random_deep_test),
	TEST_FN(bitpool_ref_test),
	TEST_FN(bitpool_init_test),
	TEST_FN(bitpool_poison_test),
	TEST_FN(bitpool_const_test),
	TEST_FN(bitpool_array_slots_test),
	TEST_FN(bitpool_layout_test),
	TEST_FN(bitpool_single_eval_test),
	TEST_FN(bitpool_shadow_test),
	TEST_FN(bitpool_use_after_free_test),
	TEST_FN(bitpool_use_unallocated_test),
};

int main(int argc, char **argv) {
	if(argc != 2)
		return fprintf(stderr, "usage: %s test_name\n", argv[0]), 1;

	for(size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
		if(!strcmp(argv[1], tests[i].test_name))
			return tests[i].fn();

	return fprintf(stderr, "No test found with name: \"%s\"\n", argv[1]), 1;
}
