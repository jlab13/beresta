#include <time.h>

#include "util/hlc.h"


brs_hlc_t brs_hlc_now(struct brs_clock_t *c, uint64_t wall_ms) {
	const brs_hlc_t wall = brs_hlc_from_ms(wall_ms);
	if (wall > c->last)
		c->last = wall;
	else if (c->last != UINT64_MAX)
		c->last++;
	return c->last;
}

void brs_hlc_observe(struct brs_clock_t *c, brs_hlc_t remote, uint64_t wall_ms) {
	const uint64_t ahead = wall_ms > UINT64_MAX - BRS_HLC_MAX_AHEAD_MS ? UINT64_MAX : wall_ms + BRS_HLC_MAX_AHEAD_MS;
	const brs_hlc_t cap	 = brs_hlc_from_ms(ahead);
	if (remote > cap)
		remote = cap;
	if (remote > c->last)
		c->last = remote;
}

uint64_t brs_wall_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
