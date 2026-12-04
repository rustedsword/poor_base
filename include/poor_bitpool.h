// SPDX-License-Identifier: MIT
/*
 * Copyright (C) 2026 Aleksandrov Stanislav <lightofmysoul@gmail.com>
 */
#ifndef POOR_BITPOOL_H
#define POOR_BITPOOL_H
#include <stdbit.h>
#include <stdint.h>
#include <string.h>
#include <poor_asan.h>
#include <poor_traits.h>

/* A fixed-size pool of slots tracked by a hierarchical bitmap.
 *
 * Slots can be allocated and freed in any order; allocation always returns the free slot with the
 * lowest index. The pool stores only the bitmap: one bit per slot, plus summary levels for pools
 * with more than 64 slots. The number of levels (one, two, or three) is chosen at compile time
 * from the slot count, so finding a free slot takes at most three bit scans with no loops.
 *
 * Storage for the slots is an array attached to the pool at compile time via poor_bitpool_attach_slots().
 * The pool and the slots array must live in the same struct so the array can be located using offsetof.
 * poor_bitpool_alloc() returns a typed pointer directly to a free element of that array.
 *
 * Lifecycle and AddressSanitizer:
 *  - Initialize a pool with poor_bitpool_init() before use, and destroy it with poor_bitpool_destroy()
 *    when done; both calls are required.
 *  - A zeroed pool is equivalent to a destroyed pool: it has no free slots.
 *  - Between poor_bitpool_init() and poor_bitpool_destroy(), free slots are poisoned for AddressSanitizer,
 *    so accessing an unallocated or freed slot triggers a use-after-poison error (see poor_asan.h for
 *    alignment and 8-byte granularity limits). Calling poor_bitpool_destroy() unpoisons the slots so
 *    the memory can be safely reused, zeroed, or copied again.
 *
 * Copying:
 *  - Because the pool does not own standalone storage, it can only be copied by copying its enclosing
 *    struct. Under AddressSanitizer, copying or filling the enclosing struct (e.g., via memcpy or memset)
 *    is only valid when no slots are free (when the pool is full or destroyed); otherwise the poisoned
 *    free slots trigger a use-after-poison error.
 *
 * Safety and caveats:
 *  - No runtime validation is performed: do not free an unallocated slot, pass a pointer outside the
 *    pool's slots array, or pass an out-of-range index.
 *  - The pool is not thread-safe.
 *  - Macro arguments are evaluated at most once (poor_bitpool_capacity() is a compile-time constant
 *    and does not evaluate its argument).
 *  - With GCC's _FORTIFY_SOURCE, fortified string functions (such as strcpy, strncpy, strcat, and
 *    snprintf) can falsely abort when writing to a slot inside a struct selected at runtime from an
 *    array. To avoid this, place the slots array after the pool member in the struct, and index the
 *    slots (via poor_bitpool_at()) and any array a slot holds (e.g. &(*slot)[i] or &slot->buf[i])
 *    rather than adding an offset to an existing pointer (ptr + i or &ptr[i]).
 *
 * Quick example:
 *
 * 	struct job {
 * 		long long id;
 * 	};
 *
 * 	poor_bitpool_declare(job_pool, 100); // tracks 100 slots
 *
 * 	struct worker {
 * 		job_pool pool;
 * 		struct job jobs[100]; // slot storage
 * 	};
 *
 * 	poor_bitpool_attach_slots(job_pool, struct worker, pool, jobs);
 *
 * 	static struct worker w;
 * 	poor_bitpool_init(&w.pool);                        // all slots are free and poisoned
 *
 * 	struct job *a = poor_bitpool_alloc(&w.pool);       // &w.jobs[0]
 * 	struct job *b = poor_bitpool_alloc(&w.pool);       // &w.jobs[1], or nullptr when full
 * 	b->id = 2;
 *
 * 	poor_bitpool_free(&w.pool, a);
 * 	println(poor_bitpool_used_count(&w.pool));         // prints: 1
 * 	println(poor_bitpool_is_used(&w.pool, 0));         // prints: false
 * 	a->id = 1;                                         // AddressSanitizer: use-after-poison
 *
 * 	a = poor_bitpool_alloc(&w.pool);                   // &w.jobs[0] again (lowest free index)
 * 	println(poor_bitpool_ref_index(&w.pool, b));       // prints: 1
 *
 * 	poor_bitpool_destroy(&w.pool);                     // slots are unpoisoned and usable again
 */

