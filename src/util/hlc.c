#include <time.h>

#include "util/hlc.h"


brs_hlc_t brs_hlc_now(struct brs_clock_t *c, uint64_t wall_ms) {
	const brs_hlc_t wall = brs_hlc_from_ms(wall_ms);
	c->last				 = wall > c->last ? wall : c->last + 1;
	return c->last;
}

void brs_hlc_observe(struct brs_clock_t *c, brs_hlc_t remote) {
	if (remote > c->last)
		c->last = remote;
}

uint64_t brs_wall_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
