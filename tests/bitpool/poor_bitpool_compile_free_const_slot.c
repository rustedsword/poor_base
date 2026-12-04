#include <poor_bitpool.h>

poor_bitpool_declare(job_pool, 4);

struct worker {
	job_pool pool;
	int jobs[4];
};

poor_bitpool_attach_slots(job_pool, struct worker, pool, jobs);

int main(void) {
	struct worker w = {};
	const int *job = &w.jobs[0];
	poor_bitpool_free(&w.pool, job);
	return 0;
}