/* Maximum number of slots a pool can track (64^3 = 262,144). */
constexpr size_t POOR_BITPOOL_MAX_SLOTS = 64 * 64 * 64;

/* Declares pool type 'name' tracking 'count' slots. A slots array must be attached with
 * poor_bitpool_attach_slots() before using the pool.
 * 'count' must be an integer constant expression from 1 to POOR_BITPOOL_MAX_SLOTS.
 *
 * The pool's size equals its bitmap:
 *  - 1..64 slots:        1 64-bit word
 *  - 65..4096 slots:     1 + ceil(count / 64) words
 *  - 4097..262144 slots: 1 + ceil(count / 4096) + ceil(count / 64) words */
#define poor_bitpool_declare(name, count) \
	h_bitpool_declare(name, h_bitpool_cat(h_bitpool_tag_, name), h_bitpool_cat(h_bitpool_meta_, name), count)

/* Attaches the slots array member to the pool type within the enclosing struct (container_of style).
 * The array must have exactly as many elements as the pool tracks, with unqualified element types.
 *
 * 	poor_bitpool_declare(crappy_pool, 10);
 * 	struct some_crap {
 * 		crappy_pool pool;
 * 		...
 * 		int crappy_ints[10];
 * 		...
 * 	};
 * 	poor_bitpool_attach_slots(crappy_pool, struct some_crap, pool, crappy_ints);
 */
#define poor_bitpool_attach_slots(name, struct_type, pool_member, slots_member) h_bitpool_attach(name,		\
	h_bitpool_cat(h_bitpool_slots_, name), h_bitpool_cat(h_bitpool_meta_, name), struct_type, pool_member, slots_member)

/* Number of slots the pool tracks, as an integer constant expression of type size_t. */
#define poor_bitpool_capacity(pool) h_bitpool_capacity(pool)

/* Initializes (or resets) the pool, marking all slots free and poisoning them for AddressSanitizer.
 * Evaluates as a statement. */
#define poor_bitpool_init(pool) h_bitpool_init(pool, #pool)

/* Unpoisons all slots and clears the bitmap, leaving the pool with no free slots.
 * Evaluates as a statement. */
#define poor_bitpool_destroy(pool) h_bitpool_destroy(pool, #pool)

/* Returns true if the slot at 'index' is currently allocated, false if it is free. */
#define poor_bitpool_is_used(pool, index) h_bitpool_pick(pool, h_bitpool_used)(h_bitpool_bits(pool), index)

/* Returns the number of currently allocated slots.
 * For pools up to 64 slots this is a single popcount; larger pools scan the bitmap words
 * spanning the first to the last free slot, so avoid calling it in hot loops. */
#define poor_bitpool_used_count(pool) \
	(h_bitpool_capacity(pool) - h_bitpool_pick(pool, h_bitpool_count_free)(h_bitpool_bits(pool)))

/* Allocates the free slot with the lowest index and returns a typed pointer to it,
 * or nullptr if all slots are in use. The returned slot is unpoisoned and retains whatever
 * contents were previously stored in it. */
#define poor_bitpool_alloc(pool) h_bitpool_alloc(pool)

/* Frees the slot pointed to by 'ref' and poisons it for AddressSanitizer.
 * Evaluates as a statement. */
#define poor_bitpool_free(pool, ref) h_bitpool_free(pool, #pool, ref, #ref)

/* Returns the zero-based index of the slot pointed to by 'ref'. */
#define poor_bitpool_ref_index(pool, ref) ((size_t)((ref) - h_bitpool_at(pool, 0)))

/* Returns a typed pointer to the slot at 'index', whether allocated or free.
 * Under AddressSanitizer, dereferencing a free slot is still an error. */
#define poor_bitpool_at(pool, index) h_bitpool_at(pool, index)

/****** ------------------------------------------------------------------------------ *******/
/*** Internal implementation details. Not part of the public API; subject to change.       ***/
/****** ------------------------------------------------------------------------------ *******/

