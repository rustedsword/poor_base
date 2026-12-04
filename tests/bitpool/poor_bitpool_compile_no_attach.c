#include <poor_bitpool.h>

poor_bitpool_declare(job_pool, 4);

struct worker {
	job_pool pool;
	int jobs[4];
};

int main(void) {
	struct worker w = {};
	(void)poor_bitpool_alloc(&w.pool);
	return 0;
}
