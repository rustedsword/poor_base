#include <poor_bitpool.h>

poor_bitpool_declare(job_pool, 4);

struct worker {
	job_pool pool;
	const char jobs[4][8];
};

poor_bitpool_attach_slots(job_pool, struct worker, pool, jobs);