#define h_bitpool_cat(a, ...) h_bitpool_primitive_cat(a, __VA_ARGS__)
#define h_bitpool_primitive_cat(a, ...) a ## __VA_ARGS__

/* Replace an invalid count with 1 so array dimensions remain valid and only the static_assert reports the error. */
#define h_bitpool_valid(count) constexpr_or((count) >= 1 && (count) <= POOR_BITPOOL_MAX_SLOTS, false)
#define h_bitpool_count(count) _Generic((char (*)[1 + h_bitpool_valid(count)])nullptr, char (*)[2]: (count), default: 1)

/* Bitmap representation:
 * A set bit (1) marks a free slot; allocated and out-of-range slots are 0.
 * Consequently, a zeroed pool appears full, and the slot count is only needed during initialization:
 *  - 1 level  (1..64):        [free]
 *  - 2 levels (65..4096):     [words][free...], where bit i of 'words' is 1 iff free[i] != 0.
 *  - 3 levels (4097..262144): [groups][group...], where each group is a two-level bitmap of up to
 *                             4096 slots (the final group may be shorter), and bit g of 'groups'
 *                             is 1 iff group g has any free slots. */
constexpr size_t h_bitpool_group_words = 1 + 64;

#define h_bitpool_words(count) (((count) + 63) / 64)
#define h_bitpool_groups(count) h_bitpool_words(h_bitpool_words(count))
#define h_bitpool_level(count) (1 + ((count) > 64) + ((count) > 64 * 64))
#define h_bitpool_total(count) (h_bitpool_words(count) + ((count) > 64) + ((count) > 64 * 64) * h_bitpool_groups(count))

/* poor_bitpool_init() fills the entire bitmap with 1s, then clears the trailing bits for nonexistent
 * slots, words, and groups at the high end of each level's final word. For levels that do not exist
 * at a given pool size, the corresponding mask evaluates to UINT64_MAX (a no-op on word 0). */
#define h_bitpool_low(count) (UINT64_MAX >> (64 - (count)))
#define h_bitpool_last(count) (((count) - 1) % 64 + 1)
#define h_bitpool_last_group_at(count) \
	((size_t)((count) > 64 * 64) * (1 + (h_bitpool_groups(count) - 1) * h_bitpool_group_words))
#define h_bitpool_words_mask(count) ((count) > 64 ? h_bitpool_low(h_bitpool_last(h_bitpool_words(count))) : UINT64_MAX)
#define h_bitpool_groups_mask(count) ((count) > 64 * 64 ? h_bitpool_low(h_bitpool_groups(count)) : UINT64_MAX)

