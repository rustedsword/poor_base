#include <poor_bitpool.h>
#include "../asan/poor_asan_tests.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr size_t TEXTS = 4;

poor_bitpool_declare(text_pool, TEXTS);
poor_bitpool_declare(note_pool, TEXTS);

struct message {
	int id;
	text_pool pool;
	char texts[TEXTS][20];
	int tail;
};

struct note {
	int id;
	char texts[TEXTS][20];
	int tail;
	note_pool pool;
};

poor_bitpool_attach_slots(text_pool, struct message, pool, texts);
poor_bitpool_attach_slots(note_pool, struct note, pool, texts);

#define TEXT "0123456789abcdefghi"
static_assert(sizeof(TEXT) == 20);

#define is_bounded_at_runtime(ptr, size, rest) \
	((size) <= __builtin_dynamic_object_size(ptr, 1) && __builtin_dynamic_object_size(ptr, 1) <= (rest))
#define is_bounded(ptr, size, rest) ((size) <= __builtin_object_size(ptr, 1) && __builtin_object_size(ptr, 1) <= (rest) &&	\
	is_bounded_at_runtime(ptr, size, rest))

#define write_text(text) do {												\
	strcpy(text, TEXT);												\
	assert(!strcmp(text, TEXT));											\
	memset(text, 0, sizeof(TEXT));											\
	snprintf(text, sizeof(TEXT), "%s", TEXT);									\
	assert(!strcmp(text, TEXT));											\
} while(0)

/* Allocate all slots first because free slots are poisoned under AddressSanitizer. */
#define check_strings(owner, last) do {											\
	poor_bitpool_init(&(owner)->pool);										\
	char (*first)[20] = poor_bitpool_alloc(&(owner)->pool);								\
	char (*second)[20] = poor_bitpool_alloc(&(owner)->pool);							\
	assert(first == &(owner)->texts[0] && second == &(owner)->texts[1]);						\
	for(size_t other = 2; other < TEXTS; other++)									\
		assert(poor_bitpool_alloc(&(owner)->pool) == &(owner)->texts[other]);					\
	memset((owner)->texts, 0, sizeof((owner)->texts));								\
	write_text(*poor_bitpool_at(&(owner)->pool, 0));								\
	write_text(*poor_bitpool_at(&(owner)->pool, last));								\
	assert(!strcmp((owner)->texts[0], TEXT) && !strcmp((owner)->texts[last], TEXT) && !(owner)->texts[1][0]);	\
	memset((owner)->texts, 0, sizeof((owner)->texts));								\
	write_text(*first);												\
	write_text(*second);												\
	assert(!strcmp((owner)->texts[0], TEXT) && !strcmp((owner)->texts[1], TEXT) && !(owner)->texts[2][0]);		\
	poor_bitpool_destroy(&(owner)->pool);										\
} while(0)

/* Store pointers in variables first because object-size builtins give up on expressions containing calls.
 * Verify that an allocated slot carries the same bounds as poor_bitpool_at() even when its index is
 * unknown at compile time, and that the compiler still tracks the enclosing struct.
 * Under AddressSanitizer, the poison call in poor_bitpool_init() hides slot 0's index from Clang,
 * preventing a static bound. */
#define check_text(owner) do {												\
	size_t rest = sizeof(*(owner)) - offsetof(typeof(*(owner)), texts);						\
	char *head = *poor_bitpool_at(&(owner)->pool, 0), *tail = *poor_bitpool_at(&(owner)->pool, TEXTS - 1);		\
	assert(is_bounded(head, sizeof(TEXT), rest));									\
	assert(is_bounded(tail, sizeof(TEXT), rest - (TEXTS - 1) * sizeof(TEXT)));					\
	poor_bitpool_init(&(owner)->pool);										\
	char (*slot)[20] = poor_bitpool_alloc(&(owner)->pool);								\
	assert(slot == &(owner)->texts[0]);										\
	char *allocated = *slot;											\
	assert(is_bounded_at_runtime(allocated, sizeof(TEXT), rest));							\
	assert(asan_enabled || is_bounded(allocated, sizeof(TEXT), rest));						\
	for(size_t taken = 0; taken < picked; taken++)									\
		assert(poor_bitpool_alloc(&(owner)->pool));								\
	char (*late)[20] = poor_bitpool_alloc(&(owner)->pool);								\
	assert(late);													\
	char *found = *late;												\
	assert(found > head && is_bounded_at_runtime(found, sizeof(TEXT), rest - (size_t)(found - head)));		\
	assert(__builtin_dynamic_object_size(found, 0) == rest - (size_t)(found - head));				\
	poor_bitpool_free(&(owner)->pool, slot);									\
	poor_bitpool_destroy(&(owner)->pool);										\
	check_strings(owner, TEXTS - 1);										\
} while(0)

static volatile size_t picked = 1;

static int bitpool_fortify_local_test(void) {
	struct message m = {};
	struct note n = {};
	check_text(&m);
	check_text(&n);
	return 0;
}

static int bitpool_fortify_static_test(void) {
	static struct message m;
	static struct note n;
	check_text(&m);
	check_text(&n);
	return 0;
}

static int bitpool_fortify_heap_test(void) {
	struct message *m = calloc(1, sizeof(*m));
	struct note *n = calloc(1, sizeof(*n));
	assert(m && n);
	check_text(m);
	check_text(n);
	free(m);
	free(n);
	return 0;
}

/* GCC cannot fold a runtime-indexed array element back to the enclosing array, so it bounds
 * derived pointers by the subobject they were computed from. */
static int bitpool_fortify_picked_test(void) {
	struct message local[3] = {};
	static struct message global[3];
	struct message *heap = calloc(3, sizeof(*heap));
	assert(heap);
	size_t i = picked, last = picked + 2;
	check_strings(&local[i], TEXTS - 1);
	check_strings(&local[i], last);
	check_strings(&global[i], TEXTS - 1);
	check_strings(&global[i], last);
	check_strings(&heap[i], TEXTS - 1);
	check_strings(&heap[i], last);
	free(heap);
	return 0;
}

typedef int test_fn (void);

#define TEST_FN(fn) {#fn, fn}
static struct tests_struct {
	const char *test_name;
	test_fn *fn;
} tests[] = {
	TEST_FN(bitpool_fortify_local_test),
	TEST_FN(bitpool_fortify_static_test),
	TEST_FN(bitpool_fortify_heap_test),
	TEST_FN(bitpool_fortify_picked_test),
};

int main(int argc, char **argv) {
	if(argc != 2)
		return fprintf(stderr, "usage: %s test_name\n", argv[0]), 1;

	for(size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
		if(!strcmp(argv[1], tests[i].test_name))
			return tests[i].fn();

	return fprintf(stderr, "No test found with name: \"%s\"\n", argv[1]), 1;
}
