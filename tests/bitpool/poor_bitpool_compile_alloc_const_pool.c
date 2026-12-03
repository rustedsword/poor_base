#include <poor_bitpool.h>

poor_bitpool_declare(job_pool, 4);

struct worker {
	job_pool pool;
	int jobs[4];
};

poor_bitpool_attach_slots(job_pool, struct worker, pool, jobs);

int main(void) {
	const struct worker w = {};
	(void)poor_bitpool_alloc(&w.pool);
	return 0;
}