/* Forward-declare the meta tag so h_meta binds to this scope's struct rather than a shadowed outer declaration. */
#define h_bitpool_declare(name, tag, meta, count)								\
	struct meta;												\
	typedef union tag {											\
		uint64_t h_bits[h_bitpool_total(h_bitpool_count(count))];					\
		char (*h_capacity)[h_bitpool_count(count)];							\
		struct meta *h_meta;										\
		static_assert(h_bitpool_valid(count),								\
			      "bitpool count (" #count ") must be an integer constant from 1 to POOR_BITPOOL_MAX_SLOTS");	\
	} name

/* The meta struct is never instantiated; its member types encode the pool/slots offsets and the slot type
 * for compile-time introspection. The slots typedef forces a compile error if the same pool type is
 * re-attached to slots of a different type (which Clang's duplicate struct check does not catch). */
#define h_bitpool_attach(name, slots, meta, type, path, member)							\
	typedef typeof(((type *)nullptr)->member) slots;							\
	struct meta {												\
		unsigned char h_pool_offset[offsetof(type, path) + 1];						\
		unsigned char h_slots_offset[offsetof(type, member) + 1];					\
		slots *h_slots;											\
		static_assert(_Generic(&((type *)nullptr)->path, name *: 1, default: 0),			\
			      "bitpool (" #path ") must be an unqualified " #name);				\
		static_assert(_Generic(&((type *)nullptr)->member,						\
				       typeof_unqual(((type *)nullptr)->member[0]) (*)[]: 1, default: 0),	\
			      "slots (" #member ") must be an array of unqualified items");			\
		static_assert(sizeof(((type *)nullptr)->member) / sizeof(((type *)nullptr)->member[0])		\
			      == h_bitpool_capacity((name *)nullptr),						\
			      "slots (" #member ") must have as many items as " #name " tracks");		\
	}

#define h_bitpool_capacity(pool) sizeof(*(pool)->h_capacity)

/* Access the bitmap by casting 'pool' instead of using the 'pool->h_bits' array member: GCC can
 * propagate the array member's bounds to other pointers derived from the same 'pool' address
 * (such as the attached slots array), causing false -Warray-bounds or -Wstringop-overread warnings. */
#define h_bitpool_bits(pool) ((typeof(&(pool)->h_bits[0]))(pool))

/* Encode the bitmap level as a pointer-to-array type so _Generic dispatches to the matching 1-, 2-, or 3-level helper. */
#define h_bitpool_pick(pool, fn) _Generic((char (*)[h_bitpool_level(h_bitpool_capacity(pool))])nullptr,	\
	char (*)[1]: fn##1, char (*)[2]: fn##2, char (*)[3]: fn##3)

#define h_bitpool_item(pool) typeof_unqual(**(pool)->h_meta->h_slots)
#define h_bitpool_ref_type(pool) typeof(_Generic((typeof(&(pool)->h_bits[0]))nullptr,				\
	uint64_t *: (h_bitpool_item(pool) *)nullptr, const uint64_t *: (const h_bitpool_item(pool) *)nullptr))
#define h_bitpool_view_type(pool) typeof(*(h_bitpool_ref_type(pool))nullptr) (*)[1][h_bitpool_capacity(pool)]
#define h_bitpool_pool_offset(pool) (sizeof((pool)->h_meta->h_pool_offset) - 1)
#define h_bitpool_slots_offset(pool) (sizeof((pool)->h_meta->h_slots_offset) - 1)

/* poor_bitpool_alloc() is an expression and cannot check constness via a struct-wrapped static_assert():
 * GCC rejects defining a type inside an 'auto' variable initializer (e.g., auto job = poor_bitpool_alloc(&pool)).
 * Instead, a const pool produces an unmatched _Generic selector of type 'struct h_bitpool_is_const *'
 * so the compiler diagnostic indicates why it failed. */
struct h_bitpool_is_const;
#define h_bitpool_mut_first(pool) _Generic(_Generic((typeof(&(pool)->h_bits[0]))nullptr,			\
	uint64_t *: (char *)nullptr, const uint64_t *: (struct h_bitpool_is_const *)nullptr), char *: h_bitpool_at(pool, 0))
#define h_bitpool_capture_mut(name, pool, text) auto const name = (pool);					\
	static_assert(!is_pointer_to_const((typeof(&name->h_bits[0]))nullptr), "bitpool (" text ") is const")
#define h_bitpool_fn(pool, fn) _Generic((typeof(&(pool)->h_bits[0]))nullptr, uint64_t *: fn##_mut, const uint64_t *: fn##_const)

/* Cast the slots pointer to a pointer to a 1-element array holding the slots array and subscript it
 * (as in poor_vector.h), so GCC bounds the result by the enclosing struct rather than by the pool
 * member it was computed from. */
#define h_bitpool_data(pool) h_bitpool_fn(pool, h_bitpool_data)(pool, h_bitpool_pool_offset(pool), h_bitpool_slots_offset(pool))
#define h_bitpool_slots(pool) (&(*(h_bitpool_view_type(pool))h_bitpool_data(pool))[0])
#define h_bitpool_at(pool, index) (&(*h_bitpool_slots(pool))[index])

#define h_bitpool_reset(pool) do {										\
	uint64_t *const _tmp_bitpool_bits_ = h_bitpool_bits(pool);						\
	memset(_tmp_bitpool_bits_, 0xff, sizeof((pool)->h_bits));						\
	_tmp_bitpool_bits_[h_bitpool_total(h_bitpool_capacity(pool)) - 1] &=					\
		h_bitpool_low(h_bitpool_last(h_bitpool_capacity(pool)));					\
	_tmp_bitpool_bits_[h_bitpool_last_group_at(h_bitpool_capacity(pool))] &=				\
		h_bitpool_words_mask(h_bitpool_capacity(pool));							\
	_tmp_bitpool_bits_[0] &= h_bitpool_groups_mask(h_bitpool_capacity(pool));				\
} while(0)

