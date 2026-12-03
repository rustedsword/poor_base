#include <poor_bitpool.h>

poor_bitpool_declare(job_pool, 4);

struct worker {
	job_pool pool;
	int jobs[4];
	long other;
};

poor_bitpool_attach_slots(job_pool, struct worker, pool, jobs);

int main(void) {
	struct worker w = {};
	(void)poor_bitpool_ref_index(&w.pool, &w.other);
	return 0;
}
