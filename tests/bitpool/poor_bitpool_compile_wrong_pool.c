#include <poor_bitpool.h>

poor_bitpool_declare(job_pool, 4);
poor_bitpool_declare(other_pool, 4);

struct worker {
	other_pool pool;
	int jobs[4];
};

poor_bitpool_attach_slots(job_pool, struct worker, pool, jobs);