#define h_bitpool_init(pool, text) do {										\
	h_bitpool_capture_mut(_tmp_bitpool_, pool, text);							\
	h_bitpool_reset(_tmp_bitpool_);										\
	poor_asan_poison_object(h_bitpool_slots(_tmp_bitpool_));						\
} while(0)

#define h_bitpool_destroy(pool, text) do {									\
	h_bitpool_capture_mut(_tmp_bitpool_, pool, text);							\
	poor_asan_unpoison_object(h_bitpool_slots(_tmp_bitpool_));						\
	memset(h_bitpool_bits(_tmp_bitpool_), 0, sizeof(_tmp_bitpool_->h_bits));				\
} while(0)

#define h_bitpool_alloc(pool) ((h_bitpool_item(pool) *)h_bitpool_pick(pool, h_bitpool_alloc)(			\
	h_bitpool_mut_first(pool), h_bitpool_pool_offset(pool), h_bitpool_slots_offset(pool),			\
	sizeof(h_bitpool_item(pool))))

#define h_bitpool_free(pool, text, ref, ref_text) do {								\
	h_bitpool_capture_mut(_tmp_bitpool_, pool, text);							\
	auto const _tmp_bitpool_ref_ = (ref);									\
	static_assert(!is_pointer_to_const((typeof_unqual(_tmp_bitpool_ref_))nullptr), "slot (" ref_text ") is const");	\
	static_assert(_Generic((typeof_unqual(_tmp_bitpool_ref_))nullptr, h_bitpool_item(_tmp_bitpool_) *: 1,	\
			       const h_bitpool_item(_tmp_bitpool_) *: 1, default: 0),				\
		      "slot (" ref_text ") must point to a slot of the bitpool");				\
	const size_t _tmp_bitpool_index_ = (size_t)(_tmp_bitpool_ref_ - h_bitpool_at(_tmp_bitpool_, 0));	\
	poor_asan_poison_object(_tmp_bitpool_ref_);								\
	h_bitpool_pick(_tmp_bitpool_, h_bitpool_free_index)(h_bitpool_bits(_tmp_bitpool_), _tmp_bitpool_index_);	\
} while(0)

#define h_bitpool_drop_lowest(word) ((word) & ((word) - 1))

constexpr size_t h_bitpool_no_slot = SIZE_MAX;

static inline size_t h_bitpool_alloc_index1(uint64_t *bits) {
	const uint64_t left = bits[0];
	if(!left)
		return h_bitpool_no_slot;
	bits[0] = h_bitpool_drop_lowest(left);
	return stdc_trailing_zeros(left);
}

/* Allocates a slot from a non-empty two-level bitmap (precondition: bits[0] != 0).
 * Each word is read once into a local and written back; updating the bitmap words in place
 * serializes consecutive allocations so each one waits for the previous one. */
static inline size_t h_bitpool_alloc_index_in(uint64_t *bits) {
	const uint64_t words = bits[0];
	const size_t word = stdc_trailing_zeros(words);
	const uint64_t left = bits[1 + word];
	const size_t bit = stdc_trailing_zeros(left);
	const uint64_t rest = h_bitpool_drop_lowest(left);
	bits[1 + word] = rest;
	bits[0] = rest ? words : h_bitpool_drop_lowest(words);
	return word * 64 + bit;
}

static inline size_t h_bitpool_alloc_index2(uint64_t *bits) {
	return bits[0] ? h_bitpool_alloc_index_in(bits) : h_bitpool_no_slot;
}

static inline size_t h_bitpool_alloc_index3(uint64_t *bits) {
	const uint64_t groups = bits[0];
	if(!groups)
		return h_bitpool_no_slot;
	const size_t group = stdc_trailing_zeros(groups);
	uint64_t *const words = &bits[1 + group * h_bitpool_group_words];
	const size_t index = h_bitpool_alloc_index_in(words);
	bits[0] = words[0] ? groups : h_bitpool_drop_lowest(groups);
	return group * 64 * 64 + index;
}

static inline void h_bitpool_free_index1(uint64_t *bits, size_t index) {
	bits[0] |= UINT64_C(1) << index;
}

static inline void h_bitpool_free_index2(uint64_t *bits, size_t index) {
	bits[1 + index / 64] |= UINT64_C(1) << (index % 64);
	bits[0] |= UINT64_C(1) << (index / 64);
}

static inline void h_bitpool_free_index3(uint64_t *bits, size_t index) {
	const size_t group = index / (64 * 64);
	h_bitpool_free_index2(&bits[1 + group * h_bitpool_group_words], index % (64 * 64));
	bits[0] |= UINT64_C(1) << group;
}

static inline bool h_bitpool_used1(const uint64_t *bits, size_t index) {
	return !(bits[0] >> index & 1);
}

static inline bool h_bitpool_used2(const uint64_t *bits, size_t index) {
	return !(bits[1 + index / 64] >> (index % 64) & 1);
}

static inline bool h_bitpool_used3(const uint64_t *bits, size_t index) {
	return h_bitpool_used2(&bits[1 + index / (64 * 64) * h_bitpool_group_words], index % (64 * 64));
}

static inline size_t h_bitpool_count_free1(const uint64_t *bits) {
	return stdc_count_ones(bits[0]);
}

/* Count free bits only across the range from the first to the last word that has free slots. */
static inline size_t h_bitpool_count_free2(const uint64_t *bits) {
	const size_t end = stdc_bit_width(bits[0]);
	size_t count = 0;
	for(size_t word = stdc_trailing_zeros(bits[0]); word < end; word++)
		count += stdc_count_ones(bits[1 + word]);
	return count;
}

static inline size_t h_bitpool_count_free3(const uint64_t *bits) {
	const size_t end = stdc_bit_width(bits[0]);
	size_t count = 0;
	for(size_t group = stdc_trailing_zeros(bits[0]); group < end; group++)
		count += h_bitpool_count_free2(&bits[1 + group * h_bitpool_group_words]);
	return count;
}

static inline void *h_bitpool_data_mut(void *pool, size_t pool_offset, size_t slots_offset) {
	return (unsigned char *)pool - pool_offset + slots_offset;
}

static inline const void *h_bitpool_data_const(const void *pool, size_t pool_offset, size_t slots_offset) {
	return (const unsigned char *)pool - pool_offset + slots_offset;
}

/* poor_bitpool_alloc() passes a typed pointer to slot 0 and derives the bitmap address from it
 * using the struct offsets. Computing the returned slot pointer from slot 0 lets GCC bound it by
 * the slots array (rather than by the pool member, which would make fortified functions falsely abort).
 * Because GCC loses object-size tracking across non-inlined calls, the slot calculation and alloc
 * wrappers are forced inline. */
static inline uint64_t *h_bitpool_bits_of(void *first, size_t pool_offset, size_t slots_offset) {
	return (void *)((unsigned char *)first - slots_offset + pool_offset);
}

[[gnu::always_inline]]
static inline void *h_bitpool_slot(void *first, size_t slot_size, size_t index) {
	if(index == h_bitpool_no_slot)
		return nullptr;
	void *const slot = (unsigned char *)first + index * slot_size;
	poor_asan_unpoison_region(slot, slot_size);
	return slot;
}

[[gnu::always_inline]]
static inline void *h_bitpool_alloc1(void *first, size_t pool_offset, size_t slots_offset, size_t slot_size) {
	uint64_t *const bits = h_bitpool_bits_of(first, pool_offset, slots_offset);
	return h_bitpool_slot(first, slot_size, h_bitpool_alloc_index1(bits));
}

[[gnu::always_inline]]
static inline void *h_bitpool_alloc2(void *first, size_t pool_offset, size_t slots_offset, size_t slot_size) {
	uint64_t *const bits = h_bitpool_bits_of(first, pool_offset, slots_offset);
	return h_bitpool_slot(first, slot_size, h_bitpool_alloc_index2(bits));
}

[[gnu::always_inline]]
static inline void *h_bitpool_alloc3(void *first, size_t pool_offset, size_t slots_offset, size_t slot_size) {
	uint64_t *const bits = h_bitpool_bits_of(first, pool_offset, slots_offset);
	return h_bitpool_slot(first, slot_size, h_bitpool_alloc_index3(bits));
}

#endif // POOR_BITPOOL_H
